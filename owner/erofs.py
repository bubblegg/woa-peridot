"""lists and extracts files from an erofs partition inside a raw super image (read only)"""
import struct, sys, re, os
img, part, rx, out = sys.argv[1:5]; f = open(img, 'rb')
f.seek(12288); h = f.read(256); hs, ts = struct.unpack_from('<I', h, 8)[0], struct.unpack_from('<I', h, 44)[0]; f.seek(12288 + hs); T = f.read(ts)
P, E = [struct.unpack_from('<III', h, 80 + 12 * i) for i in range(2)]; ext = []
for i in range(P[1]):
    o = P[0] + i * P[2]
    if T[o:o + 36].rstrip(b'\0').decode() == part:
        fe, ne = struct.unpack_from('<II', T, o + 40); pos = 0
        for j in range(fe, fe + ne):
            n, t, d, s = struct.unpack_from('<QIQI', T, E[0] + j * E[2]); ext.append((pos, n * 512, d * 512)); pos += n * 512
def rd(o, n):
    r = b''
    for p, l, d in ext:
        if n and p <= o < p + l: k = min(n, p + l - o); f.seek(d + o - p); r += f.read(k); o += k; n -= k
    return r
def lz4_block(s):
    o = bytearray(); i = 0; n = len(s)
    while i < n:
        t = s[i]; i += 1; l = t >> 4
        if l == 15:
            while True:
                c = s[i]; i += 1; l += c
                if c != 255: break
        o += s[i:i + l]; i += l
        if i >= n: break
        d = s[i] | s[i + 1] << 8; i += 2; m = (t & 15)
        if m == 15:
            while True:
                c = s[i]; i += 1; m += c
                if c != 255: break
        m += 4; p = len(o) - d
        if d >= m: o += o[p:p + m]
        else:
            q = bytes(o[p:]); o += (q * (m // d + 1))[:m]
    return bytes(o)

sb = rd(1024, 128); assert sb[:4] == b'\xe2\xe1\xf5\xe0'; bb = sb[12]; B = 1 << bb; root = struct.unpack_from('<H', sb, 14)[0]; meta = struct.unpack_from('<I', sb, 40)[0]; inc = struct.unpack_from('<I', sb, 80)[0]
def inode(nid):
    o = meta * B + nid * 32; b = rd(o, 64); fmt, xc, mode = struct.unpack_from('<HHH', b)
    if fmt & 1: size, u, e = struct.unpack_from('<Q', b, 8)[0], struct.unpack_from('<I', b, 16)[0], 64
    else: size, u, e = struct.unpack_from('<I', b, 8)[0], struct.unpack_from('<I', b, 16)[0], 32
    return (fmt >> 1) & 7, mode, size, u, o + e + (12 + 4 * (xc - 1) if xc else 0)
def data(nid):
    lay, mode, size, u, end = inode(nid)
    if lay == 0: return rd(u * B, size)
    if lay == 2: k = size // B * B; return (rd(u * B, k) if k else b'') + rd(end, size - k)
    if lay not in (1, 3): raise Exception(f'layout {lay}')
    hd = (end + 7) & ~7; m = rd(hd, 8); adv, alg, cb = struct.unpack_from('<HBB', m, 4)
    if adv & 0x18 or cb & 0x80 or alg & 15: raise Exception(f'unsupported map advise {adv:#x} alg {alg} cb {cb:#x}')
    lb = bb + (cb & 7); tot = (size + B - 1) >> bb; idx = []; big = adv & 2
    if lay == 1:
        t = rd(hd + 16, tot * 8)
        for i in range(tot):
            a, c, bl = struct.unpack_from('<HHI', t, i * 8); y = a & 3; idx.append((y, c, bl if y != 2 else (bl & 0xffff)))
    else:
        eb = hd + 8; i4 = (32 - eb % 32) // 4; i4 = 0 if i4 == 8 else i4; n2 = (tot - i4) // 16 * 16 if adv & 1 and i4 < tot else 0; lo = max(lb, 12)
        def pack(o, vc, sh):
            sz = vc << sh; d = rd(o, sz); bits = (sz - 4) * 8 // vc; v = int.from_bytes(d, 'little'); base = struct.unpack_from('<I', d, sz - 4)[0]
            en = [((v >> (bits * i)) & ((1 << lo) - 1), (v >> (bits * i + lo)) & 3) for i in range(vc)]; r = []
            for i in range(vc):
                x, y = en[i]
                if y == 2: r.append((2, 0, x)); continue
                k = i; nb = 0 if big else 1
                while k > 0:
                    k -= 1; q, z = en[k]
                    if not big:
                        if z == 2: k -= q
                        if k >= 0: nb += 1
                    elif z == 2:
                        if q & 0x800: k -= 1; nb += q & 0x7ff
                        else: k -= q - 2
                    else: nb += 1
                r.append((y, x, base + nb))
            return r
        o = eb
        while len(idx) < i4: idx += pack(o, 2, 2); o += 8
        idx = idx[:i4]; o = eb + i4 * 4; k = i4 + n2
        while len(idx) < k: idx += pack(o, 16, 1); o += 32
        while len(idx) < tot: idx += pack(o, 2, 2); o += 8
        idx = idx[:tot]
    heads = [(i << lb | c, y, bl, idx[i + 1][2] & 0x7ff if big and i + 1 < tot and idx[i + 1][0] == 2 and idx[i + 1][2] & 0x800 else 1) for i, (y, c, bl) in enumerate(idx) if y != 2]
    r = bytearray()
    for j, (st, y, bl, nb) in enumerate(heads):
        en = heads[j + 1][0] if j + 1 < len(heads) else size; c = rd(bl * B, nb * B)
        x = c if y == 0 else lz4_block(c.lstrip(b'\0') if inc & 1 else c)
        if len(x) < en - st: raise Exception(f'short block {len(x)} of {en - st}')
        r += x[:en - st]
    return bytes(r[:size])
def walk(nid, path):
    d = data(nid)
    for q in range(0, len(d), B):
        b = d[q:q + B]; n = struct.unpack_from('<H', b, 8)[0] // 12; e = [struct.unpack_from('<QHB', b, i * 12) for i in range(n)]
        for i, (k, no, ty) in enumerate(e):
            nm = b[no:e[i + 1][1] if i + 1 < n else len(b)].rstrip(b'\0').decode()
            if nm in ('.', '..'): continue
            if ty == 2: yield from walk(k, path + '/' + nm)
            else: yield path + '/' + nm, k, ty
os.makedirs(out, exist_ok=True); cnt = 0
for p, k, ty in walk(root, ''):
    cnt += 1
    if re.search(rx, p, re.I) and ty == 1:
        try: d = data(k); open(os.path.join(out, os.path.basename(p)), 'wb').write(d); print('saved', p, len(d), d[:4])
        except Exception as x: print('FAILED', p, x)
print(cnt, 'files in', part)