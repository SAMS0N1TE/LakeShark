"""Synthetic ESP images and in-memory flash. No serial device required."""
import sys
import struct
import hashlib
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import tdp4_slots as s


def app(project):
    header = bytearray(32)
    header[0:2] = bytes([233, 1])
    header[12] = 18
    header[23] = 1
    struct.pack_into('<HH', header, 15, 100, 199)
    body = bytearray(256)
    body[:4] = bytes.fromhex('3254cdab')
    body[48:48+len(project)] = project.encode()
    body.extend(b'T-Display-P4-U\0lsmod_\0lakeshark_hl_tdp4\0')
    struct.pack_into('<I', header, 28, len(body))
    data = header + body
    data.extend(bytes(16-len(data)%16))
    return bytes(data + hashlib.sha256(data).digest())


class Flash:
    def __init__(self):
        self.raw = bytearray(s.BLANK*s.FLASH)
        self.raw[s.OTA:s.OTA+4096] = s.selector(7, 2)
        self.home = app('lakeshark')
        self.raw[s.HOME:s.HOME+len(self.home)] = self.home

    def flash_md5sum(self, addr, n):
        return s.md5(self.raw[addr:addr+n])

    def read_flash(self, addr, n):
        return self.raw[addr:addr+n]

    def get_chip_revision(self):
        return 103

    def write(self, addr, data):
        if (addr, len(data)) not in [(s.OTA+4096,4096), (s.SLOT,s.SIZE)]:
            raise AssertionError('Unexpected write')
        self.raw[addr:addr+len(data)] = data


class TestSlots(unittest.TestCase):
    def test_pending_and_bad_crc(self):
        for state in (0, 1):
            with self.assertRaises(ValueError):
                s.confirmed(s.selector(7,state)+s.selector(6,2))
        raw = bytearray(s.selector(7,2)+s.selector(6,4))
        self.assertEqual(s.confirmed(raw), 7)
        raw[28] ^= 1
        with self.assertRaises(ValueError):
            s.confirmed(raw)

    def test_corrupt_image_and_table(self):
        with self.assertRaises(ValueError):
            s.image(app('lsmod_test')[:-1])
        with self.assertRaises(ValueError):
            s.table(bytes(3072))

    def test_reuse_parked(self):
        e = Flash()
        e.raw[s.SLOT+4096:s.SLOT+8192] = bytes(4096)
        guest = app('lsmod_check')
        with TemporaryDirectory() as tmp, patch.object(s,'table',return_value=s.CURRENT), \
                patch.object(s,'program',lambda device,addr,payload: device.write(addr,payload)):
            s.replace_guest(e,Path(tmp),guest,None,e.home)
            self.assertEqual(e.raw[s.SLOT:s.DATA],guest.ljust(s.SIZE,s.BLANK))

    def test_leftover_bytes_are_empty(self):
        # A web install does not erase the chip: slot 2 can start with bytes
        # of the old layout. They are no image, so pin treats the slot as free.
        e = Flash()
        e.raw[s.SLOT:s.SLOT+8192] = bytes(range(256))*32
        guest = app('lsmod_check')
        with TemporaryDirectory() as tmp, patch.object(s,'table',return_value=s.CURRENT), \
                patch.object(s,'program',lambda device,addr,payload: device.write(addr,payload)):
            s.replace_guest(e,Path(tmp),guest,None,e.home)
            self.assertEqual(e.raw[s.SLOT:s.DATA],guest.ljust(s.SIZE,s.BLANK))

    def test_write_order_keeps_a_bootable_board(self):
        # Fallback image, its VALID record, the table, Home, then Home's trial
        # record: the long Home write always has a bootable fallback behind it.
        e = Flash()
        old = bytes(e.raw)
        new = bytearray(old)
        new[s.SLOT:s.SLOT+len(e.home)] = e.home
        new[s.OTA+4096:s.OTA+8192] = s.selector(8,2)[:4096]
        new[s.HOME:s.HOME+4096] = bytes(4096)
        new[s.OTA:s.OTA+4096] = s.selector(9,0)[:4096]
        order = []
        def program(device, addr, payload):
            order.append(addr)
            device.raw[addr:addr+len(payload)] = payload
        with patch.object(s,'program',program):
            s.migrate(e,old,bytes(new))
        self.assertEqual(order,[s.DATA,s.SLOT,s.OTA+4096,0x8000,s.HOME,s.OTA])
        self.assertEqual(bytes(e.raw),bytes(new))

    def test_swap(self):
        e = Flash()
        a, b = app(s.HL), app('lsmod_test')
        with TemporaryDirectory() as tmp, patch.object(s,'table',return_value=s.CURRENT), \
                patch.object(s, 'program', lambda device,addr,payload: device.write(addr,payload)):
            folder = Path(tmp)
            def pin(data, prior=None):
                s.replace_guest(e,folder,data,prior,e.home)
            pin(a)
            with self.assertRaises(ValueError):
                pin(b)
            with self.assertRaises(ValueError):
                pin(app('unknown'),s.sha(a)[:12])
            pin(b,s.sha(a)[:12])
            self.assertEqual((folder/'modules'/(s.module_id(a)+'.bin')).read_bytes(),a)
            self.assertEqual(e.raw[s.SLOT:s.SLOT+len(b)],b)
            pin(b'',s.sha(b)[:12])
            self.assertEqual(e.raw[s.SLOT:s.DATA],s.BLANK*s.SIZE)
            self.assertEqual(e.raw[s.HOME:s.HOME+len(e.home)],e.home)
            self.assertEqual(s.confirmed(e.raw[s.OTA:s.OTA+8192]),7)
            e.raw[s.OTA+4096:s.OTA+8192] = s.selector(8,2)
            with self.assertRaises(ValueError):
                pin(a)


if __name__ == '__main__':
    unittest.main()
