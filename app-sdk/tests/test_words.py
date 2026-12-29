"""Every word the firmware shows or says (app-sdk/voice/spoken_words.tsv) through today's reading with the built-in
word table: a wrong one fails. Also the text to numbers step for the small voices, and damaged lists.

  test_words.py                 the test; needs a C++ compiler (CXX, or g++)
  test_words.py update          works out which words need an entry and writes speech_words_data.h
  test_words.py sample GOLD.json [LIST.lsw]   share of every 7th word of misaki's us_gold.json read right

Two readings count as the same when they differ only in: secondary stress; a flap against t; the kind of an unstressed
short vowel; o as in lot against o as in thought, except before r; a doubled sound. The place of the main stress counts."""
import json
import os
import random
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VOICE = os.path.join(HERE, '../voice')
FW = os.path.join(HERE, '../../components')
WORDS = os.path.join(FW, 'lakeshark/audio/words')
sys.path.insert(0, VOICE)
import make_words as mw  # noqa: E402

TOOL = r"""
#include "g2p.h"
#include "g2p_dict.h"
#include "g2p_numbers.h"
#include "g2p_rules.h"
extern "C" {
#include "speech_read.h"
}
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static bool hook(const char *w, char *o, unsigned n) { return speech_read_word(w, o, n); }
static bool rules(const char *w, char *o, unsigned n) { std::string s; if (!g2p::DictLookup(w, &s)) s = g2p::RulesWordToIpa(w); snprintf(o, n, "%s", s.c_str()); return !s.empty(); }
static bool rd(void *c, uint32_t off, void *to, uint32_t n) { return !fseek((FILE *)c, (long)off, SEEK_SET) && fread(to, 1, n, (FILE *)c) == n; }
int main(int c, char **v)
{
    char l[2000]; uint8_t s[SW_SAID]; int n;
    if (atoi(v[1])) g2p::SetWordReader(hook);
    speech_read_rules(rules);
    if (c > 2) {
        FILE *f = fopen(v[2], "rb"); fseek(f, 0, SEEK_END); const long size = ftell(f);
        if (!speech_read_list(rd, f, (uint32_t)size)) { puts("no list"); return 3; }
    }
    if (atoi(v[1]) == 2) {                      /* whole texts to numbers */
        while (fgets(l, sizeof l, stdin)) {
            l[strcspn(l, "\r\n")] = 0;
            const char *p = l; uint8_t id[160];
            while (speech_read_ids(&p, id, 160, &n)) for (int i = 0; i < n; i++) printf("%d ", id[i]);
            puts("");
        }
        return 0;
    }
    while (fgets(l, sizeof l, stdin)) {
        l[strcspn(l, "\r\n")] = 0;
        std::string i;
        if (g2p::ReadWord(l, &i)) {} else if (g2p::LetterHomophoneToIpa(l, &i)) {} else if (g2p::DictLookup(l, &i)) {} else i = g2p::RulesWordToIpa(l);
        /* the voices' own path must give the same sounds */
        std::string a, b;
        for (auto &t : g2p::TextToPhones(l)) if (t != " " && t != ".") a += t;
        for (auto &t : g2p::TokenizeIpa(i)) if (t != " " && t != ".") b += t;
        if (a != b) { printf("!%s!%s\n", a.c_str(), b.c_str()); continue; }
        n = sw_from_ipa(i.c_str(), s, SW_SAID);
        for (int k = 0; k < n; k++) printf("%d ", s[k]);
        puts("");
    }
}
"""
VOWELS = 'AIOWYæɑɔəɛɜiuɪʊʌɐᵻᵊ'
SIGN = {i: s for s, i in mw.SIGNS.items()}


def norm(s):
    if 'ˈ' not in s:
        m = re.search(f'[{VOWELS}]', s)
        s = s[:m.start()] + 'ˈ' + s[m.start():] if m else s
    for a, b in (('ˌ', ''), ('T', 't'), ('ᵻ', 'ɪ'), ('ᵊ', 'ə'), ('ɐ', 'ə'), ('hw', 'w'), ('ʌɹ', 'ɜɹ')):
        s = s.replace(a, b)
    s = re.sub('ɔ(?!ɹ)', 'ɑ', s)
    s = re.sub('iɹ', 'ɪɹ', s)
    s = re.sub('ˈæɹ', 'ˈɛɹ', s)
    s = re.sub('(?<!ˈ)[ɪʌəi](?!ɹ)', 'ə', s)
    s = re.sub('(?<!ˈ)[ɜə]ɹ', 'əɹ', s)
    return re.sub(r'(.)\1', r'\1', s)


def build(d):
    cxx = os.environ.get('CXX', 'g++')
    cc = os.environ.get('CC', cxx.replace('g++', 'gcc'))
    k = os.path.join(FW, 'klatt_tts/g2p')
    inc = [f'-I{k}/include', f'-I{k}/include/g2p', f'-I{k}/src', f'-I{WORDS}']
    src = os.path.join(d, 'tool.cpp')
    with open(src, 'w') as f:
        f.write(TOOL)
    objs = []
    for s in ['speech_words', 'speech_guess', 'speech_read']:
        objs.append(os.path.join(d, s + '.o'))
        subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error',
                        *inc, '-c', f'{WORDS}/{s}.c', '-o', objs[-1]], check=True)
    exe = os.path.join(d, 'tool.exe')
    subprocess.run([cxx, '-std=gnu++17', '-O1', '-DLAKESHARK_COMPACT_DICT', *inc, src, *[f'{k}/src/{s}.cc' for s in
                    ('g2p', 'g2p_dict', 'g2p_numbers', 'g2p_rules', 'ipa_tokens')], *objs, '-o', exe], check=True)
    return exe


