#!/usr/bin/env python3
"""Build, inspect and sign LakeShark native ELF apps. No board connection."""
import argparse
import concurrent.futures
import glob
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(sys._MEIPASS) / 'app-sdk' if getattr(sys, 'frozen', False) else Path(__file__).resolve().parent
# Also support hosts loading lap.py with importlib rather than as a script.
sys.path.insert(0, str(ROOT))
from api_registry import version as sdk_api_version
MAX_BYTES = 512 * 1024
MAGIC = b'LSG1'
# HOME's tabs, in LAP_GROUP_* order (1-based on the board).
GROUPS = ('radio', 'field', 'system', 'user')


def group_source(directory, sources):
    """app.json's "group" as a LAP_GROUP line to compile in, unless the source
    already says LAP_GROUP itself. None when there is nothing to add."""
    meta = Path(directory) / 'app.json'
    if not meta.is_file(): return None
    group = json.loads(meta.read_text(encoding='utf-8')).get('group')
    if not group: return None
    if group not in GROUPS: raise ValueError('app.json group: one of ' + ', '.join(GROUPS))
    if any('LAP_GROUP(' in Path(s).read_text(encoding='utf-8', errors='replace') for s in sources): return None
    return '#include "lakeshark_app.h"\nLAP_GROUP(LAP_GROUP_%s);\n' % group.upper()

# The pin-map roles an app may list in app.json "pins" (firmware ls_upin.c).
PIN_ROLES = ('i2c2.sda', 'i2c2.scl', 'uart.rx', 'uart.tx', 'spi.cs', 'spi.irq', 'spi.busy', 'spi.rst',
             'btn1', 'btn2', 'btn3', 'btn4', 'buzzer', 'led1', 'led2', 'pwm1', 'pwm2', 'adc1', 'adc2')


def pins_source(directory, sources):
    """app.json's "pins" (the roles the app needs) as a LAP_PINS line to
    compile in, unless the source already says LAP_PINS. None when nothing."""
    meta = Path(directory) / 'app.json'
    if not meta.is_file(): return None
    pins = json.loads(meta.read_text(encoding='utf-8')).get('pins')
    if not pins: return None
    if not isinstance(pins, list) or any(p not in PIN_ROLES for p in pins):
        raise ValueError('app.json pins: a list of ' + ', '.join(PIN_ROLES))
    text = ' '.join(dict.fromkeys(pins))
    if len(text) > 59: raise ValueError('app.json pins: at most 59 characters of role names')
    if any('LAP_PINS(' in Path(s).read_text(encoding='utf-8', errors='replace') for s in sources): return None
    return '#include "lakeshark_app.h"\nLAP_PINS("%s");\n' % text


def supports_api(major, minor):
    current_major, current_minor = sdk_api_version(ROOT)
    return (major == 1 and 0 <= minor <= 3) or (major == current_major and 0 <= minor <= current_minor)


def signature_parts(data):
    if data[-4:] != MAGIC:
        return data, None
    if len(data) < 6:
        raise ValueError('truncated signature trailer')
    n = struct.unpack_from('<H', data, len(data)-6)[0]
    if not 8 <= n <= 72 or n + 6 >= len(data):
        raise ValueError('invalid signature length')
    return data[:-n-6], data[-n-6:-6]

