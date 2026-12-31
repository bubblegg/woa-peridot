r"""Decodes the F6's command DB dump (device_info\cmddb.bin). usage: cmddb.py <cmddb.bin> [regex]
aux of a bus entry (BCM) = unit u32, width u16, vcd u8, reserved u8; aux of a power level entry (ARC) = u16 levels."""
import re, struct, sys


def read(path):
    b = open(path, 'rb').read(); assert struct.unpack_from('<I', b, 4)[0] == 0x0C0330DB; base = 8 + 8 * 16 + 8; out = []
    for s in range(8):
        slv, ho, do, cnt, ver = struct.unpack_from('<5H', b, 8 + 16 * s)
        if slv in (0, 0xffff): continue
        for i in range(cnt):
            e = base + ho + 24 * i; n = b[e:e + 8].rstrip(b'\0').decode('ascii'); p0, p1, adr, ln, o = struct.unpack_from('<IIIHH', b, e + 8)
            out.append((slv, n, adr, b[base + do + o:base + do + o + ln] if ln else b''))
    return out


if __name__ == '__main__':
    r = read(sys.argv[1]); rx = re.compile(sys.argv[2] if len(sys.argv) > 2 else '.')
    names = {3: 'ARC', 4: 'VRM', 5: 'BCM'}; print(len(r), 'entries')
    for slv, n, a, x in r:
        if not rx.search(n): continue
        if slv == 5 and len(x) >= 8: u, w, v, _ = struct.unpack_from('<IHBB', x); t = f'unit {u} width {w} vcd {v}'
        elif slv == 3: t = 'levels ' + ' '.join(str(y) for y in struct.unpack(f'<{len(x)//2}H', x[:len(x)//2*2]))
        else: t = x.hex()
        print(f'{names.get(slv, slv)} {n:8} {a:#07x} {t}')