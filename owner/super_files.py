"""lists and extracts files from a system partition inside a raw super image (read only). Xiaomi's own system has erofs there, changed systems often ext4; both are read.
usage: super_files.py <super.img> <partition, for example vendor_a> <regular expression for the path> <out folder>
Android has two systems, a and b, and super.img a table for each of them. Only the table of the system in use is right: both share the same space, so after an update the other table
points to places that hold something else by now. Which one is in use is in the phone's partition table (gpt_sd?_first1M.img beside super.img). That system is tried first, then the other;
the first one that can be read without a single error is taken, whichever letter was asked for."""
import glob, hashlib, struct, sys, re, os
img, part, rx, out = sys.argv[1:5]; f = open(img, 'rb'); base, asked = part[:-2], part[-1]
f.seek(4096); g = f.read(64); MAX, SLOTS = struct.unpack_from('<II', g, 40) if g[:4] == b'gDla' else (65536, 1)
SIZE = f.seek(0, 2)


def table(slot):
    """the pieces of both forms of the partition in this table: {'a': [(place in the partition, length, place in super.img or None for zeros)], 'b': ...}"""
    good = None
    for copy in (slot, SLOTS + slot):      # every table is there twice
        f.seek(12288 + copy * MAX); h = f.read(256)
        if h[:4] != b'0PLA': continue
        hs, ts = struct.unpack_from('<I', h, 8)[0], struct.unpack_from('<I', h, 44)[0]; f.seek(12288 + copy * MAX + hs); T = f.read(ts); right = hashlib.sha256(T).digest() == h[48:80]
        if good is None or right: good = h, T
        if right: break
    if not good: return None
    h, T = good; want = struct.unpack_from('<Q', T, struct.unpack_from('<I', h, 116)[0] + 16)[0]      # the table also says how large the whole thing is
    if SIZE < want: sys.exit(f'super.img in the backup is cut off: it has only {SIZE / 2**30:.1f} of {want / 2**30:.1f} GB. The copying was broken off. Repairing with the installer fetches it from the phone again')
    P, E = [struct.unpack_from('<III', h, 80 + 12 * i) for i in range(2)]; r = {}
    for i in range(P[1]):
        o = P[0] + i * P[2]; n = T[o:o + 36].rstrip(b'\0').decode()
        if n not in (base + '_a', base + '_b'): continue
        fe, ne = struct.unpack_from('<II', T, o + 40); pos = 0; ext = []
        for j in range(fe, fe + ne): n_, t, d, s = struct.unpack_from('<QIQI', T, E[0] + j * E[2]); ext.append((pos, n_ * 512, None if t else d * 512)); pos += n_ * 512
        if ext: r[n[-1]] = ext
    return r


def in_use():      # the mark "active" of boot_a and boot_b in the phone's partition table
    r = []
    for q in glob.glob(os.path.join(glob.escape(os.path.dirname(os.path.abspath(img))), 'gpt_sd?_first1M.img')):
        b = open(q, 'rb').read(65536)
        for o in range(8192, len(b) - 127, 128):
            n = b[o + 56:o + 128].decode('utf-16le', 'ignore').split('\0')[0]
            if n in ('boot_a', 'boot_b') and struct.unpack_from('<Q', b, o + 48)[0] >> 50 & 1: r.append(n[-1])
    return r[0] if len(r) == 1 else asked


def reader(ext):
    def rd(o, n):
        r = b''
        for p, l, d in ext:
            if n and p <= o < p + l:
                k = min(n, p + l - o)
                if d is None: r += bytes(k)
                else: f.seek(d + o - p); r += f.read(k)
                o += k; n -= k
        return r
    return rd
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

def use_erofs(rd, bad, length):
    sb = rd(1024, 128); bb = sb[12]; B = 1 << bb; root = struct.unpack_from('<H', sb, 14)[0]; meta = struct.unpack_from('<I', sb, 40)[0]; inc = struct.unpack_from('<I', sb, 80)[0]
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
        try: d = data(nid)
        except Exception as x: bad.append(f'{path or "/"}: {x}'); return
        for q in range(0, len(d), B):
            b = d[q:q + B]; n = struct.unpack_from('<H', b, 8)[0] // 12; e = [struct.unpack_from('<QHB', b, i * 12) for i in range(n)]
            for i, (k, no, ty) in enumerate(e):
                nm = b[no:e[i + 1][1] if i + 1 < n else len(b)].rstrip(b'\0').decode()
                if nm in ('.', '..'): continue
                if ty == 2: yield from walk(k, path + '/' + nm)
                else: yield path + '/' + nm, k, ty
    return root, data, walk

