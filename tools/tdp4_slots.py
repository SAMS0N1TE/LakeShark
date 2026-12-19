"""LakeShark T-Display-P4 USB migration and module library. Python 3.11+, esptool 4.12.0.

Only run on a trusted computer. Private recovery files include device credentials.
An ESP image checksum checks integrity, not authorship. Use trusted native firmware.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import time
import zlib

FLASH = 0x1000000
HOME = 0x10000
SLOT = 0x5d0000
SIZE = 0x5c0000
DATA = 0xb90000
OTA = 0xfa0000
LEGACY = '1dc24b5e3586636f4e96968d1fe2a9f396db42b6dd814762e33d0f4aeca61ee8'
CURRENT = 'a1a91959a0c2c304ed96618cc668e22196c18828a912bf5e7c6da155519fd699'
HL = 'lakeshark_hl_tdp4'
BLANK = b'\xff'
sha = lambda b: hashlib.sha256(b).hexdigest()
md5 = lambda b: hashlib.md5(b).hexdigest()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def image(data, exact=False):
    require(len(data) >= 288 and data[0] == 233 and data[12:14] == b'\x12\0'
            and data[23] == 1 and 0 < data[1] <= 16
            and data[32:36] == b'\x32\x54\xcd\xab', 'Expected an ESP32-P4 application')
    name = data[80:112].split(b'\0')[0].decode('ascii')
    pos = 24
    for _ in range(data[1]):
        require(pos+8 <= len(data), 'Truncated segment header')
        pos += 8 + struct.unpack_from('<I', data, pos+4)[0]
    pos = (pos+16) & ~15
    require(pos+32 <= min(SIZE, len(data)) and hashlib.sha256(data[:pos]).digest() == data[pos:pos+32],
            'Invalid image length or digest')
    require(not exact or pos+32 == len(data), 'Unexpected data after the image')
    return name, data[:pos+32]


def guest(name):
    return name == HL or bool(re.fullmatch(r'lsmod_[a-z0-9_]{1,15}', name))


def selector(seq, state):
    head = struct.pack('<I', seq)
    return head + BLANK*20 + struct.pack('<II', state, zlib.crc32(head, 0xffffffff)) + BLANK*4064


def confirmed(data):
    require(len(data) == 8192, 'Incomplete boot metadata')
    entries = []
    for pos in [0, 4096]:
        raw = data[pos:pos+32]
        if raw == BLANK*32:
            continue
        seq, state, crc = struct.unpack('<I20xII', raw)
        require(0 < seq < 0xfffffffc and crc == zlib.crc32(raw[:4], 0xffffffff)
                and state in (2, 3, 4), 'Unknown or pending OTA state. Finish the trial first.')
        if state == 2:
            entries.append(seq)
    require(entries, 'No confirmed firmware')
    return max(entries)


def table(b):
    digest = sha(b)
    require(digest in (LEGACY, CURRENT), 'Unsupported partition table')
    return digest


def saved(file, data):
    file.parent.mkdir(exist_ok=True, parents=True)
    if not file.exists():
        with file.open('xb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
    require(file.read_bytes() == data, 'Backup verification failed or file exists with different data')
    return file


def check_device(esp, addr, data):
    return esp.flash_md5sum(addr, len(data)) == md5(data)


def program(esp, addr, data, quiet=False):
    require(len(data) and (addr | len(data)) % 4096 == 0 and addr+len(data) <= FLASH,
            'Write crosses a sector or device boundary')
    if not check_device(esp, addr, data):
        print('Writing', hex(addr), len(data), 'bytes', flush=True)
        packed = zlib.compress(data, 9)
        esp.flash_defl_begin(len(data), len(packed), addr)
        block = esp.FLASH_WRITE_SIZE
        for n, i in enumerate(range(0, len(packed), block)):
            esp.flash_defl_block(packed[i:i+block], n, timeout=45)
        esp.flash_defl_finish(reboot=False, timeout=45)
        require(check_device(esp, addr, data), 'Read-back digest mismatch at '+hex(addr))
    elif quiet:
        return
    print('Verified', hex(addr), flush=True)


def read(esp, start, size):
    out = bytearray()
    while len(out) < size:
        chunk_size = min(0x40000, size-len(out))
        chunk = esp.read_flash(start+len(out), chunk_size)
        require(len(chunk) == chunk_size, 'Incomplete flash read')
        out.extend(chunk)
        if size >= 0x100000 and len(out) % 0x100000 == 0:
            print('Read', len(out)//0x100000, 'MiB', flush=True)
    require(len(out) == size and check_device(esp, start, out), 'Read-back error')
    return bytes(out)


def plan(before, partitions, firmware):
    require(len(before) == FLASH and table(before[0x8000:0x8c00]) == LEGACY, 'Expected original dual-slot LR')
    require(table(partitions) == CURRENT and before[0xd22000:] == BLANK*(FLASH-0xd22000),
            'New layout conflicts with existing data')
    require(before[0x8c00:0x9000] == BLANK*1024, 'Unexpected partition sector tail')
    new_name, new = image(firmware, True)
    require(new_name == 'lakeshark' and b'T-Display-P4-U' in new and b'lakeshark_hl_tdp4' in new
            and b'lsmod_' in new, 'Expected the universal LakeShark module launcher')
    seq = confirmed(before[0xd20000:0xd22000])
    active = 0x490000 if seq % 2 == 0 else HOME
    name, running = image(before[active:active+0x480000])
    require(name == 'lakeshark' and b'T-Display-P4' in running, 'Expected confirmed LakeShark')
    other = 0x490000 if active == HOME else HOME
    inactive = before[other:other+0x480000]
    parked = None
    if occupied(inactive):
        project, backup = image(inactive)
        if guest(project):
            parked = backup
        else:
            require(project == 'lakeshark', 'Unknown second application. Migration refused.')
    fallback = seq + seq % 2
    # A trial of the new home always has a known good LakeShark fallback.
    # The user module can be restored after the bootloader confirms this trial.
    result = bytearray(BLANK*FLASH)
    result[:HOME] = before[:HOME]
    result[0x8000:0x8c00] = partitions
    result[HOME:HOME+len(new)] = new
    result[SLOT:SLOT+len(running)] = running
    result[DATA:OTA] = before[0x910000:0xd20000]
    result[OTA:OTA+8192] = selector(fallback+1, 0) + selector(fallback, 2)
    return bytes(result), parked


def occupied(data):
    """An app slot holds an image only when it starts with the image magic.
    The on-device writer programs that byte last; leftovers of an older
    layout and a cut write count as empty."""
    return data[:1] == b'\xe9'


def trusted_fallback(esp, library):
    """The fallback slot, shown to be bootable without pulling 5.75 MiB over
    the wire every time.

    The device hashes the slot itself (flash_md5sum costs no transfer). A
    digest this machine has already validated is taken on trust; anything
    else is read once, checked as a real LakeShark image, and remembered.
    So the first fast update after the slot changes pays for the read and
    the ones after it do not."""
    note = library/'private'/'fallback.md5'
    digest = esp.flash_md5sum(SLOT, SIZE)
    if note.exists() and note.read_text().strip() == digest:
        return digest
    print('Validating the fallback slot once (it changed since last time)...', flush=True)
    data = read(esp, SLOT, SIZE)
    require(occupied(data), 'Fallback slot is empty. Use the full update.')
    name, body = image(data)
    require(name == 'lakeshark' and b'T-Display-P4' in body,
            'Fallback slot does not hold LakeShark. Use the full update.')
    note.parent.mkdir(exist_ok=True, parents=True)
    note.write_text(digest)
    return digest


def fast_update(esp, library, fw):
    """Home and the boot records only: the development loop.

    The full update reads all 16 MiB to write a verified backup and to diff
    what it is about to change. That read is most of the wall clock and none
    of the writing. This reads 8 KB of boot records, leans on the device's
    own digests for everything else, and writes one slot.

    What it gives up, said plainly: no backup is taken, and the fallback
    slot is left a generation behind instead of being refreshed to the image
    that just proved itself. The fallback is still a LakeShark that boots,
    which is all a fallback owes - but after a run of fast updates it is an
    older one, so a trial that fails lands further back than it would have.
    Take a full update when that matters."""
    seq = confirmed(read(esp, OTA, 8192))
    require(seq % 2, 'Fast update expects the confirmed image in Home. Finish the '
                     'trial first, or use the full update.')
    require(image(fw, True)[0] == 'lakeshark' and b'lsmod_' in fw
            and b'T-Display-P4-U' in fw, 'Unsupported replacement firmware')
    trusted_fallback(esp, library)

    fallback_seq = seq + seq % 2
    # The order migrate() uses, and for its reason: the record that sends the
    # next boot to the fallback goes down first, so the long Home write always
    # has a bootable LakeShark behind it. Home's trial record goes last.
    program(esp, OTA+4096, selector(fallback_seq, 2))
    program(esp, HOME, fw.ljust(SIZE, BLANK))
    program(esp, OTA, selector(fallback_seq+1, 0))
    print('Home written and verified. No backup taken; the fallback slot is '
          'untouched and one build older.', flush=True)


def migrate(esp, old, new):
    require(check_device(esp, 0, old), 'Device changed since backup. Take a fresh snapshot.')
    # Preserve the existing bootloader, settings and PHY bytes. The verified
    # fallback and its VALID record go first, then the table, so the long
    # Home write always has a bootable LakeShark behind it; Home's trial
    # record comes last. On an update the table is unchanged and skipped.
    for a, b in [(DATA, OTA), (SLOT, DATA), (OTA+4096, OTA+8192), (0x8000, 0x9000),
                 (HOME, SLOT), (OTA, OTA+4096)]:
        program(esp, a, new[a:b])
    require(check_device(esp, 0, new), 'Full flash verification failed')
    print('All 16 MiB verified, including settings, storage and crash data.', flush=True)


def connect(port, baud):
    from esptool.targets.esp32p4 import ESP32P4ROM
    rom = ESP32P4ROM(port)
    rom.connect()
    require(not rom.get_flash_encryption_enabled() and not rom.get_secure_boot_enabled()
            and rom.get_major_chip_version() == 1, 'Requires an unencrypted P4 revision 1.x')
    esp = rom.run_stub()
    esp.change_baud(baud)
    esp.flash_spi_attach(0)
    require(esp.flash_id() >> 16 == 24, 'Expected a 16 MiB flash')
    return esp



def module_id(data):
    return image(data)[0]+'-'+sha(data)[:12]


def park_file(folder, payload):
    return saved(folder/'modules'/(module_id(payload)+'.bin'), payload)


def replace_guest(esp, folder, dest, replace, known=None):
    """With a confirmed launcher, only the second slot and its own record can change."""
    require(table(read(esp, 0x8000, 3072)) == CURRENT, 'Migrate first')
    meta = read(esp, OTA, 8192)
    seq = confirmed(meta)
    require(seq % 2 == 1 and struct.unpack_from('<I', meta)[0] == seq,
            'Boot a confirmed LakeShark in ota_0 first')
    if known is None:
        known = read(esp, HOME, SIZE)
    else:
        require(check_device(esp, HOME, known), 'Launcher mismatch')
    name, launcher = image(known)
    require(name == 'lakeshark' and b'T-Display-P4-U' in launcher and b'lsmod_' in launcher
            and b'lakeshark_hl_tdp4' in launcher, 'Unsupported launcher')
    if dest:
        project, payload = image(dest, True)
        require(guest(project), 'Unsupported guest project')
        low, high = struct.unpack_from('<HH', payload, 15)
        rev = esp.get_chip_revision()
        require(low <= rev and (not high or rev <= high), 'Guest does not support this silicon')
    # Park on the device invalidates just the header sector, leaving the
    # rest for the next writer to erase. No flash-resident app can boot.
    if not occupied(read(esp, SLOT, 4096)):
        previous = b''
    else:
        fallback = launcher if check_device(esp, SLOT, launcher) else None
        if fallback is None:
            for f in sorted((folder/'modules').glob('*.bin')):
                candidate = f.read_bytes()
                if candidate and len(candidate) <= SIZE and check_device(esp, SLOT, candidate):
                    fallback = candidate
                    break
        previous = fallback if fallback is not None else read(esp, SLOT, SIZE)
    if previous:
        name, current = image(previous)
        require(name == 'lakeshark' or guest(name), 'Unrecognized occupant. Refusing to overwrite.')
        if dest == current:
            print('Already installed', module_id(current))
            return
        require(replace == sha(current)[:12], 'Slot occupied. Use --replace '+sha(current)[:12]+' to archive '+name)
        require(check_device(esp, SLOT, current), 'Slot changed during backup')
        print('Archived', park_file(folder, current), flush=True)
    else:
        require(not replace, 'Expected occupant is missing')
    if dest:
        park_file(folder, dest)
    # Remove only the fallback marker. A guest must not boot except by
    # explicit trial from the home menu, even on a later recovery.
    program(esp, OTA+4096, BLANK*4096)
    program(esp, SLOT, dest.ljust(SIZE, BLANK))
    require(check_device(esp, HOME, launcher) and check_device(esp, OTA, meta[:4096]+BLANK*4096),
            'Launcher or boot record mismatch')
    print('Pinned '+module_id(dest) if dest else 'Archived. Slot 2 is free for OTA.')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=['status', 'migrate', 'update', 'pin', 'park', 'list', 'restore', 'home'])
    p.add_argument('--port', help='P4U USB port, for example COM3')
    p.add_argument('--library', type=Path, default=Path.home()/'Documents'/'LakeShark-Slots')
    p.add_argument('--image', type=Path, help='Trusted module to pin')
    p.add_argument('--replace', help='12-digit SHA256 prefix of the current occupant')
    p.add_argument('--build', type=Path, default=Path(__file__).resolve().parent)
    p.add_argument('--baud', type=int, default=921600,
                   help='serial speed once the stub is up; drop to 460800 if the cable is marginal')
    p.add_argument('--fast', action='store_true',
                   help='update: write Home and the boot records only. No backup, and the '
                        'fallback slot is left as it is')
    a = p.parse_args()
    if a.action == 'list':
        for f in sorted((a.library/'modules').glob('*.bin')):
            print(f.name)
        return
    if not a.port:
        p.error('--port required')
    require(not a.fast or a.action == 'update', '--fast is only for update')
    if a.action in ('migrate', 'update') and not (a.build/'lakeshark.bin').is_file():
        p.error('Run from the extracted release or provide the matching --build folder')
    if a.action in ('pin', 'restore') and not a.image:
        p.error('--image required for ' + a.action)
    dest = a.image.read_bytes() if a.action == 'pin' else b''
    if a.action == 'pin':
        require(guest(image(dest, True)[0]), 'Unsupported module')
    print('Keep USB connected. Full flash backups can take several minutes.', flush=True)
    esp = connect(a.port, a.baud)
    safe_to_reset = True
    try:
        if a.action == 'restore':
            # After an interrupted migrate or update: the whole device as the
            # tool saved it, before reading anything a cut write may have broken.
            data = a.image.read_bytes()
            m = re.fullmatch(r'flash-([0-9a-f]{64})\.bin', a.image.name)
            require(len(data) == FLASH and m and m.group(1) == sha(data),
                    'Use an untouched flash-<sha256>.bin backup from the private folder')
            table(data[0x8000:0x8c00])
            safe_to_reset = False
            # Only blocks that differ are erased, so a bootloader and settings
            # that survived are never put at risk again. 4 KiB steps cover the
            # bootloader, table and settings; 64 KiB steps the rest.
            for start in [*range(0, HOME, 0x1000), *range(HOME, FLASH, 0x10000)]:
                end = start + (0x1000 if start < HOME else 0x10000)
                program(esp, start, data[start:end], quiet=True)
            require(check_device(esp, 0, data), 'Full flash verification failed')
            safe_to_reset = True
            print('Restored and verified all 16 MiB.')
            return
        layout = table(read(esp, 0x8000, 3072))
        if a.action == 'home':
            # A guest that confirmed its own trial boots on every reset. Clear
            # the boot records so the bootloader starts LakeShark in slot 1.
            records, size = (OTA, SIZE) if layout == CURRENT else (0xd20000, 0x480000)
            name, home = image(read(esp, HOME, size))
            require(name == 'lakeshark' and b'T-Display-P4' in home,
                    'Slot 1 does not hold LakeShark. Use restore with your backup.')
            safe_to_reset = False
            program(esp, records, BLANK*8192)
            safe_to_reset = True
            print('Boot records cleared. LakeShark starts from slot 1; slot 2 is unchanged.')
            return
        if a.action == 'status':
            legacy = layout == LEGACY
            seq = confirmed(read(esp, 0xd20000 if legacy else OTA, 8192))
            print('Layout', 'legacy' if legacy else 'expanded', 'confirmed ota_'+str((seq-1)%2))
            for i, address in enumerate([HOME, 0x490000 if legacy else SLOT]):
                data = read(esp, address, 0x480000 if legacy else SIZE)
                try:
                    what = module_id(image(data)[1]) if occupied(data) else 'empty'
                except ValueError:
                    what = 'damaged image'
                print('Slot', i+1, what)
        elif a.action in ('pin', 'park'):
            # Slot 1 stays confirmed throughout a swap, including on refusal.
            replace_guest(esp, a.library, dest, a.replace)
        else:
            require(layout == (LEGACY if a.action == 'migrate' else CURRENT), 'Wrong layout for this command')
            table_file = a.build/'partition-table.bin'
            if not table_file.exists():
                table_file = a.build/'partition_table'/'partition-table.bin'
            partitions = table_file.read_bytes()
            fw = (a.build/'lakeshark.bin').read_bytes()
            require(table(partitions) == CURRENT, 'Unexpected target layout')
            if a.fast:
                safe_to_reset = False
                fast_update(esp, a.library, fw)
                safe_to_reset = True
                return
            before = read(esp, 0, FLASH)
            backup = saved(a.library/'private'/('flash-'+sha(before)+'.bin'), before)
            print('Verified backup', backup, flush=True)
            if a.action == 'migrate':
                after, parked = plan(before, partitions, fw)
            else:
                seq = confirmed(before[OTA:OTA+8192])
                base = HOME if seq%2 else SLOT
                other = SLOT if base == HOME else HOME
                n, fallback = image(before[base:base+SIZE])
                require(n == 'lakeshark' and b'T-Display-P4' in fallback, 'Confirm LakeShark first')
                require(image(fw, True)[0]=='lakeshark' and b'lsmod_' in fw and b'T-Display-P4-U' in fw,
                        'Unsupported replacement firmware')
                parked = None
                if occupied(before[other:other+SIZE]):
                    n, part = image(before[other:other+SIZE])
                    require(n == 'lakeshark' or guest(n), 'Unknown slot occupant')
                    if guest(n):
                        parked = part
                after = bytearray(before)
                fallback_seq = seq + seq%2
                after[HOME:SLOT] = fw.ljust(SIZE, BLANK)
                if base == HOME:
                    after[SLOT:DATA] = fallback.ljust(SIZE, BLANK)
                # else the confirmed LakeShark already runs from slot 2: keep
                # every byte there, so that slot is never erased.
                after[OTA:OTA+8192] = selector(fallback_seq+1,0)+selector(fallback_seq,2)
                after = bytes(after)
            if parked:
                print('Archived', park_file(a.library, parked))
                require(a.replace == sha(parked)[:12], 'Pinned. Allow temporary parking with --replace '+sha(parked)[:12])
            safe_to_reset = False
            migrate(esp, before, after)
            safe_to_reset = True
            if parked:
                print('After confirmation of ota_0, restore the module from the same library:')
                print('python tdp4_slots.py pin --port', a.port, '--image',
                      '"'+str(park_file(a.library, parked))+'"', '--replace',
                      sha(image(after[SLOT:DATA])[1])[:12], '--library', '"'+str(a.library)+'"')
    finally:
        if safe_to_reset:
            esp.hard_reset()
        esp._port.close()


if __name__ == '__main__':
    main()
