#!/usr/bin/env python3
"""Writes an app image at 0x10000 of an ESP32-S3 through webflash's raw bridge, with the chip's own bootloader.

    webflash loader && romflash.py IMAGE.bin [MAC]

For when the page's own flashing fails: it waits up to 20 s for each answer, compares every 64 KB with the chip's MD5,
skips what is there already (so it resumes), and writes the first piece, which makes the image bootable, last.
Then: webflash reset.
"""
import socket,struct,time,sys,hashlib
class Rom:
    def __init__(s,port=4404):
        s.k=socket.create_connection(('127.0.0.1',port)); s.k.setsockopt(socket.IPPROTO_TCP,socket.TCP_NODELAY,1); s.buf=b''; s.lost=0; s.sent=0
    def drain(s,t=0.05):
        s.k.settimeout(t); s.buf=b''
        try:
            while s.k.recv(65536): pass
        except socket.timeout: pass
    def frames(s,until):
        while time.time()<until:
            while True:
                i=s.buf.find(b'\xc0')
                if i<0: s.buf=b''; break
                j=s.buf.find(b'\xc0',i+1)
                if j<0: s.buf=s.buf[i:]; break
                if j==i+1: s.buf=s.buf[j:]; continue
                f=s.buf[i+1:j]; s.buf=s.buf[j+1:]
                yield f.replace(b'\xdb\xdc',b'\xc0').replace(b'\xdb\xdd',b'\xdb')
            s.k.settimeout(max(0.001,until-time.time()))
            try: d=s.k.recv(65536)
            except socket.timeout: return
            s.buf+=d
    def once(s,op,data=b'',chk=0,t=0.5):
        s.sent+=1
        p=struct.pack('<BBHI',0,op,len(data),chk)+data
        s.k.sendall(b'\xc0'+p.replace(b'\xdb',b'\xdb\xdd').replace(b'\xc0',b'\xdb\xdc')+b'\xc0')
        for f in s.frames(time.time()+t):
            if len(f)>=8 and f[0]==1 and f[1]==op:
                n,v=struct.unpack('<HI',f[2:8]); body=f[8:8+n]
                return v,body
        s.lost+=1
        return None
    def sync(s,n=40):
        for _ in range(n):
            if s.once(8,b'\x07\x07\x12\x20'+b'\x55'*32,t=0.3): 
                time.sleep(0.3); s.drain(0.2); return True
        return False
PRE=b'\xc0'*32; BASE=0x10000; SEG=0x10000; BLK=0x400
img=open(sys.argv[1],'rb').read(); assert img[0]==0xe9
img+=b'\xff'*(-len(img)%0x1000)
r=Rom(); r.drain(); resend=0
def one(op,data=b'',chk=0,t=1):
    """one try: (value, body) or None"""
    p=struct.pack('<BBHI',0,op,len(data),chk)+data
    r.k.sendall(PRE+b'\xc0'+p.replace(b'\xdb',b'\xdb\xdd').replace(b'\xc0',b'\xdb\xdc')+b'\xc0')
    for f in r.frames(time.time()+t):
        if len(f)>=12 and f[0]==1 and f[1]==op:
            n,v=struct.unpack('<HI',f[2:8]); b=f[8:8+n]
            return (v,b[:-4]) if b[-4]==0 else None
    return None
def ask(op,data=b'',chk=0,t=20,tries=4):
    global resend,late
    k=0
    while k<tries:
        a=time.time(); v=one(op,data,chk,t); w=time.time()-a
        if w>0.5: late+=1
        if v: return v
        k+=1; resend+=1
        settle()
    raise RuntimeError(f'op {op:#x}: no good answer')
late=0
def settle():
    # until nothing more comes: late answers are not taken for the next ones
    while True:
        r.k.settimeout(4)
        try:
            if not r.k.recv(65536): break
        except OSError: break
    r.buf=b''
def chk(d):
    c=0xef
    for b in d: c^=b
    return c
ok=False
for _ in range(20):
    if r.once(8,b'\x07\x07\x12\x20'+b'\x55'*32,t=6): ok=True; break
assert ok,'no sync'
settle()
a,_=ask(0x0a,struct.pack('<I',0x60007044)); b,_=ask(0x0a,struct.pack('<I',0x60007048))
mac=(struct.pack('>H',b&0xffff)+struct.pack('>I',a)).hex(); print('MAC',mac,flush=True); assert len(sys.argv)<3 or mac==sys.argv[2].replace(':','').lower(),'another device'
ask(0x0d,b'\0'*8); ask(0x0b,struct.pack('<IIIIII',0,0x1000000,0x10000,0x1000,0x100,0xffff))
def md5(off,n):
    _,h=ask(0x13,struct.pack('<IIII',off,n,0,0)); return h[:32].decode() if len(h)>=32 else h.hex()
segs=list(range(0,len(img),SEG)); segs=segs[1:]+segs[:1]   # the piece that makes it bootable comes last
t0=time.time()
for i,s in enumerate(segs):
    d=img[s:s+SEG]; want=hashlib.md5(d).hexdigest()
    for n in range(10):
        if md5(BASE+s,len(d))==want: break
        try:
            ask(0x02,struct.pack('<IIIII',len(d),len(d)//BLK,BLK,BASE+s,0))
            for q in range(len(d)//BLK):
                c=d[q*BLK:(q+1)*BLK]; ask(0x03,struct.pack('<IIII',BLK,q,0,0)+c,chk(c),tries=1)
        except RuntimeError as e: print('piece',hex(s),e,flush=True); settle()
    else: sys.exit(f'piece {s:#x} failed')
    if i%4==0 or i+1==len(segs): print(f'{(i+1)*100//len(segs)}% {time.time()-t0:.0f}s late {late} resent {resend}',flush=True)
print('whole',md5(BASE,len(img))==hashlib.md5(img).hexdigest(),flush=True)
