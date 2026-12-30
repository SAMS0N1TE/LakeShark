"""app-sdk/modules.py: a good image is listed and signed, a bad one stops the run."""
import hashlib, json, pathlib, struct, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'app-sdk'))
import modules
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils


def image(project, chip=18):
    seg = struct.pack('<I', 0xABCD5432).ljust(48, b'\0') + project.encode().ljust(32, b'\0') + bytes(256)
    head = bytearray(24)
    head[0], head[1], head[12], head[23] = 0xE9, 1, chip, 1
    out = bytes(head) + struct.pack('<II', 0x40000000, len(seg)) + seg
    check = 0xEF
    for b in seg:
        check ^= b
    out += bytes((len(out) + 16 & ~15) - len(out) - 1) + bytes([check])
    return out + hashlib.sha256(out).digest()


def run(tmp, project='lsmod_demo', chip=18, **fields):
    d = tmp / 'src'
    d.mkdir(exist_ok=True)
    (d / 'demo.bin').write_bytes(image(project, chip))
    meta = dict(id='demo', name='DEMO', sub='a test', version='1.0', author='x', license='GPL-3.0',
                description='A test.', image='demo.bin') | fields
    (d / 'module.json').write_text(json.dumps(meta))
    return subprocess.run([sys.executable, str(ROOT / 'app-sdk/modules.py'), '--key', str(tmp / 'k.pem'),
                           '--out', str(tmp / 'site'), str(d)], capture_output=True, text=True)


with tempfile.TemporaryDirectory() as t:
    tmp = pathlib.Path(t)
    key = ec.generate_private_key(ec.SECP256R1())
    (tmp / 'k.pem').write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                                  serialization.NoEncryption()))
    for bad in (dict(project='someone_else'), dict(chip=9), dict(id='Bad Id'), dict(name=''), dict(version='x')):
        r = run(tmp, **bad)
        assert r.returncode and not (tmp / 'site').exists(), bad
    r = run(tmp)
    assert r.returncode == 0, r.stderr
    m, = json.loads((tmp / 'site/apps/modules.json').read_text())['modules']
    data = (tmp / 'site' / m['file']).read_bytes()
    assert m['size'] == len(data) and m['sha256'] == hashlib.sha256(data).hexdigest() and 'image' not in m
    key.public_key().verify(bytes.fromhex(m['signature']), hashlib.sha256(data).digest(),
                            ec.ECDSA(utils.Prehashed(hashes.SHA256())))
print('modules list: ok')