class Elf:
    def __init__(self, data):
        if len(data) > MAX_BYTES:
            raise ValueError('larger than 512 KB')
        self.data, self.sig = signature_parts(data)
        d = self.data
        def bounds(o,n):
            if o < 0 or n < 0 or o+n > len(d):
                raise ValueError('ELF range outside file')
        self.bounds = bounds
        bounds(0,52)
        if d[:7] != b'\x7fELF\x01\x01\x01':
            raise ValueError('needs little-endian ELF32')
        h = struct.unpack_from('<HHIIIIIHHHHHH',d,16)
        typ,machine,ver,self.entry,ph,sh,flags,eh,pe,np,se,ns,si = h
        if (typ,machine,ver,eh,se)!=(3,243,1,52,40) or not 1<ns<=128 or not 0<si<ns or np>16 or (np and pe!=32) or sh%4 or ph%4:
            raise ValueError('invalid ELF header')
        bounds(sh,ns*40); bounds(ph,np*32)
        self.sections = [struct.unpack_from('<10I',d,sh+i*40) for i in range(ns)]
        if any(self.sections[0]): raise ValueError('nonzero null section')
        strings=self.sections[si]
        def string(s,index):
            if s[1]!=3 or index>=s[5]: raise ValueError('invalid string index')
            bounds(s[4],s[5]); end=d.find(b'\0',s[4]+index,min(s[4]+s[5],s[4]+index+256))
            if end<0: raise ValueError('unterminated ELF string')
            return d[s[4]+index:end].decode('latin1')
        self.string=string
        self.names=[]
        occupied=[(0,52),(sh,sh+ns*40)] + ([(ph,ph+np*32)] if np else [])
        for s in self.sections:
            name=string(strings,s[0]); self.names.append(name)
            if s[4]>len(d) or s[5]>4*1024*1024 or s[6]>=ns or (s[8] and (s[8]>65536 or s[8]&(s[8]-1))):
                raise ValueError('invalid section')
            if s[1]!=8 and s[5]:
                bounds(s[4],s[5]); a,b=s[4],s[4]+s[5]
                if any(a<y and x<b for x,y in occupied): raise ValueError('overlapping sections/tables')
                occupied.append((a,b))
        if max(y for x,y in occupied)!=len(d): raise ValueError('unrecognized trailing ELF data')
        self.segments=[]; end=0
        for i in range(np):
            p=struct.unpack_from('<8I',d,ph+i*32); t,o,a,_,f,m,fl,al=p
            bounds(o,f)
            if m<f or a+m>4*1024*1024 or (al and (al>65536 or al&(al-1))): raise ValueError('invalid segment')
            if t==1 and m:
                if a<end: raise ValueError('unordered/overlapping segments')
                end=a+m; self.segments.append(p)
        if self.names.count('.lap_app')!=1: raise ValueError('missing/duplicate .lap_app')
        s=self.sections[self.names.index('.lap_app')]
        if s[1]!=1 or s[5]!=228 or not s[2]&2 or s[4]%4: raise ValueError('invalid .lap_app')
        self.prefix=d[s[4]:s[4]+198]
        magic,major,minor=struct.unpack_from('<IHH',self.prefix)
        # Accept the supported legacy family and current header minor versions.
        if magic!=0x3150414c or not supports_api(major, minor): raise ValueError('unsupported LAP API')
        self.manifest={'magic':magic,'api_major':major,'api_minor':minor}
        off=8
        for name,n in [('id',32),('name',16),('sub',32),('version',16),('author',24)]:
            field=self.prefix[off:off+n]; off+=n
            if b'\0' not in field: raise ValueError('unterminated '+name)
            self.manifest[name]=field.split(b'\0')[0].decode('utf-8',errors='surrogateescape')
        if not re.fullmatch(r'[a-z0-9_.-]{1,31}',self.manifest['id']) or self.manifest['id'] in ('.','..') or not self.manifest['name']:
            raise ValueError('invalid id/name')
        icon,color,flags,reserved=self.prefix[128:132]
        known=(63 if minor>=6 else 31 if minor>=4 else 15 if minor>=1 else 7) if major>=2 else 1   # NETWORK; 2.0 adds RADIO_RX and RADIO_TX; 2.1 SERVICE
        if icon>12 or color>15 or flags & ~known or (flags and major==1 and minor<3) or reserved: raise ValueError('invalid icon/color/reserved')
        art=[]
        for y in range(6):
            row=self.prefix[132+y*11:143+y*11]
            if b'\0' not in row or any(c and not 32<=c<=126 for c in row): raise ValueError('invalid icon art')
            art.append(row.split(b'\0')[0].decode('ascii'))
        self.manifest.update(icon=icon,color=color,flags=flags,reserved=reserved,icon_art=art,signature_present=self.sig is not None,signature_checked=False,size=len(data))
        # LAP_GROUP: the HOME tab, '' when the app does not say (the board then goes by its capabilities).
        group=''
        if '.lap_group' in self.names:
            s=self.sections[self.names.index('.lap_group')]
            g=d[s[4]:s[4]+8] if s[1]==1 and s[5]==8 else b''
            if g[:4]==b'LGP1' and 1<=g[4]<=len(GROUPS): group=GROUPS[g[4]-1]
        self.manifest['group']=group
        # LAP_PINS: the pin-map roles the app needs, [] when it lists none.
        pins=[]
        if '.lap_pins' in self.names:
            s=self.sections[self.names.index('.lap_pins')]
            g=d[s[4]:s[4]+64] if s[1]==1 and s[5]==64 else b''
            if g[:4]==b'LPN1': pins=g[4:].split(b'\0')[0].decode('ascii','replace').split()
        self.manifest['pins']=pins
        # LAP_SCREENSAVER: offered under SETTINGS > DISPLAY > Screensaver.
        saver=False
        if '.lap_saver' in self.names:
            s=self.sections[self.names.index('.lap_saver')]
            g=d[s[4]:s[4]+8] if s[1]==1 and s[5]==8 else b''
            saver=g[:4]==b'LSV1' and g[4]>=1
        self.manifest['screensaver']=saver
        # LAP_ICON_PX: the colour icon as 18 rows of 20 ('0'-'9', 'a'-'f' a colour, '.' clear), read as the
        # board reads it (ls_lap_icon_read); [] without one, or when a row holds anything else.
        icon_px=[]
        if '.lap_icon' in self.names:
            s=self.sections[self.names.index('.lap_icon')]
            g=d[s[4]:s[4]+4+18*21] if s[1]==1 and s[5]>=4+18*21 else b''
            if g[:4]==b'LIC1':
                rows=[g[4+y*21:4+y*21+20].decode('latin1').lower().replace(' ','.').replace(chr(0),'.') for y in range(18)]
                if all(re.fullmatch(r'[0-9a-f.]{20}',r) for r in rows): icon_px=rows
        self.manifest['icon_px']=icon_px

    def mapped(self,a,n,flags=0):
        return any(p[6]&flags==flags and p[2]<=a and a+n<=p[2]+p[5] for p in self.segments)

    def check(self,exports):
        if int.from_bytes(self.data[36:40],'little')&~1!=2: raise ValueError('needs ilp32f RISC-V ABI')
        if any(p[6]&3==3 for p in self.segments): raise ValueError('writable executable segment')
        if self.entry%2 or not self.mapped(self.entry,2,1): raise ValueError('unmapped entry')
        d=self.data
        for s in self.sections:
            if s[2]&2 and not self.mapped(s[3],s[5]): raise ValueError('unmapped section')
            if s[1]==9 or s[2]&0x400: raise ValueError('REL/TLS unsupported')
            if s[1] in (2,11):
                if s[4]%4 or s[9]!=16 or s[5]%16: raise ValueError('invalid symbols')
                st=self.sections[s[6]]
                for o in range(s[4],s[4]+s[5],16):
                    ni,val,size,info,other,ndx=struct.unpack_from('<IIIBBH',d,o)
                    name=self.string(st,ni)
                    if not ndx and val: raise ValueError('nonzero undefined symbol value')
                    if not ndx and name and name not in exports: raise ValueError('needs '+name)
                    if ndx and ndx!=0xfff1 and (ndx>=len(self.sections) or not self.mapped(val,size)): raise ValueError('invalid symbol range')
            if s[1]==4:
                t=self.sections[s[6]]
                if s[4]%4 or s[9]!=12 or s[5]%12 or t[1] not in (2,11) or t[9]!=16 or t[5]%16 or s[7]>=len(self.sections): raise ValueError('bad relocations')
                for o in range(s[4],s[4]+s[5],12):
                    addr,info,addend=struct.unpack_from('<III',d,o); typ=info&255
                    if typ not in (0,1,3,5) or info>>8>=t[5]//16 or (typ and (addr%4 or not self.mapped(addr,4,2))):
                        raise ValueError('unsupported or text relocation')
                    if typ==3 and not self.mapped(addend,0): raise ValueError('bad relative addend')

