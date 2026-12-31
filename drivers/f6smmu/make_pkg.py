"""Settings and power table for Qualcomm's memory unit driver (qcsmmu8380.sys, one instruction changed), for the graphics chip's unit \\_SB.MMU1 (0x3DA0000) and the screen's stream on unit 0 (\\_SB.MMU0).

f6smmu.inf  Qualcomm's qcsmmu8380.inf. Unit 0 (0x15000000) is the one of all devices (storage, USB, Wi-Fi, screen) and shared with the boot firmware: of its
            56 streams ONLY the screen's and the video unit's stay: 1C00 mask 2 (mdss_mdp in the device tree, qcom,handoff-smrs) and the five of qcom,vidc (1940, 1947, 1941 mask 4,
            1943, 1944; the same numbers as the laptop's; banks 0A-0E as Qualcomm has them, free here: the firmware uses entries and banks 0-9, read on the phone 2026-12-26). The full list must never come here, it would take
            the memory away from storage and USB. The driver writes only banks and streams in its lists (rvas 29070, 293a0) and takes over an entry the
            firmware made (272f8, 27728); ours is entry 2 with bank 2, so the bank is 2 here and not the laptop's 8. Translation of a bank stays as it is until a
            driver attaches to it (14438). Prefetch for the screen is off as in the device tree (qcom,actlr 1c00 = 1), the laptop has it on.
            The protected stream 1C01 is not there yet. Of unit 1 the register layout fits (contexts from page 0x20 on, ID1 =
            40000016, read on the phone), the laptop's six streams do not: this chip has 0 (graphics), 5 (GMU) and 2 (protected), see gfx3d_user, qcom,gmu
            and gfx3d_secure in the device tree. 1 is LPAC, a second compute part the Adreno 735 does not have: writing it into the stream table (0x3DA0804 =
            80000001) is refused and stops Windows with 0x124 (2026-12-25). 4 and 7 (test streams) are left out too. Context numbers stay Qualcomm's.
SMMC.bin    power table. Qualcomm's names two votes this chip does not have; Android's node kgsl-smmu@3da0000 has: vdd = CX switch, clocks
            gpu_cc_hlos1_vote_gpu_smmu, gcc_gpu_memnoc_gfx, gcc_gpu_snoc_dvm_gfx and gpu_cc_ahb. The last one is left out: it ignores being
            switched (reads 0 before and after, the unit answers all the same; measured 2026-12-25), so a vote could never be verified.
            Unit 0 has its two states without any action: Qualcomm's vote gcc_hlos1_vote_mmu_tcu does not exist here and Android's node has no clock at all.
f6smmu.sys  Qualcomm's driver with one changed instruction. At the start it looks up the chip family (chip data block, DSDT name SOSI) in a fixed list of
            its own chips and refuses all others with E0460200. The number found is then only an index into addresses used when MMUV Type is not 0;
            ours is 0, as in Qualcomm's own settings for unit 1. So the jump to the refusal (0x27f80, taken for an unknown family) becomes a no-op
            and Windows keeps the true number of the chip (0x94). Qualcomm's signature no longer fits and is cut off; build/kit.py signs the file.
usage: python -I make_pkg.py <folder of the official qcsmmu8380> <out dir>"""
import re, struct, sys

CLOCKS = ['gpu_cc_hlos1_vote_gpu_smmu_clk', 'gcc_gpu_memnoc_gfx_clk', 'gcc_gpu_snoc_dvm_gfx_clk']
SWITCH = 'gpu_cc_cx_gdsc'


def aeob(x):
    if isinstance(x, list): t, d = 3, b''.join(map(aeob, x))
    elif isinstance(x, str): t, d = 1, x.encode() + b'\0'
    else: t, d = 0, struct.pack('<Q', x)
    return struct.pack('<HH', t, len(d)) + d.ljust(4, b'\0')


on = [['FOOTSWITCH', [SWITCH, 1]]] + [['CLOCK', [c, 1]] for c in CLOCKS]
off = [['CLOCK', [c, 2]] for c in CLOCKS[::-1]] + [['FOOTSWITCH', [SWITCH, 2]]]
t = aeob(['DEVICE', '\\_SB.MMU0', ['COMPONENT', 0, ['FSTATE', 0], ['FSTATE', 1]]]) + aeob(['DEVICE', '\\_SB.MMU1', ['COMPONENT', 0, ['FSTATE', 0] + on, ['FSTATE', 1] + off]])
open(sys.argv[2] + '/SMMC.bin', 'wb').write(b'AeoB' + struct.pack('<II', 12 + len(t), 2) + t)   # 2 = devices

d = bytearray(open(sys.argv[1] + '/qcsmmu8380.sys', 'rb').read()); pe, = struct.unpack_from('<I', d, 0x3c); opt = pe + 24
sect = [struct.unpack_from('<8s4I', d, opt + struct.unpack_from('<H', d, pe + 20)[0] + 40 * k) for k in range(struct.unpack_from('<H', d, pe + 6)[0])]
at = next(0x27f80 - va + raw_at for _, _, va, n, raw_at in sect if va <= 0x27f80 < va + n)
want = bytes.fromhex('1f010071 80000054 e82740b9 1f290071')   # cmp w8, #0 / b.eq refuse / ldr w8, [sp, #0x24] / cmp w8, #10
assert d.count(want) == 1 and d[at - 4:at + 12] == want, 'the place in the driver is not the known one'
d[at:at + 4] = bytes.fromhex('1f2003d5')                      # nop
cert, size = struct.unpack_from('<II', d, opt + 144); assert cert and cert + size == len(d); del d[cert:]; struct.pack_into('<II', d, opt + 144, 0, 0)
struct.pack_into('<I', d, opt + 64, 0); c = 0
for v in struct.unpack(f'<{len(d) // 2}H', d): c += v; c = (c & 0xffff) + (c >> 16)
struct.pack_into('<I', d, opt + 64, c + len(d)); open(sys.argv[2] + '/f6smmu.sys', 'wb').write(d); print(f'driver: 4 bytes changed at file offset {at:x}')

