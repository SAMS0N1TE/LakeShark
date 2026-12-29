"""The list of firmware functions modules may call, by hash of the name: what
build_modules.py writes, the board's own lookup (ls_mod_hash.h) finds."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

FW = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(FW / 'components/apps/modules'))
import build_modules as bm
from test_audio_reinit import body

LOOKUP = r'''
#include <stdio.h>
#include <string.h>
#include "ls_mod_hash.h"
static const uint32_t hashes[] = { %s };
int main(void)
{
    char n[256];
    while (fgets(n, sizeof(n), stdin)) { n[strcspn(n, "\r\n")] = 0; printf("%%d\n", ls_mod_find(hashes, %d, n)); }
    return 0;
}
'''


# What one module only asks for if there is one, on a board without it.
ABSENT = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { SHT_RELA = 4, SHN_UNDEF = 0, STB_WEAK = 2, NOT_HERE = 1 };
#define ELF_ST_BIND(i) ((i) >> 4)
#define ELF_R_SYM(i) ((i) >> 8)
typedef struct { uint32_t shoff; uint16_t shnum; } elf32_hdr_t;
typedef struct { uint32_t type, offset, size, link; } elf32_shdr_t;
typedef struct { uint32_t name, value, size; unsigned char info, other; uint16_t shndx; } elf32_sym_t;
typedef struct { uint32_t offset, info; int32_t addend; } elf32_rela_t;
typedef struct { uint8_t *psegment; uintptr_t svaddr; } esp_elf_t;
static uintptr_t resolve(const char *n) { return !strcmp(n, "there") ? 0x40001234 : !strcmp(n, "absent") ? NOT_HERE : 0; }
@BODY@
static const char names[] = "\0there\0absent";
static struct { elf32_hdr_t h; elf32_shdr_t s[4]; elf32_sym_t y[5]; elf32_rela_t r[6]; char names[sizeof names]; } f;
int main(void)
{
    #define AT(x) offsetof(typeof(f), x)
    f.h = (elf32_hdr_t){AT(s), 4};
    f.s[1] = (elf32_shdr_t){11, AT(y), sizeof f.y, 2};
    f.s[2] = (elf32_shdr_t){3, AT(names), sizeof names, 0};
    f.s[3] = (elf32_shdr_t){4, AT(r), sizeof f.r, 1};
    memcpy(f.names, names, sizeof names);
    f.y[1] = (elf32_sym_t){1, 0, 0, 0x20, 0, 0};            /* weak, and there */
    f.y[2] = (elf32_sym_t){7, 0, 0, 0x20, 0, 0};            /* weak, not there */
    f.y[3] = (elf32_sym_t){7, 0x20, 0, 0x20, 0, 5};         /* the module's own */
    f.y[4] = (elf32_sym_t){7, 0, 0, 0x10, 0, 0};            /* asked for firmly */
    f.r[0] = (elf32_rela_t){0x1000, 1 << 8 | 5, 0}; f.r[1] = (elf32_rela_t){0x1004, 2 << 8 | 5, 0};
    f.r[2] = (elf32_rela_t){0x1008, 2 << 8 | 1, 0}; f.r[3] = (elf32_rela_t){0x100c, 3 << 8 | 1, 0};
    f.r[4] = (elf32_rela_t){0x1010, 3, 1};         f.r[5] = (elf32_rela_t){0x1014, 1 << 8 | 1, 0};
    uint32_t mem[6] = {0x40001234, NOT_HERE, NOT_HERE, NOT_HERE, NOT_HERE, 0x40001234};
    esp_elf_t e = {(uint8_t *)mem, 0x1000};
    char why[60] = "";
    printf("%d", absent_to_null(&e, (const uint8_t *)&f, why, sizeof why));
    for (int i = 0; i < 6; i++) printf(" %x", mem[i]);
    f.r[5].info = 4 << 8 | 1; mem[5] = NOT_HERE;
    printf(" %d", absent_to_null(&e, (const uint8_t *)&f, why, sizeof why));
    printf(" %s\n", why);
    return 0;
}
'''


def parts(asm):
    words = re.findall(r'^\s+\.word (\S+)', asm, re.M)
    n = int(re.search(r'ls_mod_exports_count:\n\s+\.word (\d+)', asm)[1])
    return words[:n], n, [int(w, 16) for w in words[n + 1:]]


class Exports(unittest.TestCase):
    def test_peer_config_precedes_the_first_compile(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, 'sdkconfig').write_text('CONFIG_LS_APP_MODULES=y\n')
            header = Path(d, 'ls_modules', 'ls_mod_config.h')
            flags = {'components/apps/': ('gcc', [], d)}
            for selected in ('wardrive,party', 'wardrive'):
                argv = ['build_modules', '--project', str(FW), '--build', d, '--only', selected]
                with mock.patch.object(sys, 'argv', argv), mock.patch.object(bm, 'ref_flags', return_value=flags), \
                        mock.patch.object(bm, 'deps_fresh', side_effect=StopIteration):
                    with self.assertRaises(StopIteration):
                        bm.main()
                self.assertTrue(header.is_file())
                self.assertEqual(re.findall(r'LS_MOD_HAS_(\w+)', header.read_text()), selected.upper().split(','))

    def names(self):
        """Every function the app API and the tests' own sources name: far more than a build exports."""
        n = set((FW / 'app-sdk/exports.txt').read_text().split())
        for f in (FW / 'components/apps/tui').glob('*.h'):
            n |= set(re.findall(r'\b((?:ls|tui|lap|l3)_\w+)\s*\(', f.read_text(encoding='utf-8', errors='replace')))
        return sorted(n)

    def test_the_board_finds_every_name_and_no_other(self):
        cc = shutil.which('gcc') or shutil.which('cc') or r'C:\mingw64\bin\gcc.exe'
        names = self.names()
        self.assertGreater(len(names), 1500)
        listed, absent = names[::2], names[1::2] + ['', 'x', 'ls_mod_nothing']
        words, n, hashes = parts(bm.export_table(listed))
        self.assertEqual((n, len(words), len(hashes)), (len(listed),) * 3)
        self.assertEqual(hashes, sorted(set(hashes)))
        with tempfile.TemporaryDirectory() as d:
            src = Path(d, 't.c')
            src.write_text(LOOKUP % (','.join('%du' % h for h in hashes), n))
            exe = Path(d, 't.exe')
            subprocess.run([cc, '-Wall', '-Wextra', '-Werror', '-I', str(FW / 'components/apps/tui'), str(src), '-o', str(exe)],
                           check=True, env=dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ['PATH']))
            got = [int(x) for x in subprocess.run([str(exe)], input='\n'.join(listed + absent) + '\n', capture_output=True,
                                                  text=True, check=True).stdout.split()]
        for name, at in zip(listed, got):
            self.assertEqual(words[at], bm.OVERRIDE.get(name, name))
        self.assertEqual(set(got[len(listed):]), {-1})

    def test_two_names_with_one_hash_stop_the_build(self):
        self.assertEqual(bm.name_hash('costarring'), bm.name_hash('liquid'))     # a pair known from the hash's author
        with self.assertRaises(SystemExit) as stop:
            bm.export_table(['costarring', 'liquid', 'printf'])
        self.assertIn('costarring and liquid have the same hash', str(stop.exception))

    def test_what_a_board_may_lack(self):
        every, must = bm.imports('         U printf\n         w ls_w16_present\n         v ls_kit\n\n00000000 T x\n')
        self.assertEqual((every - must, 'printf' in must), ({'ls_w16_present', 'ls_kit'}, True))
        self.assertEqual(bm.weak_script(every - must).splitlines()[1:], ['PROVIDE ( ls_kit = 0 );', 'PROVIDE ( ls_w16_present = 0 );'])
        cc = shutil.which('gcc') or shutil.which('cc') or r'C:\mingw64\bin\gcc.exe'
        src = (FW / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d, 't.c'), Path(d, 't.exe')
            c.write_text(ABSENT.replace('@BODY@', body(src, 'static bool absent_to_null(')))
            env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ['PATH'])
            subprocess.run([cc, '-Wall', '-Werror', str(c), '-o', str(exe)], check=True, env=env)
            out = subprocess.run([str(exe)], capture_output=True, text=True, check=True, env=env).stdout
        # 0 where nobody is; what is there, the module's own and plain numbers stay. Asked for firmly: refused, by name.
        self.assertEqual(out.strip(), '1 40001234 0 0 1 1 40001234 0 needs absent')

    def test_a_replaced_function_is_found_under_its_own_name(self):
        words, _, hashes = parts(bm.export_table(['printf', 'ls_tui_screen_index_of']))
        self.assertEqual(words[hashes.index(bm.name_hash('ls_tui_screen_index_of'))], 'ls_mod_screen_index_of')


if __name__ == '__main__':
    unittest.main()