class CompilerMissing(ValueError):
    pass


def compiler():
    override = os.environ.get('LAP_CC')
    if override:
        found = shutil.which(override)
        if found: return Path(found)
        raise CompilerMissing('App compiler not found at LAP_CC. Use Get the compiler in Studio or fix LAP_CC.')
    exe='riscv32-esp-elf-gcc'+('.exe' if os.name=='nt' else '')
    if os.name == 'nt':
        import toolchain
        local = toolchain.compiler_path()
        if local.is_file(): return local
    found=shutil.which(exe)
    if found: return Path(found)
    roots=[os.environ.get('IDF_TOOLS_PATH',''), str(Path.home()/'.espressif'), 'C:/Espressif']
    choices=[]
    for root in filter(None,roots):
        choices+=glob.glob(root+'/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/'+exe)
        choices+=glob.glob(root+'/riscv32-esp-elf/*/riscv32-esp-elf/bin/'+exe)
    if not choices: raise CompilerMissing('App compiler missing. Use Get the compiler in Studio (or set LAP_CC / IDF_TOOLS_PATH).')
    return Path(sorted(choices)[-1])

class CompileError(ValueError):
    """The compiler or linker said no; .output is what it printed."""
    def __init__(self,output):
        super().__init__('compile failed'); self.output=output

