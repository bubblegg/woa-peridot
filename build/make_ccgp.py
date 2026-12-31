r"""CPU identity table (Resources\CCGP) for the PEP: \_SB.CPUn -> (group, core), as an AeoB package list.
usage: make_ccgp.py inf | cluster | check <F3 ccgp_8250.bin>     cluster: names for the firmware with the container, \_SB.SYSM.CPUn"""
import struct, sys


def arg(t, d): return struct.pack('<HH', t, len(d)) + d


def table(rows):
    b = b''.join(arg(3, arg(1, p.encode() + b'\0') + arg(0, struct.pack('<Q', g)) + arg(0, struct.pack('<Q', c))) for p, g, c in rows)
    return b'AeoB' + struct.pack('<II', 12 + len(b), len(rows)) + b


def decode(b):                                         # same rules as cpu_topology.c
    assert b[:4] == b'AeoB' and struct.unpack_from('<I', b, 4)[0] == len(b); p, out = 12, []
    nxt = lambda q: q + 4 + max(4, struct.unpack_from('<H', b, q + 2)[0])
    for _ in range(struct.unpack_from('<I', b, 8)[0]):
        t, n = struct.unpack_from('<HH', b, p); assert t == 3; e = p + 4 + n; a = p + 4
        t, n = struct.unpack_from('<HH', b, a); assert t == 1 and b[a + 3 + n] == 0; s = b[a + 4:a + 3 + n].decode()
        a = nxt(a); g = struct.unpack_from('<HHQ', b, a); a = nxt(a); c = struct.unpack_from('<HHQ', b, a); assert nxt(a) == e and g[:2] == c[:2] == (0, 8)
        out.append((s, g[2], c[2])); p = nxt(p)
    assert p == len(b); return out


f3 = [(f'\\_SB.SYSM.CLUS.CPU{i}', i // 4, i % 4) for i in range(8)]
f6 = [(f'\\_SB.CPU{i}', g, i - s) for g, (s, n) in enumerate(((0, 3), (3, 4), (7, 1))) for i in range(s, s + n)]
if sys.argv[1] == 'cluster': f6 = [(p.replace('_SB.', '_SB.SYSM.'), g, c) for p, g, c in f6]
if sys.argv[1] == 'check':
    r = open(sys.argv[2], 'rb').read(); print('F3 table made by this script equals the working one:', table(f3) == r); assert table(f3) == r
    print(decode(table(f6))); assert decode(table(f6)) == f6
else: print(', '.join('0x%02x' % x for x in table(f6)))