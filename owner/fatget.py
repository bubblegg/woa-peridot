r"""Copies files out of a FAT12/16/32 image (read only). usage: fatget.py <image> <regex on the path> <out dir>"""
import os, re, struct, sys
img, rx, out = sys.argv[1:4]; d = open(img, 'rb').read(); os.makedirs(out, exist_ok=True)
bps, spc, rsv, nf, nroot, ts16, _, spf16 = struct.unpack_from('<HBHBHHBH', d, 11); ts = ts16 or struct.unpack_from('<I', d, 32)[0]
spf = spf16 or struct.unpack_from('<I', d, 36)[0]; root = (rsv + nf * spf) * bps; data = root + (nroot * 32 + bps - 1) // bps * bps; cb = spc * bps
n = (ts * bps - data) // cb; kind = 12 if n < 4085 else 16 if n < 65525 else 32; F = rsv * bps
def nxt(c):
    if kind == 12: v = struct.unpack_from('<H', d, F + c * 3 // 2)[0]; v = v >> 4 if c & 1 else v & 0xFFF; return v if v < 0xFF8 else 0
    if kind == 16: v = struct.unpack_from('<H', d, F + 2 * c)[0]; return v if v < 0xFFF8 else 0
    v = struct.unpack_from('<I', d, F + 4 * c)[0] & 0xFFFFFFF; return v if v < 0xFFFFFF8 else 0
def chain(c):
    r = []
    while c >= 2: r.append(d[data + (c - 2) * cb:data + (c - 1) * cb]); c = nxt(c)
    return b''.join(r)
def walk(b, path):
    lfn = ''
    for o in range(0, len(b), 32):
        e = b[o:o + 32]
        if not e or e[0] == 0: break
        if e[0] == 0xE5: lfn = ''; continue
        if e[11] == 15: lfn = (e[1:11] + e[14:26] + e[28:32]).decode('utf-16le', 'ignore').split('\0')[0].rstrip('\uffff') + lfn; continue
        name = lfn or (e[:8].decode('latin1').rstrip() + ('.' + e[8:11].decode('latin1').rstrip() if e[8:11].strip() else '')); lfn = ''
        if e[11] & 8 or name in ('.', '..'): continue
        c = struct.unpack_from('<H', e, 26)[0] | (struct.unpack_from('<H', e, 20)[0] << 16 if kind == 32 else 0); s = struct.unpack_from('<I', e, 28)[0]; p = path + '/' + name
        if e[11] & 16: walk(chain(c), p)
        elif re.search(rx, p): open(os.path.join(out, name.lower()), 'wb').write(chain(c)[:s]); print(p, s)
walk(chain(struct.unpack_from('<I', d, 44)[0]) if kind == 32 else d[root:data], '')
