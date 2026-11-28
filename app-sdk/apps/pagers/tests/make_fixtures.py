"""Build deterministic, local IQ16 fixtures and wrap them for SDK replay."""
import argparse
import gzip
import math
from pathlib import Path
import struct

HERE = Path(__file__).resolve().parent
RATE = 125_000
FREQ = 929_612_500
CAP = 123456
MODES = {4: (0x870C, 1600, 2), 5: (0x7B18, 3200, 2),
         6: (0xB068, 1600, 4), 7: (0xDEA0, 3200, 4)}

def bits(word, width):
    return [(word >> i) & 1 for i in reversed(range(width))]

def bch(data):
    word = remainder = data << 10
    for i in range(30, 9, -1):
        if remainder & (1 << i):
            remainder ^= 0x769 << (i - 10)
    word |= remainder
    return (word << 1) | (word.bit_count() & 1)

def fword(value):
    # FLEX transmits the low information bit first, followed by BCH and parity.
    rev = int(f"{value:021b}"[::-1], 2)
    return bch(rev)

def checked(v):
    return v | (15 - sum((v >> i) & 15 for i in range(0, 21, 4)) % 16)

def modulate(sections, rate, invert=False):
    # All our deviations have integral Hz. A phase accumulator modulo rate
    # keeps the waveform continuous even at the FLEX payload rate change.
    table = [struct.pack("<hh", round(16000*math.cos(2*math.pi*k/4096)),
                         round(16000*math.sin(2*math.pi*k/4096))) for k in range(4096)]
    phase = 0
    out = bytearray()
    for symbols, baud in sections:
        for i, freq in enumerate(symbols):
            samples = ((i+1)*rate)//baud - (i*rate)//baud
            if invert:
                freq = -freq
            for _ in range(samples):
                phase = (phase + freq) % rate
                out.extend(table[phase*4096//rate])
    return bytes(out)

def pocsag(baud=1200, message="TABLE READY", numeric=False, rate=RATE, invert=False):
    function = 0 if numeric else 3
    words = [bch(((CAP >> 3) << 2) | function)]
    data = []
    for c in message:
        data.extend(bits(int(c) if numeric else ord(c), 4 if numeric else 7)[::-1])
    data += [0] * (-len(data) % 20)
    for start in range(0, len(data), 20):
        value = int("".join(map(str, data[start:start+20])), 2)
        words.append(bch((1 << 20) | value))
    words += [0x7A89C197] * (16-len(words))
    stream = [1, 0]*288 + bits(0x7CD215D8, 32)
    for word in words:
        stream.extend(bits(word, 32))
    return modulate([([4500 if b else -4500 for b in stream], baud)], rate, invert)

def flex(mode=7, message="GATE OPEN", numeric=False, rate=RATE, invert=False,
         bad_fiw=False, phase=None, cap=CAP):
    code, baud, levels = MODES[mode]
    header = [1, 0]*32 + bits(code, 16) + bits(0xA6C6AAAA, 32) + bits(code ^ 65535, 16) + bits(0x5939, 16)
    pre = [-4800 if b else 4800 for b in header]
    fiw = fword(checked(0x100))
    pre += [4800 if b else -4800 for b in bits(fiw ^ (7 if bad_fiw else 0), 32)]
    # Exercise the last active phase by default, including D at 6400.
    phases = (baud//1600)*(levels//2)
    target = phases-1 if phase is None else phase
    frame = [0xffffffff if i % 2 == 0 else 0 for i in range(88)]
    if cap <= 1933312:
        addresses = [cap+0x8000]
    elif cap <= 1075843072:
        high, low = divmod(cap-2068481,32768)
        addresses = [low+1,2097151-high]
    elif cap <= 3223326720:
        high, low = divmod(cap-2068481,32768)
        addresses = [low+1,1933312+high]
    else:
        high, low = divmod(cap-2068479,32768)
        addresses = [low+2064383,1867776+high]
    vector_at = len(addresses)+1
    data_at = vector_at+len(addresses)
    frame[0] = fword(checked(vector_at << 10))
    for i, a in enumerate(addresses, 1):
        frame[i] = fword(a)
    if numeric:
        data = [0, 0]
        for c in message:
            data.extend(bits(int(c), 4)[::-1])
        while len(data) % 21:
            data.extend(bits(12, 4)[::-1])
            if len(data) % 21 < 4:
                data = data[:len(data) - len(data) % 21]
                break
        values = [sum(b << k for k, b in enumerate(data[i:i+21])) for i in range(0,len(data),21)]
        ksum = sum((v & 255) + (v >> 8 & 255) + (v >> 16) for v in values) & 255
        ksum = ~((ksum & 63) + (ksum >> 6))
        values[0] |= ksum >> 4 & 3
        vector = 3 << 4 | data_at << 7 | (len(values)-1) << 14 | (ksum & 15) << 17
    else:
        chars = [0, *message.encode("ascii")]
        chars += [3] * (-len(chars) % 3)
        chars[0] = ~sum(chars) & 127
        values = [3 << 11]
        values += [sum(c << (7*k) for k,c in enumerate(chars[i:i+3])) for i in range(0,len(chars),3)]
        values[0] |= ~sum((v & 255) + (v >> 8 & 255) + (v >> 16) for v in values) & 1023
        vector = 5 << 4 | data_at << 7 | len(values) << 14
    frame[vector_at] = fword(checked(vector))
    for i, value in enumerate(values, vector_at+1):
        frame[i] = fword(value)
    def lane(pos, p):
        word = pos//256*8 + pos%8
        cw = frame[word] if p == target else (0xffffffff if word%2 == 0 else 0)
        return cw >> (31-pos//8%32) & 1

    body = [4800, -4800] * (baud//80)  # 25 ms payload-speed training interval
    for pos in range(88*32):
        for bank in range(baud//1600):
            p = bank * (levels//2)
            sign = 1 if lane(pos,p) else -1
            body.append(sign*(1600 if levels == 4 and lane(pos,p+1) else 4800))
    body.extend([4800, -4800]*8)
    return modulate([(pre,1600),(body,baud)], rate, invert)

def replay(path, iq, rate=RATE, hz=FREQ):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as f:
        f.write(struct.pack("<4sHHIIQ", b"LSR2",1,128,1,rate,hz).ljust(128,b"\0"))
        for seq, start in enumerate(range(0,len(iq),2048)):
            chunk = iq[start:start+2048]
            f.write(struct.pack("<IIQQhhIIHHI",len(chunk),2,start*250000//rate,hz,
                                -32768,-32768,seq,0,0,0,rate).ljust(48,b"\0"))
            f.write(chunk)

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--replay", type=Path, help="write an SDK fixture.lsr to this path")
    p.add_argument("--protocol", choices=["pocsag","flex"], default="pocsag")
    args = p.parse_args()
    if args.replay:
        replay(args.replay, gzip.decompress((HERE/(args.protocol+".iq16.gz")).read_bytes()))
    else:
        for name, generate in [("pocsag",pocsag),("flex",flex)]:
            (HERE/(name+".iq16.gz")).write_bytes(gzip.compress(generate(),mtime=0))

