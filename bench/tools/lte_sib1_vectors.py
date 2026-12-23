# SPDX-License-Identifier: GPL-3.0-or-later
"""SIB1 on cells the recordings do not have: every bandwidth, 1/2/4 antenna
ports, both PHICH lengths, spread resource blocks and combining. The
transmitter here is written forwards from TS 36.211/36.212/36.213 with NumPy
and shares nothing with the decoder."""
import ctypes as c, pathlib, subprocess, sys, tempfile
import numpy as np

root=pathlib.Path(__file__).resolve().parents[2]
cell=root/"components/lakeshark/apps/cell"
_build=tempfile.TemporaryDirectory(prefix="lte_sib1_",ignore_cleanup_errors=True)
lib=pathlib.Path(_build.name)/"sib1.dll"
subprocess.run(["gcc","-std=c99","-O2","-shared",*(["-fPIC"] if sys.platform!="win32" else []),"-o",str(lib),
                str(cell/"lte_sib1.c"),str(cell/"lte_code.c"),"-lm"],check=True)
dll=c.CDLL(str(lib))
class Mib(c.Structure): _fields_=[(n,c.c_int) for n in "n_rb ports duration resource sfn frames first".split()]+[("payload",c.c_uint32)]
class Cell(c.Structure): _fields_=[(n,c.c_int) for n in "pci hits pairs cfo".split()]+[("pss",c.c_float),("sss",c.c_float),("tdd",c.c_bool)]
class Plmn(c.Structure): _fields_=[("mcc",c.c_uint16),("mnc",c.c_uint16),("digits",c.c_uint8),("reserved",c.c_bool)]
class Info(c.Structure): _fields_=[("plmns",c.c_int),("plmn",Plmn*6),("cell_id",c.c_uint32),("tac",c.c_uint16),("band",c.c_int),("rx",c.c_int),
    ("barred",c.c_bool),("resel",c.c_bool),("csg",c.c_bool),("tdd",c.c_bool),("tdd_config",c.c_int),("tdd_special",c.c_int),
    ("schedules",c.c_int),("mask",c.c_uint32),("window",c.c_int),("tag",c.c_int)]
class Result(c.Structure): _fields_=[("info",Info)]+[(n,c.c_int) for n in "sfn occasions cfi aggregation rb_start n_prb tbs rv combined".split()]+[
    ("distributed",c.c_bool),("bytes",c.c_int),("message",c.c_uint8*280)]
dll.lte_sib1_workspace_size.restype=c.c_size_t
dll.lte_sib1_find.restype=c.c_bool
dll.lte_sib1_find.argtypes=[c.c_void_p,c.c_size_t,c.c_uint32,c.POINTER(Cell),c.POINTER(Mib),c.c_double,c.c_void_p,c.POINTER(Result),c.c_void_p,c.c_void_p]
workspace=c.create_string_buffer(dll.lte_sib1_workspace_size())

def gold(seed,count):
    n=1600+count+31;x1=np.zeros(n,int);x2=np.zeros(n,int);x1[0]=1
    for i in range(31):x2[i]=seed>>i&1
    for i in range(n-31):x1[i+31]=x1[i+3]^x1[i];x2[i+31]=x2[i+3]^x2[i+2]^x2[i+1]^x2[i]
    return x1[1600:1600+count]^x2[1600:1600+count]
def crc(bits,poly,width):
    reg=0
    for b in list(bits)+[0]*width:
        reg=reg<<1|int(b)
        if reg>>width:reg^=poly|1<<width
    return [reg>>i&1 for i in range(width-1,-1,-1)]