def read(exe, words, mode, *more):
    r = subprocess.run([exe, str(mode), *more], input='\n'.join(words) + '\n', capture_output=True, text=True)
    lines = r.stdout.splitlines()
    assert r.returncode == 0 and len(lines) == len(words), (r.returncode, lines[-2:])
    assert not [x for x in lines if x.startswith('!')], [x for x in lines if x.startswith('!')][:3]
    return [''.join(SIGN[int(x)] for x in l.split()) for l in lines]


def load():
    with open(os.path.join(VOICE, 'spoken_words.tsv'), encoding='utf-8') as f:
        return dict(l.rstrip('\n').split('\t') for l in f if l.strip() and l[0] != '#')


def write(table):
    data = mw.pack(table)
    with open(os.path.join(WORDS, 'speech_words_data.h'), 'w', newline='\n') as f:
        f.write('/* Made by app-sdk/tests/test_words.py update from app-sdk/voice/spoken_words.tsv: the words today\'s rules say\n'
                '   wrong. Readings from misaki us_gold.json and us_silver.json (Apache-2.0) and own_words.tsv; see NOTICE. */\n'
                '#include <stdint.h>\nstatic const uint8_t SPEECH_WORDS[%d] = {\n' % len(data))
        for i in range(0, len(data), 32):
            f.write(','.join(map(str, data[i:i + 32])) + ',\n')
        f.write('};\n')
    return data


def update(exe, want, d):
    words = sorted(want)
    today = read(exe, words, 0)
    with open(os.path.join(VOICE, 'own_words.tsv'), encoding='utf-8') as f:
        own = {l.split('\t')[0] for l in f if l[0] != '#'}
    table = {w: want[w] for w, t in zip(words, today) if w in own or len(w) == 1 or norm(t) != norm(want[w])}
    while True:                         # an ending on a listed word can change one that was right without the list
        size = len(write(table))
        wrong = [w for w, t in zip(words, read(build(d), words, 1)) if norm(t) != norm(want[w])]
        if not set(wrong) - set(table):
            break
        table.update({w: want[w] for w in wrong})
    print(len(want), 'words, wrong today', sum(norm(t) != norm(want[w]) for w, t in zip(words, today)), '; table', len(table), 'words', size, 'bytes')


def sample(exe, gold, *lists):
    with open(gold, encoding='utf-8') as f:
        g = json.load(f)
    words = [w for w in g if w.isalpha() and w.islower() and w.isascii() and len(w) > 1][::7]
    alts = [[mw.clean(x) for x in (g[w].values() if isinstance(g[w], dict) else [g[w]]) if x] for w in words]
    for name, mode, more in [('today', 0, []), ('built-in table', 1, []), *((os.path.basename(x), 1, [x]) for x in lists)]:
        r = read(exe, words, mode, *more)
        exact = sum(a in t for a, t in zip(r, alts))
        same = sum(norm(a) in map(norm, t) for a, t in zip(r, alts))
        print(f'{name}: {len(words)} words, same sounds and stress {same / len(words):.1%}, sign for sign {exact / len(words):.1%}')


def damaged(exe, d):
    with open(os.path.join(WORDS, 'speech_words_data.h')) as f:
        good = bytes(map(int, re.search(r'\{(.*)\}', f.read(), re.S)[1].replace('\n', '').strip(',').split(',')))
    rng = random.Random(5)
    p = os.path.join(d, 'bad.lsw')
    for k in range(60):
        b = bytearray(good)
        for _ in range(rng.randint(1, 4)):
            b[rng.randrange(8 if k % 2 else 148, 400 if k % 2 else len(b))] = rng.randrange(256)
        with open(p, 'wb') as f:
            f.write(b if k % 5 else b[:rng.randrange(1, len(b))])
        r = subprocess.run([exe, '1', p], input='radar\nqwobbel\nzebras\n', capture_output=True, text=True)
        assert r.returncode in (0, 3), (k, r.returncode)


def main():
    with tempfile.TemporaryDirectory() as d:
        exe = build(d)
        want = load()
        if sys.argv[1:2] == ['update']:
            update(exe, want, d)
            exe = build(d)
        if sys.argv[1:2] == ['sample']:
            return sample(exe, *sys.argv[2:])
        words = sorted(want)
        for w in words:                     # speech_read_word: the soft t of ninety is a t for the formant voices
            if 't' in w and 'd' not in w:
                want[w] = want[w].replace('nd', 'nt', 1)
        wrong = [(w, r, want[w]) for w, r in zip(words, read(exe, words, 1)) if norm(r) != norm(want[w])]
        assert not wrong, f'{len(wrong)} words read wrong: {wrong[:40]}'
        up = [w.upper() for w in words]
        assert read(exe, up, 1) == read(exe, words, 1), 'capitals read another way'
        ids = subprocess.run([exe, '2'], input='Radar contact. Two miles.\nKV7, dBm!\n\n', capture_output=True, text=True).stdout.splitlines()
        said = [''.join(SIGN[int(x)] for x in l.split()) for l in ids]
        assert said[0].startswith('<bos>ɹˈA') and said[0].count('<eos>') == 2 and said[2] == '', said
        assert norm(said[1]) == norm('<bos>kˈA vˈi, dˈi bˈi ˈɛm!<eos>'), said[1]
        damaged(exe, d)
        print(f'words: {len(words)} read right, in small letters and capitals')


if __name__ == '__main__':
    main()