def use_ext4(raw, bad, length):
    """gives (root, data, walk) for ext4. Holes and blocks that were only reserved read as zeros"""
    def rd(o, n):
        r = raw(o, n)
        if len(r) != n: raise Exception(f'it points to {o / 2**20:.0f} MB, the partition has {length / 2**20:.0f} MB')
        return r
    s = rd(1024, 1024); U = lambda b, o: struct.unpack_from('<I', b, o)[0]; H = lambda b, o: struct.unpack_from('<H', b, o)[0]
    B = 1024 << U(s, 24); ipg = U(s, 40); isz = H(s, 88) if U(s, 76) else 128; inc = U(s, 96); ds = H(s, 254) if inc & 0x80 else 32; gdt = (U(s, 20) + 1) * B
    if inc & 0x10: raise Exception('ext4 with meta_bg is not supported')
    size = (U(s, 4) | (U(s, 336) << 32 if inc & 0x80 else 0)) * B; tables = {}
    if size > length: bad.append(f'the file system has {size / 2**20:.0f} MB, the partition only {length / 2**20:.0f} MB')
    def inode(n):
        if not 0 < n <= U(s, 0): raise Exception(f'there is no entry {n}')
        g, i = divmod(n - 1, ipg)
        if g not in tables: d = rd(gdt + g * ds, ds); tables[g] = (U(d, 8) | (U(d, 40) << 32 if ds > 32 else 0)) * B
        return rd(tables[g] + i * isz, isz)
    def extents(b):
        if H(b, 0) != 0xF30A: raise Exception('damaged extent')
        for i in range(H(b, 2)):
            e = 12 + 12 * i
            if H(b, 6): yield from extents(rd((U(b, e + 4) | H(b, e + 8) << 32) * B, B))
            else:
                n = H(b, e + 4)
                if n <= 32768: yield U(b, e), n, U(b, e + 8) | H(b, e + 6) << 32      # a larger number: reserved, never written
    def inline(i):      # what is stored inside the entry itself: 60 bytes in front, more of it in the attribute "system.data"
        r = [i[40:100], b'']; o = 128 + H(i, 128) if isz > 128 else isz
        if o + 4 <= isz and U(i, o) == 0xEA020000:
            e = o = o + 4
            while e + 16 <= isz and U(i, e):
                if i[e] == 4 and i[e + 1] == 7 and i[e + 16:e + 20] == b'data': v = o + H(i, e + 2); r[1] = i[v:v + U(i, e + 8)]
                e += 16 + (i[e] + 3 & ~3)
        return r
    def old_map(b, blocks):      # the way of ext2 and ext3: 12 blocks, then lists of blocks, lists of lists ...
        def deep(q, lv):
            if not lv: yield q; return
            k = B // 4; c = struct.unpack(f'<{k}I', rd(q * B, B)) if q else (0,) * k
            for y in c: yield from deep(y, lv - 1)
        def every():
            for k in range(12): yield U(b, 4 * k)
            for lv in (1, 2, 3): yield from deep(U(b, 44 + 4 * lv), lv)
        for l, q in zip(range(blocks), every()):
            if q: yield l, 1, q
    def data(n):
        i = inode(n); size = U(i, 4) | U(i, 108) << 32; fl = U(i, 32); b = i[40:100]
        if fl & 0x10000000:
            d = b''.join(inline(i))
            if len(d) < size: raise Exception('the file is stored in a way that is not known here')
            return d[:size]
        if fl & 0x800: raise Exception('the file is encrypted')
        r = bytearray(size)
        for l, c, p in (() if not size else extents(b) if fl & 0x80000 else old_map(b, (size + B - 1) // B)):
            x = rd(p * B, min(c * B, max(0, size - l * B))); r[l * B:l * B + len(x)] = x
        return bytes(r)
    def entries(n):
        i = inode(n)
        if H(i, 0) >> 12 != 4: raise Exception('this is not a folder')
        if U(i, 32) & 0x10000000: q = inline(i); return [q[0][4:], q[1]]      # a small folder: first the number of the folder above, then the names
        d = data(n)
        if len(d) < 24 or struct.unpack_from('<IHBB', d)[0] != n or d[6] != 1 or d[8:9] != b'.': raise Exception('this is not a folder')      # every folder begins with itself
        return [d]
    def walk(n, path):
        try: parts = entries(n)
        except Exception as x: bad.append(f'{path or "/"}: {x}'); return
        for d in parts:
            p = 0
            while p + 8 <= len(d):
                i, l, k = struct.unpack_from('<IHB', d, p)
                if l < 8: break
                nm = d[p + 8:p + 8 + k].decode('utf-8', 'replace'); p += l
                if not i or nm in ('.', '..'): continue
                try:
                    ty = H(inode(i), 0) >> 12
                    if ty not in (1, 2, 4, 6, 8, 10, 12): raise Exception('this is not a file')
                    ty = {4: 2, 8: 1}.get(ty, 7)
                except Exception as x: bad.append(f'{path}/{nm}: {x}'); continue
                if ty == 2: yield from walk(i, path + '/' + nm)
                else: yield path + '/' + nm, i, ty
    return 2, data, walk

def look(ext):
    """opens the file system in these pieces, goes through all of it and reads the files that are wanted"""
    rd = reader(ext); bad = []; length = sum(l for _, l, _ in ext); kind = 'erofs' if rd(1024, 4) == b'\xe2\xe1\xf5\xe0' else 'ext4' if rd(1080, 2) == b'\x53\xef' else ''
    if not kind: return None, kind, [], [], ['a file system that is not known here. Only erofs and ext4 can be read']
    try: root, data, walk = (use_erofs if kind == 'erofs' else use_ext4)(rd, bad, length); files = list(walk(root, ''))
    except Exception as x: return None, kind, [], [], [f'{type(x).__name__}: {x}']
    if not files: return None, kind, [], [], bad or ['there are no files in it']
    got = []
    for p, k, ty in files:
        if ty == 1 and re.search(rx, p, re.I):
            try: got.append((p, data(k)))
            except Exception as x: bad.append(f'{p}: {x}')
    return (root, data, walk), kind, files, got, bad


first = in_use(); seen = []; tables = [table(s) for s in range(min(SLOTS, 2))]
if not any(t is not None for t in tables): sys.exit('super.img has no partition table of its own. Is it a raw copy of the whole partition?')
for s in dict.fromkeys((first, 'b' if first == 'a' else 'a')):
    own = 'ab'.index(s)
    for t in [own] + [k for k in range(len(tables)) if k != own]:      # the table of this system; the other one knows it only as it was before
        if t < len(tables) and tables[t] and s in tables[t] and all(tables[t][s] != q[1] for q in seen): seen.append((f'{base}_{s}', tables[t][s], look(tables[t][s])))
        if seen and seen[-1][2][0] and seen[-1][2][3] and not seen[-1][2][4]: break
    else: continue
    break
if not seen: sys.exit(f'{part} is not in super.img, or empty')
name, ext, (fs, kind, files, got, bad) = min(seen, key=lambda q: (not q[2][0], not q[2][3], len(q[2][4])))      # with the files and without errors first
facts = '; '.join(f'{n}: {k or "?"}, {sum(l for _, l, _ in e) / 2**20:.0f} MB, {len(fl)} files, {len(b)} errors' + (f', first {b[0]}' if b else '') for n, e, (_, k, fl, _, b) in seen)
if not fs: sys.exit(f'{part} cannot be read ({facts})')
root, data, walk = fs
if bad: print(f'NOTE: {name} is damaged in {len(bad)} places ({facts})')
if not got and bad: sys.exit(f'{rx} not found, and {part} is damaged ({facts})')
os.makedirs(out, exist_ok=True)
for p, d in got: open(os.path.join(out, os.path.basename(p)), 'wb').write(d); print('saved', p, len(d), d[:4])
print(len(files), 'files in', name)
