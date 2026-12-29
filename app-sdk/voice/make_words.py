"""make_words.py GOLD.json OUT.lsw [--only WORDS.txt] [--c NAME OUT.h] : packs a word list for speech_words.c.

GOLD.json: us_gold.json of misaki (Apache-2.0, Copyright hexgrad and the misaki contributors). own_words.tsv beside
"""
import argparse
import heapq
import json
import os
import re
import struct
from collections import Counter

SIGNS = {s: i for i, s in enumerate(['<pad>', '<bos>', '<eos>', ' ', '!', '"', '(', ')', ',', '.', ':', ';', '?', *'AIOTWYbdfhijklmnpstuvwz', 'æ', 'ð', 'ŋ', 'ɐ',
         'ɑ', 'ɔ', 'ə', 'ɛ', 'ɜ', 'ɡ', 'ɪ', 'ɹ', 'ʃ', 'ʊ', 'ʌ', 'ʒ', 'ʤ', 'ʧ', 'ˈ', 'ˌ', 'θ', 'ᵊ', 'ᵻ', '—', '“', '”'])}
PER = 32


def clean(s):
    return s.replace('ɾ', 'T').replace('ʔ', 't').replace('̃', '').replace('ː', '')


def gold_words(path):
    with open(path, encoding='utf-8') as f:
        gold = json.load(f)
    said, rank = {}, {}
    for w, v in gold.items():
        if isinstance(v, dict):
            v = v.get('DEFAULT') or next(x for x in v.values() if x)
        k = w.lower()
        # Screens write in capitals, so case cannot tell two words apart: the lower case one wins.
        r = 0 if w == k else 1 if w == w.capitalize() else 2
        if not v or not re.fullmatch(r"[a-z][a-z']*", k) or len(k) > 38 or (len(k) == 1 and w == k) or rank.get(k, 9) <= r:
            continue
        said[k], rank[k] = clean(v), r
    return said


def own_words(path, said):
    spec, out = {}, {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            if not line.startswith('#') and line.strip():
                w, v = line.rstrip('\n').split('\t')
                spec[w] = v

    def say(w):
        if w not in spec:
            return said.get(w) or plural(say(w[:-1]))
        v = spec[w]
        if v[0] == '=':
            return ' '.join(said[c] for c in v[1:])
        return clean(' '.join(say(x) for x in v[1:].split()) if v[0] == '+' else v)
    for w in spec:
        out[w] = say(w)
    return out


def plural(s):
    return s + ('s' if s[-1] in 'ptkfθ' else 'ᵻz' if s[-1] in 'szʃʒʧʤ' else 'z')


def lengths(count):
    heap = [(n, i, (s,)) for i, (s, n) in enumerate(sorted(count.items()))]
    out = dict.fromkeys(count, 0)
    heapq.heapify(heap)
    n = len(heap)
    while len(heap) > 1:
        a, b = heapq.heappop(heap), heapq.heappop(heap)
        for s in a[2] + b[2]:
            out[s] += 1
        heapq.heappush(heap, (a[0] + b[0], n, a[2] + b[2]))
        n += 1
    if max(out.values()) > 15:
        return lengths({s: n // 2 + 1 for s, n in count.items()})
    return out


def codes(len_):
    v, last, out = 0, 0, {}
    for n, s in sorted((n, s) for s, n in len_.items()):
        v <<= n - last
        out[s] = format(v, '0%db' % n)
        v, last = v + 1, n
    return out


def pack(said):
    words = sorted(said, key=lambda w: [27 if c == "'" else ord(c) - 96 for c in w])
    rows, prev = [], []
    for i, w in enumerate(words):
        k = [27 if c == "'" else ord(c) - 96 for c in w]
        n = 0
        while i % PER and n < min(len(prev), len(k)) and prev[n] == k[n]:
            n += 1
        rows.append((n, k[n:] + [0], [SIGNS[c] for c in said[w]] + [0]))
        prev = k
    la, lb = (lengths(Counter(s for r in rows for s in r[j])) for j in (1, 2))
    a, b = codes(la), codes(lb)
    bits, at = [], []
    size = 0
    for i, (n, k, s) in enumerate(rows):
        if i % PER == 0:
            at.append(size)
        t = format(n, '06b') + ''.join(a[x] for x in k) + ''.join(b[x] for x in s)
        bits.append(t)
        size += len(t)
    at.append(size)
    text = ''.join(bits)
    text += '0' * (-len(text) % 8)
    body = int(text, 2).to_bytes(len(text) // 8, 'big')
    head = bytes(la.get(i, 0) for i in range(64)) + bytes(lb.get(i, 0) for i in range(64)) + struct.pack('<%dI' % len(at), *at)
    return struct.pack('<4s4I', b'LSWD', 1, len(words), len(at) - 1, 20 + len(head) + len(body)) + head + body


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('gold')
    ap.add_argument('out')
    ap.add_argument('--more', help='us_silver.json: words GOLD does not have')
    ap.add_argument('--only')
    ap.add_argument('--c')
    a = ap.parse_args()
    said = gold_words(a.gold)
    if a.more:
        said = {**gold_words(a.more), **said}
    own = own_words(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'own_words.tsv'), said)
    if a.only:
        with open(a.only, encoding='utf-8') as f:
            keep = set(f.read().split())
        said = {w: s for w, s in said.items() if w in keep or len(w) == 1}
    said.update(own)
    data = pack(said)
    with open(a.out, 'wb') as f:
        f.write(data)
    if a.c:
        with open(a.c, 'w', encoding='utf-8', newline='\n') as f:
            f.write('/* Made by app-sdk/voice/make_words.py from misaki us_gold.json (Apache-2.0) and own_words.tsv. */\n#include <stdint.h>\n')
            f.write('static const uint8_t SPEECH_WORDS[%d] = {\n' % len(data))
            for i in range(0, len(data), 32):
                f.write(','.join(map(str, data[i:i + 32])) + ',\n')
            f.write('};\n')
    print(a.out, len(said), 'words', len(data), 'bytes', '%.2f a word' % (len(data) / len(said)))


if __name__ == '__main__':
    main()
