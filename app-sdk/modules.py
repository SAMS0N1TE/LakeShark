# SPDX-License-Identifier: GPL-3.0-only
"""Build and sign the store's list of modules, programs that run from slot 2.

    python app-sdk/modules.py --key STORE.pem --out SITE_DIR DIR [DIR ...]

Each DIR holds module.json and the image it names:

    {"id": "scope", "name": "WIDE SCOPE", "sub": "bench oscilloscope", "version": "0.9.1",
     "author": "...", "license": "GPL-3.0", "source": "https://...", "min_firmware": "3.7.2",
     "description": "...", "icon_art": ["six rows", "of ten cells"], "image": "build/scope.bin"}

SITE_DIR gets apps/modules.json and apps/modules/<id>-<version>.bin. A board
reads the list, checks the signature over the SHA-256, and stores the file in
/modules on its card. MODULES checks the image again before it loads it.
"""
import argparse, hashlib, json, pathlib, re, shutil, struct, sys

SLOT = 0x5C0000
PROJECT = re.compile(r'^(lsmod_[a-z0-9_]{1,15}|lakeshark_hl_tdp4)$')


def image_project(data):
    """The project name of a whole ESP32-P4 image; ValueError says what is wrong with it."""
    if not 288 <= len(data) <= SLOT:
        raise ValueError(f'{len(data)} bytes does not fit slot 2 ({SLOT})')
    if data[0] != 0xE9 or not 1 <= data[1] <= 16:
        raise ValueError('not an ESP application image')
    if data[12] | data[13] << 8 != 18:
        raise ValueError('not built for the ESP32-P4')
    if data[23] != 1:
        raise ValueError('no SHA-256 at the end of the image')
    pos, check = 24, 0xEF
    for _ in range(data[1]):
        size = struct.unpack_from('<I', data, pos + 4)[0]
        pos += 8
        if pos + size > len(data):
            raise ValueError('a segment runs past the end')
        for b in data[pos:pos + size]:
            check ^= b
        pos += size
    pos = pos + 16 & ~15
    if data[pos - 1] != check:
        raise ValueError('image checksum is wrong')
    if pos + 32 != len(data) or hashlib.sha256(data[:pos]).digest() != data[pos:]:
        raise ValueError('image SHA-256 is wrong or something follows it')
    if struct.unpack_from('<I', data, 32)[0] != 0xABCD5432:
        raise ValueError('no application description')
    return data[80:112].split(b'\0')[0].decode('ascii', 'replace')


def entry(directory, key):
    m = json.loads((directory / 'module.json').read_text(encoding='utf-8'))
    if not re.fullmatch(r'[a-z0-9_-]{1,31}', m['id']):
        raise ValueError('id: a-z, 0-9, - and _ only, 31 at most')
    if not re.fullmatch(r'\d[0-9A-Za-z.]{0,14}', m['version']):
        raise ValueError('version: starts with a digit; digits, letters and dots, 15 at most')
    for field, room in (('name', 15), ('sub', 31), ('description', 399), ('author', 23), ('license', 15)):
        if not m.get(field) or len(m[field]) > room:
            raise ValueError(f'{field}: needed, {room} characters at most')
    art = m.get('icon_art', [])
    if len(art) > 6 or any(len(r) > 10 or not r.isascii() for r in art):
        raise ValueError('icon_art: six rows of ten ASCII cells at most')
    image = directory / m.pop('image')
    data = image.read_bytes()
    project = image_project(data)
    if not PROJECT.match(project):
        raise ValueError(f'project "{project}": MODULES loads projects named lsmod_<name>')
    digest = hashlib.sha256(data).digest()
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    m |= {'category': 'module', 'size': len(data), 'sha256': digest.hex(), 'project': project,
          'signature': key.sign(digest, ec.ECDSA(utils.Prehashed(hashes.SHA256()))).hex(),
          'file': f"apps/modules/{m['id']}-{m['version']}.bin"}
    return m, image


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--key', required=True)
    p.add_argument('--out', required=True, type=pathlib.Path)
    p.add_argument('dirs', nargs='+', type=pathlib.Path)
    a = p.parse_args()
    from cryptography.hazmat.primitives.serialization import load_pem_private_key
    key = load_pem_private_key(pathlib.Path(a.key).read_bytes(), None)
    out = a.out / 'apps/modules'
    done, ids = [], set()
    for d in a.dirs:
        try:
            m, image = entry(d, key)
            if m['id'] in ids:
                raise ValueError(f"{m['id']} is listed twice")
        except (ValueError, KeyError, OSError) as e:
            sys.exit(f'{d}: {e}')
        ids.add(m['id'])
        done.append((m, image))
    out.mkdir(parents=True, exist_ok=True)
    for m, image in done:
        shutil.copyfile(image, a.out / m['file'])
        print(f"{m['id']} {m['version']}: {m['size']} bytes, {m['project']}")
    listing = json.dumps({'schema': 1, 'modules': [m for m, _ in done]}, indent=1) + '\n'
    (a.out / 'apps/modules.json').write_text(listing, encoding='utf-8', newline='\n')


if __name__ == '__main__':
    main()
