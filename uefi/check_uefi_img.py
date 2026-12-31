"""Checks a Mu-peridot.img before it goes near the phone. Reads files only.
usage: check_uefi_img.py <Mu-peridot.img> <stock boot_a.img> [<live.dtb>]"""
import struct, sys, zlib

FD_SIZE, FD_BASE = 0x300000, 0xA7100000
bad = []


def check(name, ok, info=''):
    print(('ok   ' if ok else 'BAD  ') + name, info)
    if not ok:
        bad.append(name)


def header(d):
    k, r, osv, hs = struct.unpack_from('<4I', d, 8)
    return dict(magic=d[:8], kernel=k, ramdisk=r, osv=osv, hsize=hs, ver=struct.unpack_from('<I', d, 40)[0])


def osver(v):
    return f'{v >> 25 & 127}.{v >> 18 & 127}.{v >> 11 & 127}', f'{2000 + (v >> 4 & 127)}-{v & 15:02}'


def fdt_props(d, want):
    """root-node properties of a flattened device tree"""
    if struct.unpack_from('>I', d)[0] != 0xD00DFEED:
        return None
    st, ss = struct.unpack_from('>II', d, 8)
    p, depth, out = st, 0, {}
    while True:
        t = struct.unpack_from('>I', d, p)[0]; p += 4
        if t == 1:
            depth += 1; e = d.index(b'\0', p); p = (e + 4) & ~3
        elif t == 2:
            depth -= 1
        elif t == 3:
            n, o = struct.unpack_from('>II', d, p); p += 8
            nm = d[ss + o:d.index(b'\0', ss + o)].decode()
            if depth == 1 and nm in want:
                out[nm] = d[p:p + n]
            p = (p + n + 3) & ~3
        elif t == 9:
            return out


img, stock = (open(p, 'rb').read() for p in sys.argv[1:3]); live = open(sys.argv[3], 'rb').read() if len(sys.argv) > 3 else None
h, s = header(img), header(stock)
v, pl = osver(h['osv'])
print(f'image {len(img)} bytes, kernel {h["kernel"]}, ramdisk {h["ramdisk"]}; stock header v{s["ver"]}, version field {osver(s["osv"])}')
check('boot image magic', h['magic'] == b'ANDROID!')
check('header version same as stock', h['ver'] == s['ver'], f'v{h["ver"]}')
check('os version and patch level present (softbrick fix, PR 2195)', v == '14.0.0' and pl == '2024-02', f'{v} / {pl}')
check('fits the boot partition', len(img) <= len(stock))

k = img[4096:4096 + h['kernel']]
z = zlib.decompressobj(31)
fd = z.decompress(k) + z.flush()
dtb = z.unused_data
shim = len(fd) - FD_SIZE
check('kernel = boot shim + UEFI volume', 0 < shim <= 0x1000, f'shim {shim} bytes')
check('arm64 kernel header in the shim', fd[56:60] == b'ARM\x64')
check('UEFI firmware volume signature', b'_FVH' in fd[shim:shim + 0x100])
check('volume base address in the shim', struct.pack('<Q', FD_BASE) in fd[:shim] or struct.pack('<I', FD_BASE) in fd[:shim], hex(FD_BASE))

want = ('model', 'compatible', 'qcom,msm-id', 'qcom,board-id')
a = fdt_props(dtb, want); b = fdt_props(live, want) if live else {'qcom,msm-id': struct.pack('>II', 614, 0x10000)}   # 614 = SM8635
check('device tree appended', a is not None)
for n in want:
    f = (lambda x: None if x is None else [hex(i) for i in struct.unpack(f'>{len(x) // 4}I', x)] if n.startswith('qcom') else x.replace(b'\0', b' ').decode())
    print(f'     {n}: image {f((a or {}).get(n))} | phone {f((b or {}).get(n))}')
ids = lambda x: {struct.unpack_from('>I', x, i)[0] & 0xFFFF for i in range(0, len(x), 8)} if x else set()
check('chip id fits the phone', bool(ids((a or {}).get('qcom,msm-id')) & ids((b or {}).get('qcom,msm-id'))))
print('RESULT:', 'all checks passed' if not bad else 'FAILED: ' + ', '.join(bad))
sys.exit(bool(bad))
