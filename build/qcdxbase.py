r"""Reads Qualcomm's graphics description files (qcdxkmbase*.bin / qcdxkmext*.bin): a header, a list of named parts, each part one AeoB table.
usage: python -I qcdxbase.py <file> list            names, places, sizes
       python -I qcdxbase.py <file> show <part>     one part as text
Also a module: load(path) -> (header fields, [(name, [values])]), save(...) writes the same form back."""
import struct, sys


def args(d):
    o = 0; r = []
    while o + 4 <= len(d):
        t, l = struct.unpack_from('<HH', d, o); v = d[o + 4:o + 4 + l]
        r.append(('n', int.from_bytes(v, 'little'), l) if t == 0 else ('s', v) if t == 1 else ('p', args(v)) if t == 3 else ('b', v, t))
        o += 4 + max(l, 4)
    return r


def pack(x):
    r = b''
    for e in x:
        if e[0] == 'n': t, v = 0, e[1].to_bytes(e[2], 'little')
        elif e[0] == 's': t, v = 1, e[1]
        elif e[0] == 'p': t, v = 3, pack(e[1])
        else: t, v = e[2], e[1]
        r += struct.pack('<HH', t, len(v)) + v.ljust(4, b'\0')
    return r


def load(path):
    b = open(path, 'rb').read(); h, magic, ver, cnt, esize = struct.unpack_from('<IIIII', b); name = b[20:h].split(b'\0')[0]
    parts = []; raw = []
    for k in range(cnt):
        n, off, size = struct.unpack_from('<4sII', b, h + esize * k); d = b[off:off + size]
        assert d[:4] == b'AeoB', (n, d[:8]); total, c = struct.unpack_from('<II', d, 4); parts.append((n.decode(), c, args(d[12:]))); raw.append((n.decode(), off, size, total))
    return dict(head=b[:h], size=len(b), raw=raw, bytes=b), parts


def save(head, parts):
    esize = struct.unpack_from('<I', head, 16)[0]; blobs = []
    for n, c, x in parts: p = pack(x); blobs.append(b'AeoB' + struct.pack('<II', 12 + len(p), c) + p)
    off = len(head) + esize * len(parts); t = b''
    for (n, _, _), d in zip(parts, blobs): t += struct.pack('<4sII', n.encode(), off, len(d)); off += len(d)
    head = bytearray(head); struct.pack_into('<I', head, 12, len(parts)); return bytes(head) + t + b''.join(blobs)


def text(x, n=0):
    f = lambda e: (hex(e[1]) if e[1] > 9 else str(e[1])) if e[0] == 'n' else e[1].split(b'\0')[0].decode('latin1') if e[0] == 's' else e[1].hex()
    flat = [f(e) for e in x if e[0] != 'p']; out = ['  ' * n + ', '.join(flat)] if flat else ['  ' * n + '-']
    for e in x:
        if e[0] == 'p': out += text(e[1], n + 1)
    return out


if __name__ == '__main__':
    h, parts = load(sys.argv[1])
    if sys.argv[2] == 'list':
        print('header', h['head'].hex(' ', 4), 'size', h['size']); [print(*r) for r in h['raw']]
        same = save(h['head'], parts); print('written back the same:', same == h['bytes'], len(same))
    else:
        for n, c, x in parts:
            if n.startswith(sys.argv[3]): print('part', n, 'entries', c); [print(l) for l in text(x)]
