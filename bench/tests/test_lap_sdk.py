"""Native SDK, C/Python manifest cross-checks and real test-generated P-256 signatures."""
import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import shutil
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('lap',ROOT/'app-sdk/lap.py')
lap=importlib.util.module_from_spec(spec);spec.loader.exec_module(lap)
INSPECT=Path(sys.argv.pop(1)).resolve()
BUILD=Path(tempfile.mkdtemp(prefix='ls-lap-sdk-'))      # its own: ctest runs the parts side by side
VERIFY=Path(sys.argv.pop(1)).resolve() if len(sys.argv)>1 and not sys.argv[1].startswith('NativeSDK') else None

def each(numbers,*command):
    """One start of a checker for many mutants: a bool for each."""
    numbers=list(numbers)
    r=subprocess.run([str(c) for c in command],input='\n'.join(map(str,numbers)),capture_output=True,text=True)
    assert r.returncode==0 and len(r.stdout.split())==len(numbers),(r.returncode,len(numbers),r.stdout[-200:],r.stderr)
    return [x=='1' for x in r.stdout.split()]

class NativeSDK(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.file=lap.build(ROOT/'bench/fixtures/lap',BUILD/'sdk-probe.lap')
        cls.data=cls.file.read_bytes()

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(BUILD,True)

    def test_exports(self):
        text=(ROOT/'components/apps/tui/ls_lap_exports.inc').read_text()
        table=re.findall(r'EXPORT\("([^"]+)",\s*(\w+)\)',text)
        names=[n for n,f in table]
        self.assertEqual(len(names),len(set(names)))
        allowlist=[line.strip() for line in (ROOT/'app-sdk/exports.txt').read_text().splitlines()
                   if line.strip() and not line.lstrip().startswith('#')]
        self.assertEqual(names,allowlist)
        h=(ROOT/'app-sdk/include/lakeshark_app.h').read_text()
        clean=re.sub(r'/\*.*?\*/','',h,flags=re.S)
        api=set(re.findall(r'\b(lap_\w+|malloc|calloc|realloc|free)\s*\([^;{}]*\)\s*;',clean))
        api.discard('lap_main')
        self.assertTrue(api<=set(names),api-set(names))
        for symbol in 'memcpy memset memmove memcmp strlen strnlen strcmp strncmp strcpy strncpy strcat strchr strrchr strstr snprintf vsnprintf atoi strtol strtoul strtof abs qsort sinf cosf tanf atan2f atanf sqrtf fabsf floorf ceilf roundf powf expf logf fmodf'.split():
            self.assertIn(symbol,names)
        for symbol in ('malloc','calloc','realloc','free'):
            self.assertEqual(dict(table)[symbol],'ls_lap_'+symbol)

    def test_cross_check(self):
        e=lap.Elf(self.data);self.assertEqual(e.manifest['id'],'probe')
        r=subprocess.run([str(INSPECT),str(self.file)],capture_output=True,text=True)
        self.assertEqual(r.returncode,0,r.stdout+r.stderr)
        self.assertEqual(r.stdout.splitlines(),['probe','PROBE','1.0'])
        # Header and section-table mutations must agree between implementations.
        places=[*range(52),*range(int.from_bytes(self.data[32:36],'little'),len(self.data))]
        exports=set((ROOT/'app-sdk/exports.txt').read_text().splitlines())
        for pos,c_ok in zip(places,each(places,INSPECT,'--flip',self.file)):
            b=bytearray(self.data);b[pos]^=0xff
            try:
                candidate=lap.Elf(b);candidate.check(exports);py_ok=True
            except (ValueError,UnicodeError,IndexError):py_ok=False
            self.assertEqual(py_ok,c_ok,f'offset {pos}')

    def test_relocations_and_compiler_helpers(self):
        e=lap.Elf(self.data);exports=set((ROOT/'app-sdk/exports.txt').read_text().splitlines());e.check(exports)
        imports=set()
        for s in e.sections:
            if s[1]==11:
                for o in range(s[4],s[4]+s[5],16):
                    ni,val,size,info,other,ndx=lap.struct.unpack_from('<IIIBBH',e.data,o)
                    if not ndx and ni:imports.add(e.string(e.sections[s[6]],ni))
        for name in ('__wrap___divdf3','__wrap___udivdi3','snprintf','malloc','sinf'):
            self.assertIn(name,imports)
        with self.assertRaisesRegex(ValueError,'needs'):
            e.check(set())

    def test_network_capability_and_example(self):
        f=lap.build(ROOT/'app-sdk/apps/tcp_probe',BUILD/'tcp_probe.lap')
        raw=f.read_bytes();e=lap.Elf(raw)
        self.assertEqual((e.manifest['api_major'],e.manifest['api_minor']),(2, 6))
        self.assertEqual(e.manifest['flags'],1)
        self.assertEqual(subprocess.run([str(INSPECT),str(f)],capture_output=True).returncode,0)
        offset=e.sections[e.names.index('.lap_app')][4]
        # MIC (bit 4) starts at API 2.4; unknown capability bits remain invalid.
        for major,minor,flags,valid in [(2,4,1,True),(2,3,1,True),(2,4,16,True),
                                      (2,3,16,False),(2,4,128,False),(2,5,0,True),(2,6,0,True),(2,7,0,True),(2,8,0,True),(2,9,0,True),(2,10,0,True),(2,11,0,True),(2,12,0,True),(2,13,0,True),(2,14,0,True),(2,15,0,True),(2,16,0,True),(2,17,0,True),(2,18,0,True),(2,19,0,True),(2,20,0,True),(2,21,0,True),(2,22,0,True),(2,23,0,True),(2,24,0,True),(2,25,0,True),(2,26,0,False),(2,0,0,True),
                                      (1,3,1,True),(1,2,1,False),(1,3,2,False)]:
            b=bytearray(raw);lap.struct.pack_into('<HH',b,offset+4,major,minor);b[offset+130]=flags
            path=BUILD/'network-manifest.lap';path.write_bytes(b)
            if valid:self.assertEqual(lap.Elf(b).manifest['flags'],flags)
            else:
                with self.assertRaises(ValueError):lap.Elf(b)
            self.assertEqual(subprocess.run([str(INSPECT),str(path)],capture_output=True).returncode==0,valid)

    def test_pin_roles_from_app_json(self):
        # app.json "pins" becomes the .lap_pins section the board reads when the app opens.
        f=lap.build(ROOT/'app-sdk/apps/pin_kit',BUILD/'pin_kit.lap')
        e=lap.Elf(f.read_bytes())
        self.assertEqual(e.manifest['pins'],['led1','btn1','buzzer','adc1','i2c2.sda','i2c2.scl'])
        self.assertEqual(subprocess.run([str(INSPECT),str(f)],capture_output=True).returncode,0)
        self.assertEqual(lap.Elf(self.data).manifest['pins'],[])
        with tempfile.TemporaryDirectory() as d:
            (Path(d)/'app.json').write_text('{"pins": ["led1", "gpio26"]}')
            with self.assertRaisesRegex(ValueError,'pins'):
                lap.pins_source(d,[])
            (Path(d)/'app.json').write_text('{"pins": ["led1", "led1", "btn1"]}')
            self.assertIn('LAP_PINS("led1 btn1")',lap.pins_source(d,[]))

    def test_signing(self):
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives import hashes,serialization
        if not VERIFY:self.skipTest('configure LAP_MBEDTLS_DIR to cross-check firmware verifier')
        # Generate test keys at runtime; only temporary public keys/files enter the build dir.
        key=ec.generate_private_key(ec.SECP256R1())
        pub=BUILD/'test-public.txt';pub.write_bytes(key.public_key().public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo))
        signed=BUILD/'signed-probe.lap';signed.write_bytes(self.data)
        with tempfile.TemporaryDirectory(prefix='ls-lap-key-') as tmp:
            private=Path(tmp)/'test.pem';private.write_bytes(key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
            lap.sign(signed,private)
            self.assertEqual(subprocess.run([str(VERIFY),str(signed),str(pub)],capture_output=True).returncode,0)
            lap.sign(signed,private) # re-sign replaces the previous trailer
            e=lap.Elf(signed.read_bytes());self.assertEqual(e.data,self.data);key.public_key().verify(e.sig,e.data,ec.ECDSA(hashes.SHA256()))
        raw=signed.read_bytes()
        for pos in (100,len(raw)-8,len(raw)-6,len(raw)-1):
            mutant=bytearray(raw);mutant[pos]^=1;bad=BUILD/'bad-signature.lap';bad.write_bytes(mutant)
            self.assertNotEqual(subprocess.run([str(VERIFY),str(bad),str(pub)],capture_output=True).returncode,0)
        self.assertEqual(each([len(raw)],VERIFY,signed,pub,'--cut'),[True])
        self.assertFalse(any(each(range(len(self.data)+1,len(raw)),VERIFY,signed,pub,'--cut')))
        wrong=ec.generate_private_key(ec.SECP256R1());pub.write_bytes(wrong.public_key().public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo))
        self.assertNotEqual(subprocess.run([str(VERIFY),str(signed),str(pub)],capture_output=True).returncode,0)

    def test_private_key_policy(self):
        with self.assertRaisesRegex(ValueError,'outside'):
            lap.keygen(ROOT/'bench/build-lap/forbidden.pem')
        with tempfile.TemporaryDirectory(prefix='ls-lap-keygen-') as tmp:
            p=Path(tmp)/'key.pem';lap.keygen(p);self.assertIn(b'PRIVATE KEY',p.read_bytes())
            with self.assertRaises(FileExistsError):lap.keygen(p)

if __name__=='__main__':unittest.main()
