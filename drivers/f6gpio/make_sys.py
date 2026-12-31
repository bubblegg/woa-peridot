"""Corrects Qualcomm's pin driver (qcgpio 1.0.4056.4400, made for the 7280) for this phone's chip.

The interrupt setting of a pin (offset 8) holds the receiver of the interrupt, 3 = main processor, 7 = nobody. The 7280 has it in bits 5-7. This chip
(SM8635, family SM8650) has it in bits 8-10; bit 6 = pin can wake through the power-down controller (PDC), bit 7 = forward it there (Linux:
pinctrl-sm8650.c, intr_target_bit 8, intr_wakeup_present_bit 6, intr_wakeup_enable_bit 7; the phone's pinctrl-cliffs.ko has the same values). With the
old place every pin interrupt goes to nobody, so the Bluetooth chip could not wake the phone. Here: write bit 7 = 0 (Windows does not use the PDC)
and bits 8-10 = 3, and test bits 8-10. The checksum is computed again and the old signature removed; the output must be signed.
usage: python -I make_sys.py <original qcgpio.sys> <output>"""
import hashlib, struct, sys

ORIGINAL = '7D0B8236AA45C4FE3DAC6298FFCFB443A7121993852330D1B85963EB36B3C795'
f = bytearray(open(sys.argv[1], 'rb').read())
if hashlib.sha256(f).hexdigest().upper() != ORIGINAL: sys.exit('not the known original')
pe = struct.unpack_from('<I', f, 0x3C)[0]; n, osz = struct.unpack_from('<H', f, pe + 6)[0], struct.unpack_from('<H', f, pe + 20)[0]; opt = pe + 24


def r2o(rva):
    for i in range(n):
        vs, va, rs, ro = struct.unpack_from('<4I', f, opt + osz + 40 * i + 8)
        if va <= rva < va + rs: return ro + rva - va
    sys.exit('address %x not in the file' % rva)


bits = lambda rd, rn, lsb, w: ((32 - lsb) % 32) << 16 | (w - 1) << 10 | rn << 5 | rd
AND = lambda *a: 0x12000000 | bits(*a)      # and wd, wn, #(w ones << lsb)
BFI = lambda *a: 0x33000000 | bits(*a)      # bfi wd, wn, #lsb, #w
CMP = lambda rn, imm: 0x7100001F | imm << 10 | rn << 5
MOV = lambda rd, imm: 0x52800000 | imm << 5 | rd
P = []
for a, rn in ((0x2340, 10), (0x30CC, 19), (0x3394, 13)): P += [(a, AND(8, rn, 5, 3), AND(8, rn, 8, 3)), (a + 4, CMP(8, 0x60), CMP(8, 0x300))]
for a in (0x2ADC, 0x310C): P += [(a, MOV(8, 3), MOV(8, 6)), (a + 4, BFI(10, 8, 5, 3), BFI(10, 8, 7, 4))]
for a, old, new in P:
    o = r2o(a)
    if struct.unpack_from('<I', f, o)[0] != old: sys.exit('unexpected code at %x: %08x, not %08x' % (a, struct.unpack_from('<I', f, o)[0], old))
    struct.pack_into('<I', f, o, new)
sec = opt + 112 + 8 * 4; so, sl = struct.unpack_from('<II', f, sec)
if so:
    if so + sl != len(f): sys.exit('signature is not at the end')
    del f[so:]; struct.pack_into('<II', f, sec, 0, 0)
ck = opt + 64; struct.pack_into('<I', f, ck, 0); s = 0
for (w,) in struct.iter_unpack('<H', bytes(f) + b'\0' * (len(f) & 1)): s += w; s = (s & 0xFFFF) + (s >> 16)
struct.pack_into('<I', f, ck, (s & 0xFFFF) + len(f))
open(sys.argv[2], 'wb').write(f)
print('%d instructions changed, size %d' % (len(P), len(f)))