def project_sources(directory):
    """Shared source layout: top-level C plus src/, excluding build outputs,
    also the ones a build that was stopped left behind."""
    directory = Path(directory)
    return sorted(f for f in directory.glob('*.c') if '.lap.group.' not in f.name) + sorted((directory/'src').rglob('*.c'))


CFLAGS=['-march=rv32imafc_zicsr_zifencei','-mabi=ilp32f','-Os','-fPIC','-ffunction-sections','-fdata-sections','-fvisibility=hidden']

def library(cc):
    """lib/*.c as objects, compiled once for this SDK and this compiler and kept in
    the temporary folder: they are most of a small app's build. Each has its .ci
    call graph beside it (lsdk check)."""
    lib=ROOT/'lib'; sources=sorted(lib.glob('*.c')); seal=hashlib.sha256((str(cc)+' '.join(CFLAGS)).encode())
    for f in [*sorted(lib.glob('*.[ch]')),*sorted((ROOT/'include').rglob('*.h'))]: seal.update(f.name.encode()+f.read_bytes())
    home=Path(tempfile.gettempdir())/('lsdk-library-'+seal.hexdigest()[:20])
    objects=[home/(f.stem+'.o') for f in sources]
    if all(o.is_file() for o in objects): return objects
    work=Path(tempfile.mkdtemp(prefix='lsdk-library-')); flags={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {}
    def one(f):
        r=subprocess.run([str(cc),*CFLAGS,'-fcallgraph-info=su','-I'+str(ROOT/'include'),'-I'+str(lib),'-c',str(f),'-o',str(work/(f.stem+'.o'))],capture_output=True,text=True,errors='replace',**flags)
        if r.returncode: raise CompileError(r.stdout+r.stderr)
    try:
        with concurrent.futures.ThreadPoolExecutor(3) as pool: list(pool.map(one,sources))
        try: work.rename(home)
        except OSError:                                  # another build finished it first, or an old one was cut short
            home.mkdir(exist_ok=True)
            for f in work.iterdir():
                try: os.replace(f,home/f.name)
                except OSError: pass
    finally: shutil.rmtree(work,ignore_errors=True)
    return objects

def build(directory,output=None,log=None):
    """Compile every .c in directory into a .lap. The compiler's messages go
    to stderr, or into the list `log` when one is given (lsdk parses them)."""
    directory=Path(directory).resolve(); cc=compiler()
    sources=project_sources(directory)
    if not sources: raise ValueError('no .c files in '+str(directory))
    grouping=''.join(t for t in (group_source(directory,sources),pins_source(directory,sources)) if t) or None
    sources += library(cc)
    output=Path(output) if output else directory/(directory.name+'.lap')
    output.parent.mkdir(parents=True,exist_ok=True)
    fd,temp_name=tempfile.mkstemp(prefix=output.name+'.',suffix='.build',dir=output.parent)
    os.close(fd);temporary=Path(temp_name)
    if grouping:   # app.json's "group" and "pins", compiled in as the .lap_group and .lap_pins sections
        fd,group_name=tempfile.mkstemp(prefix=output.name+'.group.',suffix='.c',dir=output.parent)
        with os.fdopen(fd,'w',encoding='utf-8') as f: f.write(grouping)
        sources.append(Path(group_name))
    args=[*CFLAGS,'-shared','-nostdlib','-nostartfiles','-e','lap_main','-Wl,--gc-sections',
          '-Wl,-Bsymbolic,--exclude-libs,ALL,-z,noexecstack,-z,max-page-size=4096', '-I'+str(ROOT/'include'), '-I'+str(ROOT/'lib'), '-I'+str(directory),
          *map(str,sources),'-lgcc','-o',str(temporary)]
    wraps=['-Wl,--wrap='+n.removeprefix('__wrap_') for n in (ROOT/'exports.txt').read_text().splitlines() if n.startswith('__wrap_')]
    try:
        flags = {'creationflags': subprocess.CREATE_NO_WINDOW} if getattr(sys, 'frozen', False) and os.name == 'nt' else {}
        r=subprocess.run([str(cc),*args,*wraps],capture_output=True,text=True,errors='replace',**flags)
        said=r.stdout+r.stderr
        if log is not None: log.append(said)
        elif said: sys.stderr.write(said)
        if r.returncode: raise CompileError(said)
        strip=cc.with_name(cc.name.replace('gcc','strip'))
        subprocess.run([str(strip),'--strip-unneeded','--remove-section=.comment','--remove-section=.riscv.attributes',str(temporary)],check=True,**flags)
        e=Elf(temporary.read_bytes());e.check(set((ROOT/'exports.txt').read_text().splitlines()))
        temporary.replace(output)
    finally:
        temporary.unlink(missing_ok=True)
        if grouping: Path(group_name).unlink(missing_ok=True)
    if log is None: print(f'{output}: {len(e.data)} bytes; {e.manifest["id"]} {e.manifest["version"]}')
    return output

def keygen(path):
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives import serialization
    p=Path(path).resolve(); repo=ROOT.parent
    if p.is_relative_to(repo): raise ValueError('private key must be outside the repository')
    key=ec.generate_private_key(ec.SECP256R1())
    with p.open('xb') as f:
        if os.name!='nt': os.chmod(p,0o600)
        f.write(key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,serialization.NoEncryption()))
    print(key.public_key().public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo).decode(),end='')

