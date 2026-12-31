import struct,sys,os
# small ext4 reader: ext4_look.py image            lists files;  ext4_look.py image out prefix   copies files below prefix
b=open(sys.argv[1],'rb').read(); U=lambda o:struct.unpack_from('<I',b,o)[0]; H=lambda o:struct.unpack_from('<H',b,o)[0]
S=1024; bs=1024<<U(S+24); ipg=U(S+40); isz=H(S+88); inc=U(S+96); ds=H(S+254) if inc&0x80 else 32
def inode(n):
    g,i=divmod(n-1,ipg); d=(bs if bs>1024 else 2048)+g*ds; t=U(d+8)|((U(d+40)<<32) if ds>32 else 0); return t*bs+i*isz
def ext(o):
    n,dep=H(o+2),H(o+6)
    for i in range(n):
        e=o+12+12*i
        if dep: yield from ext(((U(e+4))|(H(e+8)<<32))*bs)
        else: yield U(e),H(e+4)&0x7fff,(U(e+8)|(H(e+6)<<32))
def data(n):
    o=inode(n); size=U(o+4)
    if U(o+32)&0x10000000: return b[o+40:o+40+size]
    r=bytearray(size)
    if U(o+32)&0x80000:
        for l,c,p in ext(o+40):
            x=b[p*bs:(p+c)*bs]; r[l*bs:l*bs+len(x)]=x
    return bytes(r[:size])
def walk(n,path):
    d=data(n); p=0
    while p+8<=len(d):
        i,rl,nl,ty=struct.unpack_from('<IHBB',d,p)
        if rl<8: break
        nm=d[p+8:p+8+nl].decode('utf-8','replace')
        if i and nm not in('.','..'):
            q=path+'/'+nm
            if H(inode(i))&0xf000==0x4000: yield q,None,i; yield from walk(i,q)
            else: yield q,U(inode(i)+4),i
        p+=rl
for q,s,i in walk(2,''):
    if len(sys.argv)<3: print('dir' if s is None else s,q)
    elif q.startswith(sys.argv[3]) and s is not None and H(inode(i))&0xf000==0x8000:
        f=os.path.join(sys.argv[2],*[x.replace(':','_') for x in q.strip('/').split('/')]); os.makedirs(os.path.dirname(f),exist_ok=True); open(f,'wb').write(data(i))
