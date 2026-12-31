"""Generated, fictional traffic. No receiver logs, device IDs or aircraft recordings.

FANET protocol.md, MAC and Tracking (type 1)
https://github.com/3s1d/fanet-stm32/blob/master/Src/fanet/radio/protocol.md
EASA ADS-L 4 SRD860 Issue 2, C.2, D.1, E.2-3, F.1 and G.1
https://www.easa.europa.eu/sites/default/files/dfu/2025-09-24_ads-l_4_srd860_issue_2_final.pdf
"""
import struct


def position(lat, lon):
    return b"".join(round(deg * scale).to_bytes(3, "little", signed=True)
                    for deg, scale in ((lat, 93206), (lon, 46603)))


def fanet(number=1, lat=46.004, lon=7.005):
    # Glider, 3000 m, 90 km/h, -1.2 m/s, eastbound.
    return (struct.pack("<BBH", 1, 0xfe, number) + position(lat, lon) +
            struct.pack("<HBBB", 4 << 12 | 1 << 11 | 750, 128 + 36, 128 - 12, 64))


def whiten(plain):
    words = list(struct.unpack("<5I", plain))
    for step in range(1, 7):
        for i in range(5):
            z, y = words[i-1], words[(i+1) % 5]
            dx = ((z >> 5 ^ y << 2) + (y >> 3 ^ z << 4)) ^ ((step * 0x9e3779b9 ^ y) + z)
            words[i] = (words[i] + dx) & 0xffffffff
    return struct.pack("<5I", *words)


def check(data):
    # Polynomial long division, including the 24 appended zero bits.
    bits = int.from_bytes(data, "big") << 24
    while bits.bit_length() > 24:
        bits ^= 0x1fff409 << (bits.bit_length() - 25)
    return bits.to_bytes(3, "big")


def manchester(data):
    return bytes(int("".join("01" if x == "1" else "10" for x in f"{int(h, 16):04b}"), 2)
                 for h in data.hex())


def adsl(net=0, lat=45.992, lon=6.983, alt=1320, vertical=0x48, speed=0xc4, kind=2):
    # The altitude, climb and speed examples from G.1 are 1000 m, +10 m/s and 120 m/s.
    data = (struct.pack("<BIBB", kind, 0x1234567, 0x44, 4) + position(lat, lon) +
            struct.pack("<BIH", speed, alt | vertical << 14 | 384 << 23, 0x3456))
    packet = bytes([net]) + (whiten(data) if (net & 0x60) == 0 else data)
    return manchester(bytes([24]) + packet + check(packet))


# The two remaining sync bytes after the radio matches 31 FA. Dummy tail only.
COUNT_ONLY = manchester(b"\xb6") + bytes(52)


if __name__ == "__main__":
    for frame in (fanet(), adsl(), adsl(0x61, -30, -120, 0x3ffe, 0x148, 3),
                  adsl(0x60, 0, 0, 0x3fff, 0x1ff, 0xff), adsl(0x20), adsl(kind=3)):
        print(frame.hex())