def sign(path,keypath):
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives import serialization,hashes
    p=Path(path); e=Elf(p.read_bytes())
    key=serialization.load_pem_private_key(Path(keypath).read_bytes(),password=None)
    if not isinstance(key,ec.EllipticCurvePrivateKey) or not isinstance(key.curve,ec.SECP256R1): raise ValueError('needs ECDSA P-256 key')
    sig=key.sign(e.data,ec.ECDSA(hashes.SHA256()))
    result=e.data+sig+struct.pack('<H',len(sig))+MAGIC
    if len(result)>MAX_BYTES: raise ValueError('signed file exceeds 512 KB')
    tmp=p.with_suffix(p.suffix+'.tmp');tmp.write_bytes(result);tmp.replace(p)
    print(f'{p}: signed; sha256 {hashlib.sha256(result).hexdigest()}')

def main():
    p=argparse.ArgumentParser(description=__doc__); sub=p.add_subparsers(dest='cmd',required=True)
    b=sub.add_parser('build');b.add_argument('directory');b.add_argument('-o','--output')
    i=sub.add_parser('info');i.add_argument('file')
    k=sub.add_parser('keygen');k.add_argument('path')
    s=sub.add_parser('sign');s.add_argument('file');s.add_argument('--key',required=True)
    a=p.parse_args()
    try:
        if a.cmd=='build': build(a.directory,a.output)
        elif a.cmd=='info': print(json.dumps(Elf(Path(a.file).read_bytes()).manifest,indent=2))
        elif a.cmd=='keygen': keygen(a.path)
        else: sign(a.file,a.key)
    except (ValueError,OSError,subprocess.CalledProcessError) as ex:
        p.exit(1,'lap: '+str(ex)+'\n')

if __name__=='__main__': main()
