"""Reject a C6 build if the forwarder, trial or capture bank is missing."""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import re
import struct
from pathlib import Path


def verify(image, link_map, capture):
    def symbol(name):
        match = re.search(r'^ +0x([0-9a-fA-F]+) +' + re.escape(name) + r'\b', link_map, re.M)
        if not match:
            raise ValueError(f'missing {name}')
        return int(match[1], 16)

    if len(image) > 0x1e0000 or len(image) < 24 or image[0] != 0xe9:
        raise ValueError('invalid image or C6 OTA slot exceeded')
    symbol('ls_promisc_init')
    symbol('ls_c6sdr_first')
    start = symbol('soc_reserved_memory_region_start')
    end = symbol('soc_reserved_memory_region_end')
    heap = symbol('_heap_start')
    if capture:
        symbol('__wrap_chip_v7_set_chan_ana')
        symbol('__wrap_ram_start_tx_tone_step')
        symbol('esp_phy_wifi_tx_tone')
        symbol('ram_stop_tx_tone')
        symbol('esp_wifi_80211_tx')
        if heap > 0x40840000:
            raise ValueError('static data extends into the capture bank')
    off = 24
    for _ in range(image[1]):
        address, size = struct.unpack_from('<II', image, off)
        off += 8
        if off + size > len(image):
            raise ValueError('truncated segment')
        if address <= start < end <= address + size:
            table = image[off + start - address:off + end - address]
            regions = list(struct.iter_unpack('<II', table))
            if regions.count((0x40840000, 0x40860000)) != int(capture):
                raise ValueError('wrong capture bank reservation for this build')
            return
        off += size
    raise ValueError('reserved memory table missing from the binary')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--capture', action='store_true')
    args = parser.parse_args()
    base = args.build / 'network_adapter'
    verify(base.with_suffix('.bin').read_bytes(),
           base.with_suffix('.map').read_text(encoding='utf-8', errors='replace'),
           args.capture)
    print('C6 image size, monitor forwarder, trial entry and bank layout checked')