raw = open(sys.argv[1] + '/qcsmmu8380.inf', 'rb').read()
s = raw.decode('utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'latin1').replace('\r\n', '\n')
def sub(a, b):
    global s
    n = len(re.findall(a, s, re.M)); assert n == 1, (a, n); s = re.sub(a, lambda m: b, s, flags=re.M)
sub(r'^CatalogFile\s*=.*$', 'CatalogFile=f6smmu.cat'); sub(r'^DriverVer\s*=.*$', 'DriverVer = 12/26/2026,1.0.4458.2605')
assert s.count('qcsmmu8380.sys') >= 3; s = s.replace('qcsmmu8380.sys', 'f6smmu.sys')
sub(r'^QC\s*=\s*"Qualcomm Inc\."\s*$', 'QC="F6 WoA (driver by Qualcomm)"')
SCREEN = {r'HKR,0\PREFETCHDETAILS,"MAP",%REG_BINARY%, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x04, 0x00, 0x01': r'HKR,0\PREFETCHDETAILS,"MAP",%REG_BINARY%, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01',
          r'HKR,0\S2CB\0x00\0x04\0x08,"MAP",%REG_BINARY%, 0xFF, 0x1C, 0x00, 0x00, 0x02': r'HKR,0\S2CB\0x00\0x04\0x02,"MAP",%REG_BINARY%, 0xFF, 0x1C, 0x00, 0x00, 0x02'}
VIDEO = [(0x04, 0x0A, 0x1940, 0), (0x04, 0x0B, 0x1947, 0), (0x08, 0x0C, 0x1941, 4), (0x10, 0x0D, 0x1943, 0), (0x40, 0x0E, 0x1944, 0)]   # kind, bank, stream, mask
VLINES = {rf'HKR,0\S2CB\0x04\0x{k:02X}\0x{b:02X},"MAP",%REG_BINARY%, 0xFF, 0x{s >> 8:02X}, 0x{s & 255:02X}, 0x00, 0x{m:02X}' for k, b, s, m in VIDEO}
keep, gone, basic, video = [], 0, 0, 0
for l in s.split('\n'):
    if re.match(r'\s*HKR\s*,\s*0\\', l):
        k = l.strip()
        if k in SCREEN: l = SCREEN.pop(k)
        elif k.startswith(r'HKR,0\CTXI,"MAP",%REG_BINARY%, 0x00, 0x08, 0x04,'): l = r'HKR,0\CTXI,"MAP",%REG_BINARY%, 0x00, 0x02, 0x04' + ''.join(f', 0x04, 0x{b:02X}, 0x{t:02X}' for t, b, _, _ in VIDEO)
        elif k.startswith(r'HKR,0\MMU_ERRATA,'): pass
        elif k in VLINES: video += 1
        else: gone += 1; continue
    elif re.match(r'\s*HKR\s*,\s*Parameters\\0\s*[\\,]', l): basic += 1
    keep.append(l)
assert not SCREEN and len([l for l in keep if re.match(r'\s*HKR\s*,\s*0\\', l)]) == 9 and basic == 8 and video == 5, (SCREEN, basic, video)
s = '\n'.join(keep); one = len(re.findall(r'^\s*HKR\s*,\s*(?:Parameters\\)?1[\\,]', s, re.M))
assert gone == 43 and one == 17, (gone, one)   # unit 1: 8 values in Parameters, 2 in the static part, 1 list + 6 streams
s = '\n'.join(keep)
sub(r'^HKR,1\\CTXI,"MAP",%REG_BINARY%, 0x03, 0x00, 0x04, 0x03, 0x01, 0x04, 0x03, 0x02, 0x04, 0x03, 0x03, 0x04, 0x03, 0x04, 0x04, 0x03, 0x05, 0x10\s*$',
    'HKR,1\\CTXI,"MAP",%REG_BINARY%, 0x03, 0x00, 0x04, 0x03, 0x03, 0x04, 0x03, 0x05, 0x10')
for cb, sid in ((1, 1), (2, 4), (4, 7)): sub(rf'^HKR,1\\S2CB\\0x03\\0x04\\0x0{cb},"MAP",%REG_BINARY%, 0xFF, 0x00, 0x0{sid}, 0x00, 0x00\s*$', '; not on this chip')
keep = s.split('\n')
open(sys.argv[2] + '/f6smmu.inf', 'w', encoding='latin1', newline='\r\n').write('; Poco F6: made by drivers\\f6smmu\\make_pkg.py from qcsmmu8380.inf, unit 1 (graphics) and of unit 0 only the screen and the video unit\n' + s)
print(f'unit 0: {gone} streams removed, only the screen and the video unit left, unit 1: {one} kept, power table {12 + len(t)} bytes')