def binary(v,n):return [v>>i&1 for i in range(n-1,-1,-1)]
def qpsk(b):b=np.asarray(b).reshape(-1,2);return ((1-2*b[:,0])+1j*(1-2*b[:,1]))/np.sqrt(2)
C_TURBO=[0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30,1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31]
C_CONV=[1,17,9,25,5,21,13,29,3,19,11,27,7,23,15,31,0,16,8,24,4,20,12,28,2,18,10,26,6,22,14,30]
def interleave(values,columns):
    rows=-(-len(values)//32);v=[None]*(32*rows-len(values))+list(values)
    return [v[32*r+p] for p in columns for r in range(rows)]
def convolutional(bits):
    out=[];n=len(bits)
    for g in (0o133,0o171,0o165):
        taps=[i for i in range(7) if g>>(6-i)&1]
        out.append([sum(bits[(k-t)%n] for t in taps)&1 for k in range(n)])
    return out
def rate_conv(bits,e):
    w=[x for s in convolutional(bits) for x in interleave(s,C_CONV) if x is not None]
    return [w[i%len(w)] for i in range(e)]
QPP={232:(85,58),320:(21,120),992:(65,124),2240:(209,420)}
# TS 36.213 table 7.1.7.2.1-1, columns 2 and 3, the entries used here.
TBS={0:{9:296},1:{4:208,16:968,26:2216}}
def turbo(bits,e,rv):
    k=len(bits);f1,f2=QPP[k]
    def rsc(u):
        s=[0,0,0];x=[];z=[]
        for i in range(k+3):
            d=u[i] if i<k else s[1]^s[2]
            a=d^s[1]^s[2];x.append(d);z.append(a^s[0]^s[2]);s=[a,s[0],s[1]]
        return x,z
    x,z=rsc(bits);x2,z2=rsc([bits[(f1*i+f2*i*i)%k] for i in range(k)])
    d0=x[:k]+[x[k],z[k+1],x2[k],z2[k+1]]
    d1=z[:k]+[z[k],x[k+2],z2[k],x2[k+2]]
    d2=z2[:k]+[x[k+1],z[k+2],x2[k+1],z2[k+2]]
    v0,v1=interleave(d0,C_TURBO),interleave(d1,C_TURBO)
    size=len(v0);dummy=size-k-4;y=[None]*dummy+d2;rows=size//32
    v2=[y[(C_TURBO[n//rows]+32*(n%rows)+1)%size] for n in range(size)]
    w=v0+[b for p in zip(v1,v2) for b in p]
    at=rows*(2*-(-len(w)//(8*rows))*rv+2);out=[]
    while len(out)<e:
        if w[at%len(w)] is not None:out.append(w[at%len(w)])
        at+=1
    return out

def spread(rb,gap2,vrb):
    """Table 6.2.3.2-1 and the 4-column block interleaver, written out as a table."""
    gap=next(g for top,g in ((10,-(-rb//2)),(11,4),(19,8),(26,12),(44,18),(63,27),(79,32),(110,48)) if rb<=top)
    if gap2:gap=9 if rb<=63 else 16
    count=rb//(2*gap)*2*gap if gap2 else 2*min(gap,rb-gap)
    unit=2*gap if gap2 else count
    p=1 if rb<=10 else 2 if rb<=26 else 3 if rb<=63 else 4
    rows=-(-unit//(4*p))*p;null=4*rows-unit
    table=[[None]*4 for _ in range(rows)];n=0
    for r in range(rows):
        for q in range(4):
            if r>=rows-null//2 and q in (1,3):continue
            table[r][q]=n;n+=1
    order=[table[r][q] for q in range(4) for r in range(rows) if table[r][q] is not None]
    even=order.index(vrb%unit);result=[]
    for at in (even,(even+unit//2)%unit):
        result.append(at+unit*(vrb//unit)+(0 if at<unit//2 else gap-unit//2))
    return result

def message(tac,cell_id):
    b=[0,1, 0,0,0, 0, 0,0,0, 1]+binary(3,4)+binary(1,4)+binary(0,4)+[1]+binary(2,4)+binary(6,4)+binary(0,4)+[1]
    b+=binary(tac,16)+binary(cell_id,28)+[1,0,0]+[0]+binary(10,6)+binary(40,6)+binary(0,5)+binary(1,3)+binary(0,5)+binary(4,3)+binary(9,5)
    return b

def transmit(rb,ports,pci,sfns,mcs,column,length,first,cfi,extended,ng,level,distributed=False,gap2=False,noise=.05,rate=None,spoil=False,damage_grant=False,tdd=None):
    """tdd is None, or how many times over the subframe carries PHICH (0 to 2)."""
    rng=np.random.default_rng(pci);sc=12*rb;nfft=2048;fs=30720000
    k=TBS[column][mcs]+24
    body=message(1234,0x5a5a5a5);body=body+[0]*(k-24-len(body))
    coded=body+crc(body,0x864CFB,24)
    if spoil:coded[40]^=1
    total=np.zeros(len(sfns)*2*fs//100+4000,complex)
    shift=pci%6
    # each antenna's own fading: two paths
    paths=[(rng.normal(size=2)+1j*rng.normal(size=2))*[1,.5] for _ in range(ports)]
    control=cfi+(rb<=10)
    for count,sfn in enumerate(sfns):
        grid=np.zeros((ports,14,sc),complex);busy=np.zeros((14,sc),bool)
        for port in range(4):
            for l in ((0,4,7,11) if port<2 else (1,8)):
                slot,s=10+l//7,l%7
                v={0:0 if s==0 else 3,1:3 if s==0 else 0,2:3*(slot%2),3:3+3*(slot%2)}[port]
                pos=(v+shift)%6+6*np.arange(2*rb)
                # one-port cells still leave port 1's control-region tones empty
                if port<max(ports,2 if l==0 else 1):busy[l,pos]=True
                if port<ports:
                    g=gold(1024*(7*(slot+1)+s+1)*(2*pci+1)+2*pci+1,440)
                    grid[port,l,pos]=qpsk(g)[110-rb:110+rb]
        def place(symbols,cells):
            symbols=np.asarray(symbols)
            for i in range(0,len(symbols),2):
                (l0,k0),(l1,k1)=cells[i],cells[i+1];a,b=symbols[i],symbols[i+1]
                if ports==1:grid[0,l0,k0],grid[0,l1,k1]=a,b;continue
                p=0 if ports==2 else i//2%2;q=1 if ports==2 else p+2
                grid[p,l0,k0]=a/2**.5;grid[p,l1,k1]=b/2**.5
                grid[q,l0,k0]=-np.conj(b)/2**.5;grid[q,l1,k1]=np.conj(a)/2**.5
        groups={}
        for l in range(control):
            size=6 if l==0 or (l==1 and ports==4) else 4
            for f in range(0,sc,size):groups[l,f]=[(l,x) for x in range(f,f+size) if not busy[l,x]]
        assert all(len(g)==4 for g in groups.values())
        word=[[0,1,1],[1,0,1],[1,1,0]][cfi-1]*11
        bits=np.array(word[:32])^gold(6*(2*pci+1)*512+pci,32);symbols=qpsk(bits);left=dict(groups)
        for i in range(4):
            f=(6*(pci%(2*rb))+i*rb//2*6)%sc
            place(symbols[4*i:4*i+4],left.pop((0,f)))
        per=[[g for g in sorted(left) if g[0]==l] for l in range(control)]
        n_phich=int(np.ceil([1/6,.5,1,2][ng]*rb/8-1e-9))*(1 if tdd is None else tdd)
        for m in range(n_phich):
            for i in range(3):
                l=i if extended else 0;size=len(per[l])
                cells=left.pop(per[l][(pci*size//len(per[0])+m+i*size//3)%size])
                place(qpsk(rng.integers(0,2,8)),cells)
        # frequency first over the groups, as 6.8.5 walks them: k then l
        order=sorted(left,key=lambda g:(g[1],g[0]));quads=len(order)
        riv=rb*(length-1)+first if length-1<=rb//2 else rb*(rb-length+1)+rb-1-first
        width=int(np.ceil(np.log2(rb*(rb+1)/2)))
        rv=[0,2,3,1][sfn//2%4]
        dci=[1,int(distributed)]+binary(riv,width)+binary(mcs,5)+[0]*(3 if tdd is None else 4)+[int(gap2)]+binary(rv,2)+[0,column]+([] if tdd is None else [1,0])
        if len(dci) in (12,14,16,20,24,26,32,40,44,56):dci.append(0)
        dci+=[1-b for b in crc(dci,0x1021,16)]
        if damage_grant:dci[5]^=1
        stream=rng.integers(0,2,8*quads);start=4*72 if quads//9>=4+level and level==4 else 0
        stream[start:start+72*level]=rate_conv(dci,72*level)
        stream^=gold(5*512+pci,8*quads)
        z=qpsk(stream).reshape(-1,4)
        w=[x for x in interleave(range(quads),C_CONV) if x is not None]
        for i,g in enumerate(order):place(z[w[(i+pci)%quads]],left[g])
        cells=[];blocks=[{first+i for i in range(length)}]*2
        if distributed:
            where=[spread(rb,gap2,first+i) for i in range(length)];blocks=[{p[s] for p in where} for s in (0,1)]
        for l in range(control,14):
            for f in range(sc):
                if f//12 not in blocks[l//7] or busy[l,f] or (l in ((5,6) if tdd is None else (13,)) and sc//2-36<=f<sc//2+36):continue
                cells.append((l,f))
        data=np.array(turbo(coded,2*len(cells),rv))^gold((0xffff<<14)+5*512+pci,2*len(cells))
        place(qpsk(data),cells)
        # other users fill the rest
        for l in range(control,14):
            free=[f for f in range(sc) if not busy[l,f] and not grid[0,l,f] and not (ports>1 and grid[1,l,f])]
            grid[0,l,free]=qpsk(rng.integers(0,2,2*len(free)))
        at=1000+(sfn-sfns[0])*fs//100+5*fs//1000
        for l in range(14):
            useful=at+15360*(l//7)+160+2192*(l%7);cp=160 if l%7==0 else 144
            for p in range(ports):
                spectrum=np.zeros(nfft,complex);spectrum[-sc//2:]=grid[p,l,:sc//2];spectrum[1:sc//2+1]=grid[p,l,sc//2:]
                x=np.fft.ifft(spectrum)*nfft/np.sqrt(sc);x=np.r_[x[-cp:],x]
                for delay,gain in zip((0,30),paths[p]):total[useful-cp+delay:useful+nfft+delay]+=gain*x
    # to the receiver's rate, by the spectrum
    rate=rate or 10000000;n=len(total)-len(total)%3072;spectrum=np.fft.fft(total[:n]);m=n*(rate//1000)//30720
    keep=min(m,n)//2;small=np.zeros(m,complex);small[:keep]=spectrum[:keep];small[-keep:]=spectrum[-keep:]
    signal=np.fft.ifft(small)*m/n
    signal=signal*np.exp(2j*np.pi*430*np.arange(m)/rate)
    scale=np.sqrt(np.mean(abs(signal[abs(signal)>1e-3])**2))
    signal=signal/scale+(rng.normal(size=m)+1j*rng.normal(size=m))*noise
    raw=np.clip(np.rint(np.column_stack((signal.real,signal.imag))*25+127.5),0,255).astype(np.uint8).ravel()
    return raw,1000*rate/fs,rate

def receive(raw,start,rate,pci,rb,ports,extended,ng,sfn,tdd=False):
    mib=Mib(rb,ports,int(extended),ng,sfn,2,0,0);out=Result()
    ok=dll.lte_sib1_find(raw.ctypes.data,len(raw)//2,rate,c.byref(Cell(pci,3,2,400,1,1,tdd)),c.byref(mib),start,workspace,c.byref(out),None,None)
    return ok,out

cases=[ # rb ports pci mcs col len first cfi ext ng level rate  options
    (6,1,11,4,1,6,0,2,False,2,4,2000000,{}),
    (15,1,503,9,0,4,3,3,True,3,4,5000000,{}),
    (15,2,88,4,1,6,2,3,False,0,4,4000000,{"distributed":True}),
    (25,2,301,4,1,4,9,2,False,1,8,8000000,{}),
    (25,4,150,9,0,8,11,3,False,2,4,8000000,{}),
    (25,2,77,16,1,24,0,2,False,2,8,8000000,{"distributed":True}),
    (50,1,5,9,0,6,30,1,False,2,4,10000000,{}),
    (50,4,244,4,1,5,7,2,False,2,8,10000000,{"distributed":True}),
    (50,2,400,16,1,16,1,3,True,3,8,10000000,{"distributed":True,"gap2":True}),
    (50,2,244,4,1,6,40,3,False,2,8,8000000,{}),
    (75,2,33,9,0,12,20,2,False,0,4,16000000,{}),
    (75,4,257,26,1,40,5,3,True,1,8,16000000,{"distributed":True}),
    (100,2,499,26,1,60,30,3,False,3,8,20000000,{}),
    (100,2,310,9,0,8,50,2,False,1,8,20000000,{"tdd":0}),
    (100,4,29,16,1,30,3,3,True,2,4,20000000,{"tdd":1,"distributed":True}),
    (50,1,222,4,1,6,22,2,False,2,8,10000000,{"tdd":2}),
    (25,2,8,4,1,6,10,3,False,1,4,8000000,{"tdd":1}),
    (100,4,120,4,1,9,2,1,False,2,8,20000000,{"distributed":True,"gap2":True}),
]
def run(case):
    rb,ports,pci,mcs,col,length,first,cfi,ext,ng,level,rate,opt=case
    raw,start,rate=transmit(rb,ports,pci,[40],mcs,col,length,first,cfi,ext,ng,level,rate=rate,**opt)
    return receive(raw,start,rate,pci,rb,ports,ext,ng,40,opt.get("tdd") is not None)
failed=0
def expect(name,condition):
    global failed
    print("ok  " if condition else "FAIL",name);failed+=not condition
for case in cases:
    ok,r=run(case);i=r.info
    good=ok and (i.tac,i.cell_id,i.plmn[0].mcc,i.plmn[0].mnc,i.band,i.window,i.tag)==(1234,0x5a5a5a5,310,260,41,15,9)
    grant=(r.cfi,r.aggregation,r.n_prb,r.rb_start,r.distributed)==(case[7],case[10],case[5],case[6],case[12].get("distributed",False))
    expect(f"{case[0]:3} RB {case[1]} ports pci {case[2]} {case[12] or ''}",good and grant)
base=dict(rb=25,ports=2,pci=301,mcs=16,column=1,length=4,first=9,cfi=2,extended=False,ng=1,level=8,rate=8000000)
raw,start,rate=transmit(sfns=[40,42,44,46],noise=.75,**base)
ok,r=receive(raw,start,rate,301,25,2,False,1,40)
expect(f"a block too weak on its own is combined ({r.combined} transmissions)",ok and r.combined>1)
raw,start,rate=transmit(sfns=[40],spoil=True,**base)
expect("a damaged message is refused",not receive(raw,start,rate,301,25,2,False,1,40)[0])
raw,start,rate=transmit(sfns=[40],damage_grant=True,**base)
expect("a damaged grant is refused",not receive(raw,start,rate,301,25,2,False,1,40)[0])
raw,start,rate=transmit(sfns=[40],**base)
expect("an odd frame holds no SIB1",not receive(raw,start,rate,301,25,2,False,1,41)[0])
if hasattr(c,"windll"):
    import _ctypes
    _ctypes.FreeLibrary(dll._handle)
_build.cleanup()
print("PASS" if not failed else f"{failed} FAILED");sys.exit(bool(failed))
