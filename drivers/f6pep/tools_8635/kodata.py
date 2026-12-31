r"""Data symbols of a kernel module with their relocations (data only, nothing is run)."""
import struct


class Ko:
    def __init__(s, path):
        b = s.b = open(path, 'rb').read(); sho = struct.unpack_from('<Q', b, 0x28)[0]; n, x = struct.unpack_from('<HH', b, 0x3C)
        s.sh = [struct.unpack_from('<IIQQQQIIQQ', b, sho + 64 * i) for i in range(n)]; st = s.sh[x][4]
        nm = lambda base, o: b[base + o:b.index(b'\0', base + o)].decode('latin1')
        s.names = [nm(st, h[0]) for h in s.sh]; sy = next(h for h in s.sh if h[1] == 2); ss = s.sh[sy[6]][4]; s.syms = []
        for i in range(sy[5] // 24):
            o, inf, oth, sec, val, sz = struct.unpack_from('<IBBHQQ', b, sy[4] + 24 * i); s.syms.append((nm(ss, o), inf & 15, sec, val, sz))
        s.rel = {}
        for h in s.sh:
            if h[1] == 4:
                r = s.rel.setdefault(h[7], {})
                for i in range(h[5] // 24):
                    o, inf, add = struct.unpack_from('<QQq', b, h[4] + 24 * i); r[o] = (inf >> 32, inf & 0xffffffff, add)
        s.obj = {}
        for i, (n_, t, sec, val, sz) in enumerate(s.syms):
            if t == 1 and 0 < sec < len(s.sh): s.obj[n_] = (sec, val, sz)
        s.at = {(sec, val): n_ for n_, (sec, val, sz) in s.obj.items()}

    def data(s, name):
        sec, val, sz = s.obj[name]; h = s.sh[sec]; return bytes(sz) if h[1] == 8 else s.b[h[4] + val:h[4] + val + sz]

    def ptrs(s, name):
        """offset in object -> symbol name or string it points to"""
        sec, val, sz = s.obj[name]; out = {}
        for o, (sy, ty, add) in s.rel.get(sec, {}).items():
            if val <= o < val + sz:
                n_, t, sec2, v2, _ = s.syms[sy]
                if t == 3 or not n_:
                    k = (sec2, v2 + add)
                    if k in s.at: out[o - val] = s.at[k]
                    else: h = s.sh[sec2]; p = h[4] + v2 + add; out[o - val] = '"' + s.b[p:s.b.index(b'\0', p)].decode('latin1') + '"' if h[1] != 8 else f'bss+{v2+add:#x}'
                else: out[o - val] = n_ + (f'+{add:#x}' if add else '')
        return out