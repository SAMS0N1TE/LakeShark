"""Nothing of the firmware keeps a closed app in memory without a reason.

Before a closed app leaves, all of memory is searched for addresses into it (ls_mod_refs.h). Each case
here kept an app for good on a board on 2026-12-25: tables of numbers and text that only look like an
address have to be named (ls_mem_plain.h), and what an app signed on for it has to sign off."""
import json
import pathlib
import re
import unittest

from test_audio_reinit import ROOT, body, run_c

APPS, LS = 'components/apps/tui/', 'components/lakeshark/'
NAMED = [       # file, the definition or allocation, its mark, what it held
    (LS + 'board/ls_usb_descriptors.h', '__attribute__((aligned(512)));', 'LS_PLAIN_STATIC(s_ls_usb_descriptors);', 'PACKS, AIRCRAFT'),
    ('main/panic_crumb.c', 'static crumb_t s_last[2];', 'LS_PLAIN_STATIC(s_last);', 'WARDRIVE'),
    (LS + 'board/lr2021_coproc.inc', 'LORA_TABLE static uint8_t db[256];', 'LS_PLAIN_STATIC(db);', 'TILES'),
    (APPS + 'ls_lap.c', 'int count; } catalog;', 'LS_PLAIN_STATIC(catalog);', 'EXPERIMENTS'),
    (LS + 'radio/librtlsdr.c', '', 'ls_mem_plain(malloc(sizeof(rtlsdr_dev_t)))', 'COMPASS'),
    (LS + 'output/event_stream.c', '', 'ls_mem_plain(xQueueCreate(STREAM_QUEUE_DEPTH, sizeof(stream_msg_t)))', 'WARDRIVE'),
]


def text(path):
    return (pathlib.Path(ROOT) / path).read_text(encoding='utf-8')


class AppHolders(unittest.TestCase):
    def test_named(self):
        for path, before, mark, held in NAMED:
            with self.subTest(path):
                s = text(path)
                self.assertIn(mark, s, 'it kept %s in memory' % held)
                if before:
                    self.assertLess(s.index(before), s.index(mark))

    def test_catalog_has_no_function(self):
        """The mark on the list of installed apps is right as long as nobody fills those fields in."""
        s = text(APPS + 'ls_lap_manifest.c')
        self.assertFalse(re.findall(r'out->(?:enter|leave|draw|key|touch)\b', s))
        for f in pathlib.Path(ROOT, APPS).glob('ls_lap*.c'):
            self.assertFalse(re.findall(r'manifest\.(?:enter|leave|draw|key|touch)\s*=[^=]', f.read_text(encoding='utf-8')), f.name)

    def test_mixrf_signs_off(self):
        s = text(APPS + 'screens/ext/scr_mixrf.c')
        tools = next(m for m in json.loads(text('components/apps/modules/modules.json'))['modules'] if m['id'] == 'tools')
        self.assertIsInstance(tools['unload'], str, 'MIX-RF signs on with FIELD and nobody signs it off')
        signs = re.findall(r'ls_field_provider\((LS_FIELD_\w+), provider\w*\);', body(s, 'static void enter(void)'))
        self.assertTrue(signs)
        names = ', '.join(signs)
        run_c('''#include <stdbool.h>
#include <stdio.h>
enum { %s, MANY };
typedef bool (*fn)(void *);
static bool f(void *p) { return !p; }
static fn have[MANY];
static bool ls_field_provider(int source, fn p) { have[source] = p; return true; }
%s
int main(void) {
    for (int i = 0; i < MANY; i++) have[i] = f;
    if (!%s()) return 1;
    for (int i = 0; i < MANY; i++) if (have[i]) { printf("source %%d still leads into MIX-RF\\n", i); return 1; }
    return 0;
}''' % (names, body(s, 'bool %s(void)\n{' % tools['unload']), tools['unload']))


if __name__ == '__main__':
    unittest.main()
