r"""Makes the driver package f6gfx (graphics, Adreno 735) out of Qualcomm's X1-45 package (qcdx8380 31.0.148.0). Downloaded files stay untouched.
usage: python -I make_pkg.py <qcdx8380 dir> <qcdxext dir> <firmware dir> <out dir>
Writes f6gfx.sys (patched copy, unsigned), f6gfx_base.bin + f6gfx_ext.bin (hardware description), f6gfx_gmu.bin, f6gfx_sqe.fw (this phone's own firmware, unchanged), f6gfx.inf.

First stage: 3D core only. The screen stays with BasicDisplay (own ACPI device), so the driver runs with 0 screens. Numbers from the phone's device tree
(live.dts: qcom,kgsl-3d0@3d00000, qcom,gmu@3d69000, kgsl-smmu@3da0000), nothing taken over from the laptop without a match there."""
import os, re, shutil, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path[:0] = [os.path.join(os.path.dirname(os.path.dirname(HERE)), 'build'), HERE]
import qcdxbase as q
Q, EXT, FW, OUT = sys.argv[1:5]
SCREEN = 'screen' in sys.argv[5:]   # the driver takes over the screen (screen_desc.py); without it BasicDisplay keeps it
VIDEO = SCREEN and 'novideo' not in sys.argv[5:]   # hardware video decoding and encoding (Iris 3, 2 pipes); needs a firmware from video1 on, f6smmu 2605, f6iommu 2603, PEP 43, f6load 1.0.4.0
STEPS = next((int(a[6:]) for a in sys.argv if a.startswith('steps=')), 11)   # how many of Android's power steps, from the lowest up: 1 = only 255 MHz, 11 = all, up to 1100 MHz

# ---------------------------------------------------------------- hardware description
N = lambda v, l=4: ('n', v, l)
def S(t): return ('s', t.encode() + b'\0')
def first(x): return next((e[1].split(b'\0')[0].decode('latin1') for e in x if e[0] == 's'), None) if x and x[0][0] == 's' else None
def kids(x, name): return [e[1] for e in x if e[0] == 'p' and first(e[1]) == name]
def one(x, name): k = kids(x, name); assert len(k) == 1, (name, len(k)); return k[0]
def put(x, i, v): x[i] = ('n', v, x[i][2]) if x[i][0] == 'n' else None; assert x[i]
def root(parts, n): return next(x for m, c, x in parts if m == n)
def named(x, i): return x[i][1].split(b'\0')[0].decode('latin1')
GPU_SMMU = bytes.fromhex('12c733989232fb4fb0f42bd20e1f7f66')   # f6smmu, \_SB.MMU1

hb, base = q.load(Q + r'\qcdxkmbase8380_pa.bin'); he, ext = q.load(EXT + r'\qcdxkmext8380_CRD.bin')
def body(parts, n, key):
    """the package that starts with the text `key` in part n, wherever it is"""
    def walk(x):
        for e in x:
            if e[0] == 'p':
                if first(e[1]) == key: return e[1]
                r = walk(e[1])
                if r: return r
    r = walk(root(parts, n)); assert r, (n, key); return r

# engines: the 3D core and the video unit. MDPBLT, CRYPTO, VIDEO2 (the laptop's second encoder, AV1) hang on memory unit 0 or on parts without a driver; LPAC does not exist on the Adreno 735
e = body(base, 'ENGS', 'ENGINES'); gfx = next(k for k in kids(e, 'ENGINE') if named(k, 1) == 'GRAPHICS')
use = one(one(gfx, 'MMUINFO'), 'PAGETABLEUSAGE')
i = 0; keep = []   # pairs (context, stream): context 1 / 0x3030020 is LPAC's stream 1; writing it into this chip's stream table stops Windows (0x124)
while i < len(use):
    if use[i][0] == 'n' and i > 1 and i + 1 < len(use) and use[i + 1][0] == 'n':
        if use[i][1] != 1: keep += use[i:i + 2]
        i += 2
    else: keep.append(use[i]); i += 1
use[:] = keep
assert q.text(use) == ['PAGETABLEUSAGE, 4, GraphicsGlobalPT, 0, 0x3030000, GraphicsPerProcessPT, 0, 0x3030000, GraphicsSecurePT, 5, 0x30a0000, GraphicsGmuPT, 3, 0x3030060'], q.text(use)
prop = one(gfx, 'PROPERTIES'); assert q.text(prop)[2].strip() == 'GmemSize, 0x180000'   # 1.5 MB: the same on the Adreno 735
vid = next(k for k in kids(e, 'ENGINE') if named(k, 1) == 'VIDEO')
e[:] = [e[0], N(1 + VIDEO, e[1][2]), ('p', gfx)] + [('p', vid)] * VIDEO
p = body(base, 'ENGS', 'PAGETABLES'); t = [k for k in p if k[0] == 'p' and named(k[1], 0) in ('GraphicsGlobalPT', 'GraphicsPerProcessPT', 'GraphicsSecurePT', 'GraphicsGmuPT', 'MdpNonSecurePT') + ('VideoNonSecurePT', 'VideoSecurePT1', 'VideoSecurePT2', 'VideoSecurePT3', 'VideoSecurePT4') * VIDEO]
assert len(t) == 5 + 5 * VIDEO; p[:] = [p[0], N(len(t), p[1][2])] + t

# power steps (Hz, voltage level, highest memory speed) from qcom,gpu-pwrlevels, lowest first; all levels exist in this phone's own voltage list (gfx.lvl)
LOW = [(0x0F32FDC0, 0x38, 3), (0x150A5A40, 0x40, 3), (0x1DCD6500, 0x80, 7), (0x25BAD040, 0xC0, 8), (0x28C50300, 0xE0, 8), (0x2BDE7800, 0x100, 8), (0x31C516C0, 0x140, 9),
       (0x35A4E900, 0x180, 9), (0x389FD980, 0x190, 9), (0x3B9ACA00, 0x1A0, 9), (0x4190AB00, 0x1B0, 9)]; assert 1 <= STEPS <= len(LOW)
# memory speeds in kB/s from qcom,bus-table-ddr. Qualcomm's own table has the same nine (in bytes, rounded a little differently): level and share come from its rows, the speed from Android's
DDR = [0, 0x209A8E, 0x2DC6C0, 0x5CAF6A, 0x65CE03, 0x7CB163, 0xA3140C, 0xBDF5C2, 0xDBB3E5, 0xFBC520]
def comps(parts): return [e for e in root(parts, 'PMCL') if e[0] == 'p' and first(e[1]) == 'COMPONENT']
def number(c): return c[1][1][1]
g = next(c[1] for c in comps(base) if number(c) == 1); refresh = next(c[1] for c in comps(base) if number(c) == 0xD); screen = next(c[1] for c in comps(ext) if number(c) == 0)
def steps(s, rows):
    old = [e for e in s if e[0] == 'p']; assert first(old[0][1]) == 'PSTATE'; head = [e for e in s if e[0] != 'p']; out = []
    for i, (vals, pick) in enumerate(rows):
        x = [f if f[0] != 'p' else ('p', list(f[1])) for f in old[pick][1]]; x[1] = ('n', i, x[1][2])
        for at, v in vals: x[at] = ('n', v, max(x[at][2], (v.bit_length() + 7) // 8))
        out.append(('p', x))
    s[:] = head + out
freq, bw = [next(k for k in kids(g, 'ENGINE_PSTATE_SET') if any(e[0] == 's' and e[1].startswith(n) for e in k)) for n in (b'GRAPHICS_FREQ', b'GRAPHICS_BW')]
assert [x.strip() for x in q.text(freq)[:1] + q.text(bw)[:1]] == ['ENGINE_PSTATE_SET, 3, GRAPHICS_FREQ_CONTROL, CORE_CLOCK, 0xb, 3, TRUE, 7, 7', 'ENGINE_PSTATE_SET, 4, GRAPHICS_BW_CONTROL, BANDWIDTH, 0xb, 0, TRUE, 6, 6']
hi = LOW[:STEPS][::-1]
TOP = LOW[STEPS - 1][0]
steps(freq, [(((2, hz), (3, i)), 9) for i, (hz, lvl, m) in enumerate(hi)] + [(((2, 0), (3, len(hi))), 10)])
for i, ((hz, lvl, m), s) in enumerate(zip(hi, [e[1] for e in freq if e[0] == 'p'])):
    share, sub = [e[1] for e in s if e[0] == 'p']; assert q.text(sub)[0].startswith('0x38,') and q.text(share)[0].strip() == 'GPU, 0'
    sub[0] = ('n', lvl, max(sub[0][2], (lvl.bit_length() + 7) // 8))
    share[1] = ('n', 0 if i == len(hi) - 1 else hz * 100 // TOP, share[1][2])   # passive cooling: from this percentage on the step is allowed; the lowest always is
old = [e[1] for e in bw if e[0] == 'p']; rows = []
for i in range(LOW[STEPS - 1][2], 0, -1):
    k = [x for x in old if abs(x[2][1] / (DDR[i] * 1024) - 1) < 0.002]; assert len(k) == 1, hex(DDR[i])
    rows.append((((2, DDR[i] * 1024), (3, k[0][3][1])), old.index(k[0])))
steps(bw, rows + [(((2, 0), (3, 0x10)), 10)])
last = [e[1] for e in bw if e[0] == 'p'][-2]; one(last, 'GPU')[1] = ('n', 0, 4)
for s in (freq, bw):
    n = len([e for e in s if e[0] == 'p']); ints = [i for i, e in enumerate(s) if e[0] == 'n']; put(s, ints[1], n); put(s, ints[-2], n - 2); put(s, ints[-1], n - 2)   # number of steps, start with the lowest (qcom,initial-pwrlevel)
def renumber(c, n): c[1] = ('n', n, c[1][2]); return c
if SCREEN: import screen_power; BW = screen_power.component(first, screen)
else: screen[:] = [e for e in screen if not (e[0] == 'p' and first(e[1]) in ('PSTATE_SET', 'ENGINE_PSTATE_SET'))]; k = [i for i, e in enumerate(screen) if e[0] == 'n']; put(screen, k[-1], 0)
renumber(refresh, 2)
def pmcl(parts, lst): r = root(parts, 'PMCL'); assert r[2][1] == 7; r[2] = ('n', len(lst), r[2][2]); r[:] = [e for e in r if not (e[0] == 'p' and first(e[1]) == 'COMPONENT')] + [('p', c) for c in lst]
# Video unit: speeds of this phone (qcom,vidc@aa00000, qcom,allowed-clock-rates) in the place of the laptop's, highest first; the memory steps are plain amounts of bytes per second,
# the largest (22 GB/s) is below this phone's limit
VID = [(533333333, 0x180), (444000000, 0x100), (366000000, 0xC0), (338000000, 0x80), (240000000, 0x40), (0, 0)]
video = next(c[1] for c in comps(base) if number(c) == 3)
if VIDEO:
    core = next(k for k in kids(video, 'PSTATE_SET') if any(x[0] == 's' and x[1].startswith(b'VIDEO_CORE_CLOCK_CONTROL') for x in k)); rows = [x[1] for x in core if x[0] == 'p']
    assert [r[2][1] for r in rows] == [500000000, 424000000, 335000000, 300000000, 210000000, 0]
    for r, (hz, lvl) in zip(rows, VID): r[2] = ('n', hz, max(r[2][2], 4))
pmcl(base, [g, refresh] + [video] * VIDEO); pmcl(ext, [screen])

# the same numbers in the parts for the power driver
import copy
def drop(x, name):
    n = len(x); x[:] = [e for e in x if not (e[0] == 'p' and first(e[1]) == 'CLOCK' and any(k[0] == 'p' and first(k[1]) == name for k in e[1]))]
    return n - len(x) + sum(drop(e[1], name) for e in x if e[0] == 'p')
assert drop(root(base, 'G1MD'), 'gpu_cc_gx_cxo_clk') == 2   # this chip has no such clock, Android's list neither
if VIDEO:   # the power driver's side: without the clock of the laptop's second stage (bse), this chip has none (videocc of Android), and with this phone's speeds and levels
    g3 = root(base, 'G3MD'); assert drop(g3, 'video_cc_mvs0_bse_clk') == 10
    s2 = [k for k in kids(body(base, 'G3MD', 'COMPONENT'), 'PSTATE_SET') if k[1][1] == 2]; assert len(s2) == 1; rows = kids(s2[0], 'PSTATE'); assert len(rows) == 6
    for r, (hz, lvl) in zip(rows, VID):
        n = one(r, 'NPARESOURCE')[1][1]; assert n[1][1].startswith(b'/arc/client/rail_mmcx'); n[2] = ('n', lvl, max(n[2][2], 2))
        cl = [k[1][1] for k in kids(r, 'CLOCK')]; assert [first(c) for c in cl] == ['video_cc_mvs0_clk', 'video_cc_mvs0c_clk']
        for c in cl: c[2] = ('n', hz, max(c[2][2], 4))
gn = root(base, 'GNMD'); body(base, 'GNMD', 'COMPONENT')[1] = N(2)
g0 = copy.deepcopy(gn)
def comp0(x):
    for e in x:
        if e[0] == 'p':
            if first(e[1]) == 'COMPONENT': e[1][1] = N(0); return True
            if comp0(e[1]): return True
assert comp0(g0)
if SCREEN: g0 = screen_power.g0md(BW)

TEXT = 'SupportsSecureInAperture ZeroFlagSupportInPTE SupportsCacheCoherency SecureCarveoutSize allowDrmAbove1080p ZeroPageLowAddr ZeroPageHighAddr GRAPHICS DISPLAY'.split()
r = root(base, 'REGR')
def prune(x):
    x[:] = [e for e in x if e[0] != 'p' or first(e[1]) in TEXT or first(e[1]) is None]
    for e in x:
        if e[0] == 'p' and first(e[1]) is None: prune(e[1])
if VIDEO: TEXT.append('VIDEO')
prune(r)
def value(group, name, v): body(base, 'REGR', group); one(body(base, 'REGR', group), name)[1] = N(v)
# Shared cache: divided by F6AdspDxe (Android's table), handed to the driver by f6load 1.0.3.0 (cache.c): part 9 for the graphics chip, 11 for its page tables. Without that interface the driver works without the cache
if VIDEO: value('VIDEO', 'EnableSystemCache', 0)   # f6load hands out only the graphics chip's two parts so far
value('GRAPHICS', 'EnableSystemCache', 1); value('GRAPHICS', 'EnableSysCacheForGpuhtw', 1)
# Task switching: 0x1A (laptop) -> 1 = Qualcomm's own queue mode. 0x1A starts the switch with CP_CONTEXT_SWITCH_CNTL 0x361; bit 5 (drop the rest of the queue) exists only in the laptop chip's
# command firmware, ours (gen71100_sqe.fw 0x168, word 1B81) ends in its error loop 22DD = the hang 0x141
value('A7x', 'Preemption', 1)
# Climb to a higher speed: the laptop's 2.0 (16.16 number) is at 1100 MHz within 0.2 s, faster than Windows' heat limit can follow on this small chip (51 to 99 C in one second,
# up to 106 C measured, Windows switches off at 110). With 0.35 (0.7 s) bursts still peaked at 107 C, so 0.2 (1.1 s), the same as the way down; the lasting speed is the same
value('DCVS', 'IncreaseFilterBw', 0x3333)
# Clock adjustment on voltage dips (ACD): Android does not use it on this chip (no qcom,acd-level), the values in the step table are the laptop chip's
a7 = body(base, 'REGR', 'A7x'); a7.append(('p', [S('DisableGmuACD'), N(1)]))

meth = body(base, 'GPMD', 'METHOD_LIST') if first(root(base, 'GPMD')) != 'METHOD_LIST' else root(base, 'GPMD'); meth[:] = [e for e in meth if e[1].split(b'\0')[0] in (b'METHOD_LIST', b'DM1G', b'DMNG') + (b'DM3G',) * VIDEO]
d = body(base, 'TMDT', 'GPU'); d[:] = [('p', [k for k in e[1] if k[1].split(b'\0')[0] != b'MDPBLT']) if e[0] == 'p' else e for e in d]

disp = body(ext, 'ENGS', 'DISPLAYS'); d1 = next(k for k in kids(disp, 'DISPLAY') if named(k, 1) == 'INTERNAL1'); res = one(disp, 'RESOURCES')
pc = one(d1, 'PERF_CONTROLS')
if not SCREEN: pc[:] = [x for x in pc if x[0] != 'p']   # its component has no adjustable steps
mi = one(res, 'MMUINFO'); at = next(i for i, e in enumerate(mi) if e[0] == 'b' and len(e[1]) == 16 or e[0] == 's' and len(e[1]) == 16)
# The driver insists on a memory unit for the screen. Unit 0 belongs to the boot firmware's side here, so it gets the graphics unit's connection; no table is ever made there (patch 471ca4)
assert mi[at][1] == bytes.fromhex('e49a0736e8782d45af500cff78b2f1ca')   # unit 0; with the screen part that is right (f6smmu 2604 holds only the screen's stream there)
if not SCREEN: mi[at] = (mi[at][0], GPU_SMMU) + mi[at][2:]
u = one(mi, 'PAGETABLEUSAGE'); u[:] = [u[0], N(1, u[1][2]), S('MdpNonSecurePT')]
# Smaller screen sizes offered to Windows. The panel is built in upright (1220 x 2712) and used turned: Windows turns every size with it, and the driver drops sizes wider than the panel.
# The laptop's list is wide, so only upright ones came out (600 x 800 ...) and no 1280 x 720 or 1920 x 1080. Here: upright = wide in use. 720 x 1600 and 1080 x 2400 have the panel's own shape
SIZES = [(360, 640), (480, 640), (540, 960), (600, 800), (720, 1280), (768, 1024), (768, 1366), (800, 1280), (720, 1600), (900, 1600), (960, 1280), (1024, 1280), (1080, 1920), (1200, 1600), (1200, 1920), (1080, 2400)]
assert all(w <= 1220 and h <= 2712 and w < h for w, h in SIZES) and len(set(SIZES)) == len(SIZES)
sm = one(disp, 'PRIMARY_SOURCE_MODES'); one_size = sm[2]; assert sm[1][:2] == ('n', 32) and len(sm) == 34 and one_size[0] == 'p' and [e[:2] for e in one_size[1]] == [('n', 640), ('n', 480)]
if SCREEN: sm[1:] = [N(len(SIZES), sm[1][2])] + [('p', [N(w, one_size[1][0][2]), N(h, one_size[1][1][2])]) for w, h in SIZES]
disp[:] = [disp[0], disp[1], N(1, disp[2][2]), ('p', d1)] + [e for e in disp if e[0] == 'p' and first(e[1]) in ('RESOURCES',)] + [e for e in disp if e[0] == 'p' and first(e[1]) == 'PRIMARY_SOURCE_MODES'][:1]
nb = {'ENGS', 'G1MD', 'GNMD', 'GPMD', 'PMCL', 'REGR', 'TMDT'} | ({'G3MD'} if VIDEO else set())
def count(x): return len(x)
base = [(n, count(x), x) for n, c, x in base if n in nb]
ext = [(n, count(x), x) for n, c, x in ext if n == 'ENGS'] + [('G0MD', count(g0), g0)] + [(n, count(x), x) for n, c, x in ext if n == 'PMCL']
open(OUT + r'\f6gfx_base.bin', 'wb').write(q.save(hb['head'], base)); open(OUT + r'\f6gfx_ext.bin', 'wb').write(q.save(he['head'], ext))

# ---------------------------------------------------------------- driver
B = lambda a, to: 0x14000000 | ((to - a) >> 2 & 0x3FFFFFF)
NOP, RET = 0xD503201F, 0xD65F03C0
PATCH = [  # rva, original, new
    # screen: BasicDisplay keeps it
    (0x46457C, 0xD63F01E0, 0x12800000),            # DxgkCbAcquirePostDisplayOwnership is not called ("failed", which the driver allows)
    (0x464BC8, 0x5801CB48, B(0x464BC8, 0x464FFC)), # no UEFI variable about the screen, no mapping of the picture memory
    (0x471CA4, 0x34000308, B(0x471CA4, 0x471D04)), # no page tables for the screen
    (0x4721B4, 0xB94017E8, B(0x4721B4, 0x47230C)), # and none switched on, no take-over of the running picture
    (0x4A6554, 0x9400033D, 0x52800019),            # number of screens stays 0 instead of asking the screen hardware (4a7248) ...
    # The driver allocates its list of screens itself; with 0 screens it gets one empty entry (the same call as at 4a65e8), so that "no screen object" (+0x310 = 0)
    # is what it finds in the 140 places that look at entry 0 without a check, instead of address 0 (crash report 2311: first real power-off of the idle chip)
    (0x4A6558, 0x2A0003F9, 0x18006642), (0x4A655C, 0x36F80319, 0xD2800800), (0x4A6560, 0x7100033F, 0xD2806501), (0x4A6564, 0x1A9FB339, 0xB0FFEA08), (0x4A6568, 0xD503229F, 0xF941B508), (0x4A656C, 0x52801566, 0xD63F0100), (0x4A6570, 0x52801545, 0xF907C660), (0x4A6574, 0x52801524, 0xB40004A0), (0x4A6578, 0x52801503, 0x140001DB),
    # ... and the places that take "there is a list" for "there is a screen" keep the answer no
    (0x44F0F0, 0xB5000168, NOP), (0x476864, 0xB40001C8, B(0x476864, 0x47689C)), (0x47DC98, 0xB4000748, B(0x47DC98, 0x47DD80)),
    (0x47345C, 0x34000328, B(0x47345C, 0x4734C0)), # stop: the picture is not switched off either
    (0x4724D0, 0x1B1A7D01, 0x52820001),            # list for 0 screens: a size of 0 would count as out of memory
    (0x472630, 0xF95FAA80, B(0x472630, 0x472688)), # no screen power / picture start
    (0x467ED4, 0x9BB57D01, 0xD2800B01),            # list for 0 connections, the same
    (0x46AF28, 0x39089277, 0x3908927F),            # capability HybridIntegrated off: dxgkrnl refuses it without screens (goes back with the screen part)
# The automatic speed control starts measuring with the first picture shown (SetVidPnSourceAddress sets +0x1D0); without screens it stayed at its start value, 500 MHz, for ever.
# Set from the beginning instead (w21 = number of step lists, never 0; the replaced line only cleared a fresh, already empty field). Goes away with the screen part
(0x48A2DC, 0xB901CA7F, 0xB901D275),
# Its measuring timer (every 50 ms) is not set again after a short idle time, there too the next picture did that. The way back to activity now goes over the driver's own
# line that sets the timer (48ad88); the speed reached before stays. Goes away with the screen part
(0x48AD4C, 0x54000B81, 0x540001E1),
# Load measurement (49d480): the frequency came from a history the laptop's own controller firmware keeps in shared memory. This phone's firmware keeps none, so the load was
# always 0 and every measurement was thrown away (snapshot live25). Now the frequency the driver has set itself (+0x1108, in Hz) counts, as Qualcomm's code for the older family
# does it (490fa0). Stays: this belongs to the chip, not to the screen
(0x49D95C, 0x8B395108, 0xD503201F), (0x49D964, 0xB9402D08, 0xB9510AA8), (0x49D96C, 0xD366FD08, 0xD372FD08), (0x49D99C, 0x8B335288, 0xF9401BE8),
(0x49D9A4, 0xB9402D08, 0xB9510908), (0x49D9B0, 0xD366FD04, 0xD372FD04), (0x49DBBC, 0x10624DD3, 0x431BDE83),   # factor: Hz to MHz instead of kHz to MHz
# Start of the controller (4a2a30): the driver announces that speed history with setting 0x81. The phone's firmware does not know it and answers error 8 at every start; each time it also
# writes two error reports into its third queue, which the driver never empties. After about 25 starts that queue was full, the controller waited for room for ever, the start message
# timed out and the chip ran at 255 MHz until the next pause (found 2026-12-26 in the controller's stack). So: not sent, counts as done. Stays
(0x4A2A30, 0x97EE39F4, 0x52800020),
    # The stand-in for the screen's memory unit (see MMUINFO above) has no tables, but switched the graphics unit on once and never off again. So the power domain of the
    # whole chip stayed on: no real power-off, no reset (crash report g8: 2 users, one of them the screen). Its on/off requests are only noted; the room is that of a log call
    (0x3D74, 0xB9403280, 0x14000004), (0x3D84, 0x7100027F, 0xB9403280), (0x3D88, 0x1A9FB273, 0x350006C0), (0x3D8C, 0xD503229F, 0x97FFFF2B), (0x3D90, 0x52801586, 0x2A0003F3), (0x3D94, 0x52801565, 0x37F807B3), (0x3D98, 0x52801544, 0x14000007),
    # a query between Windows' "prepare" and "started" messages (a service asks, crash report g3): no level is set yet, current = -1 -> read far behind the table.
    # The requested level (+0x74) is always valid and the same as the current one afterwards
    (0x453F14, 0xB9403B09, 0xB9406F09), (0x43BB2C, 0xB9404149, 0xB9407549),
    # the only two unprotected uses of the screen hardware's table (+0xFC0), empty without screen hardware (crash report g4); go away with the screen part
    (0x46A8C8, 0xF95FAA88, B(0x46A8C8, 0x46A8E8)), # query of the 3D libraries: one bit about the screen stays 0
    (0x4AA13C, 0xF947E289, B(0x4AA13C, 0x4AA0EC)), # screen scaling: the driver's own answer "none"
    # partners that cannot exist on this phone (Qualcomm's secure services of the laptops): protected video only
    (0x470520, 0xD503237F, 0x52800000), (0x470524, 0xA9BC7BFD, RET),
    (0x470A60, 0xD503237F, 0x52800000), (0x470A64, 0xA9BE53F3, RET),
    # the same service for a laptop maker's colour calibration file (QCOM\\calibData.json) and for the keys of protected video: the driver waited 30 seconds for it at every
    # start (measured 2026-12-26) and at the first question about protected video, then went on without. Now it goes on without at once, on its own path for "none"
    (0xFE7EC, 0x36F02961, B(0xFE7EC, 0xFED18)), (0x47B8F4, 0x540035A1, B(0x47B8F4, 0x47BFA8)),
    # chip: SM8635 (family 0x94) runs the driver's path for the X1-45 (0x9A); both are Adreno 7xx generation 3 with the same registers
    # (0xD14F8 is the one function that hands out the chip FAMILY; 0xD1478 and 0xD14B8 next to it are version and number. a8f0 reads the raw value itself and
    # so leaves out the laptop's fuse address, as it should)
    (0xD14F8, 0xB9401688, 0x52801348),
    # memory mapped system timer: X1 0x17801000, here 0x17421000 (live.dts timer@17420000, frame 0, the same Arm timer)
    (0x45A2F0, 0x17801000, 0x17421000), (0x4CDCA8, 0x17801000, 0x17421000), (0x4CDCB0, 0x17801000, 0x17421000),
    (0x49AC8C, 0x52803FE5, B(0x49AC8C, 0x49ACB4)),         # chip number read from the 3D core (known: 0x86, 0x92): any other = path of the X1-45, 0x30C000
    (0x4A2570, 0x52A0E1FA, 0x52A0E17A),            # chip number for the GMU firmware: 7.11.0 (Adreno 735) instead of 7.15.0
    # second voltage rail of the 3D core: mx.lvl as in this phone's Android driver (gen7_build_rpmh_tables in msm_kgsl.ko); gmxc.lvl does not exist on this chip
    (0x578E8C, 0x9126A100, 0x91270100),
    # A size with another shape than the panel (1920 x 1080 on 2712 x 1220): the driver made a canvas in the panel's shape and put the picture in its middle = black bars, although Windows
    # asks for "stretch" (measured 2026-12-26). It has no way to stretch; now it always takes the branch for "same shape": canvas = picture, offsets 0, the final scaler has its own steps for
    # width and height. Wanted here: no bars. "Keep the shape" (older programs may ask for it) fills the screen too: this place is not told what Windows wants
    (0x4B5668, 0x54000121, NOP),
# Pictures cut after every tile (what the driver tells the 3D libraries, 4861d0, bit 18): only right when the chip's firmware switches tasks itself (Preemption 0x1A). In the queue mode we use
# (Preemption 1, see above) the ring gets "both halves of the chip" (CP_THREAD_CONTROL 3, 2d718) in front of every piece, but a tile belongs to the drawing half only (THREAD_CONTROL 1 at the
# end of the sorting pass): the sorting half ran the second tile too = hang 0x141 in DirectX 12 and everything on top of it (DirectX 9: two draws with different blending at 1024 x 768,
# Supreme Commander). Found 2026-12-27 with drivers\f6gfx\test\d9draw.cpp + f6dev\dx12_set.ps1. Joining whole command lists (count in the low 12 bits) stays. If Preemption goes back to 0x1A, take this out
(0x4862C4, 0x320F0528, 0x320F0128),
# Memory channels = which of two tile layouts the 3D libraries use when they arrange a texture themselves (picture handed over at creation; R8, BC1, BC4: MiSide's hair in shuffled blocks,
# 2026-12-27, test\texup.cpp). The driver always sets the chip to the layout for 8 (register 0x534 = 1, as Android; the phone's qcom,sde-macrotile-mode is 1 too), but told the libraries the
# number from UEFIDisplayInfo, where our F6ScreenDxe had written 4. Now 8, whatever the start firmware says
(0x464E10, 0xB944DFE9, 0x52800109),
    # the phone's own firmware from files (settings GmuFwFile, CpUcodeFile); the driver allows that only on development chips
    (0x49B2FC, 0x34000820, NOP), (0x4A12DC, 0x340007E0, NOP)]
d = bytearray(open(Q + r'\qcdxkm8380.sys', 'rb').read()); e = struct.unpack_from('<I', d, 0x3C)[0]; o0 = e + 24 + struct.unpack_from('<H', d, e + 20)[0]
# With the screen part these are no longer needed: they kept the driver away from a screen that belonged to BasicDisplay
NO_SCREEN = {0x46457C, 0x464BC8, 0x471CA4, 0x4721B4, *range(0x4A6554, 0x4A657C, 4), 0x44F0F0, 0x476864, 0x47DC98, 0x47345C, 0x4724D0, 0x472630, 0x467ED4, 0x46AF28, 0x48A2DC, 0x48AD4C,
             *range(0x3D74, 0x3D9C, 4), 0x46A8C8, 0x4AA13C}
assert len([p for p in PATCH if p[0] in NO_SCREEN]) == 33, len([p for p in PATCH if p[0] in NO_SCREEN])
if SCREEN: PATCH = [p for p in PATCH if p[0] not in NO_SCREEN]
SEC = [(o0 + 40 * i, *struct.unpack_from('<IIII', d, o0 + 40 * i + 8)) for i in range(struct.unpack_from('<H', d, e + 6)[0])]
def off(r): return next(raw + r - va for h, vs, va, rs, raw in SEC if va <= r < va + rs)
for r, old, new in PATCH:
    w = struct.unpack_from('<I', d, off(r))[0]; assert w == old, (hex(r), hex(w), hex(old)); struct.pack_into('<I', d, off(r), new)
if VIDEO:   # the video unit: Iris 3 with 2 pipes; the driver knows it with 4 (X1-85, X1E) and as 0x8010xxxx, the phone's one says 80120002
    for r, old, new in [
        (0x4CB114, 0xB94482C8, 0xB8756A68), (0x4CB118, 0x7213051F, 0x120E7908), (0x4CB11C, 0x54000161, 0xB8356A68), (0x4CB120, 0xF9400A88, B(0x4CB120, 0x4CB148)),   # version 8012 -> 8010 (room: a log call)
        (0x501C00, 0x52800093, 0x52800053), (0x502890, 0x52800098, 0x52800058),                                                                              # pipes, for the sizes of the working memory
        *[(r, 0x1E2A1011, 0x1E2C1011) for r in (0x787C8, 0x78C0C, 0x78C74, 0x78CB8)],                                                                         # and for the speed needed: share per pipe 1/4 -> 1/2
        # Protected calls: for the X1-45 the driver takes its table for the laptop's service TrEE ({ae865c08}, does not exist here, the start of the video part failed, rev 43). The table behind it
        # (2fbd30, used for the older chips) sends the same two calls over the interface of f6load ({41c66d2a})
        (0x4CCF5C, 0x91178348, 0x9119C348),
        # Start failed before the memory unit was connected: Qualcomm's clean-up uses the missing record (+0x7778 = 0) and stops Windows (0x7E). Now only with a record (room: a debug print)
        (0x4C6044, 0xB94002A8, 0xF97BBE88), (0x4C6048, 0x36200108, 0xB40003C8), (0x4C604C, 0xB0FFE908, B(0x4C604C, 0x4C609C)),
        # The laptop driver then replaces the largest sizes and speeds of the list by the X1-45's (4096x2304, 7776000 blocks/s). Off: this chip's own stay (up to 7680, 3916800 blocks/s)
        (0x4CC3C4, 0xD28BFD08, B(0x4CC3C4, 0x4CC5D8)),
        # Command set: the phone's firmware (3.4) speaks the older set of Windows commands (sync process 110001, decode 111001, answers 120001..), the one the driver uses for all chips before the X1; the newer set of
        # the laptop firmware (create session 02000005, copy data 02000003, list of codecs 06000001) is not in it. Start functions: always the older ones (was: chip family below 0x88) ...
        (0x4C4E44, 0x7102213F, 0x7103FD3F),
        # ... and in the older function for the preparation of a session the bell of this chip (A0148/A0150, as Android rings it; was: only for the families 0x71 and 0x76, others at DF018)
        (0x7E914, 0x7101C51F, 0x7102691F),
        (0x2FB848, 481000000, 533333333)]:                                                                                                                 # highest speed, the other four are the same
        w = struct.unpack_from('<I', d, off(r))[0]; assert w == old, (hex(r), hex(w), hex(old)); struct.pack_into('<I', d, off(r), new)
    # ... and the table of the newest chip (2fbd60): rows of the command set (functions, sizes of the decode/encode commands, flag "new set") as in the tables of the three older ones; sizes of the working memory
    # (first two rows) stay those of this hardware
    T, O = 0x2FBD60, 0x2FBC40
    for k in (0x10, 0x28, 0x30): d[off(T + k):off(T + k) + 8] = d[off(O + k):off(O + k) + 8]
    assert struct.unpack_from('<II', d, off(T + 0x54)) == (0, 1) and struct.unpack_from('<II', d, off(O + 0x54)) == (0, 0); d[off(T + 0x38):off(T + 0x60)] = d[off(O + 0x38):off(O + 0x60)]
    old, new = 'qcvss8380_pa.mbn'.encode('utf-16le'), 'f6gfx_vss.mbn'.encode('utf-16le'); z = off(0x5ABFF0); assert d[z:z + len(old) + 2] == old + b'\0\0' and d.count(old) == 1; d[z:z + len(old)] = new.ljust(len(old), b'\0')
if SCREEN: import screen_desc; print(screen_desc.apply(d, off), 'changes of the screen description')
# Switching the screen on, as Android does it (msm_drm: dsi_display_prepare, dsi_panel_enable, dsi_panel_update_pps). The driver left out two things; the panel 42 02 0a showed noise after
# its first sleep, because it had forgotten the table that the boot firmware had given it (found 2027-01-02)
if SCREEN:
    # 1. Packet kind 0A (the table that says how to unpack the picture, 128 bytes): missing in the list of kinds allowed in a panel description, although the code that builds packets knows it.
    #    It gets the row of kind 19, an empty packet that no description here uses
    for r, old, new in ((0x313E70, 0x19, 0x0A), (0x313E74, 0, 128), (0x313E78, 65536, 128)): w = struct.unpack_from('<I', d, off(r))[0]; assert w == old, (hex(r), hex(w)); struct.pack_into('<I', d, off(r), new)
    # 2. The panel's reset belongs between "data lines up" and the first command. Three places send the set-up list (our panels: 15B1A0); in front of it now the driver's own adjustable step INTERNAL1_RESET
    #    (set 0, see screen_power.py): value 0 = pin down, value 1 = pin up. Called like the other steps (1333f0): only when waiting is allowed (IRQL 0), device 134298, step 134388 (7F, set, component), callback +48.
    #    A panel that is awake when it gets the reset takes no "wake up" (11) for 120 ms, a sleeping one only needs 5 (usual in the data sheets). It is awake at the first start (the boot firmware's
    #    picture) and when the refresh rate changes: 42 02 0a stayed black then. The pin tells: up = awake, because every "off" puts it down. Only then 80 ms more, on top of the 45 of set 0
    AT, CALLS = 0x1E6A40, (0x15B1A0, 0x1428C0, 0x15DD98); BLr = lambda a, to: 0x94000000 | ((to - a) >> 2 & 0x3FFFFFF); page = lambda a, to, reg: 0x90000000 | ((to >> 12) - (a >> 12) & 3) << 29 | ((to >> 12) - (a >> 12) >> 2 & 0x7FFFF) << 5 | reg
    c = [0xA9BA7BFD, 0xA90107E0, 0xA9020FE2, 0xA90353F3, 0xF90023F5, 0x910003FD, 0x2A0003F5,                      # keep x0-x3, x19-x21; w21 = display
         ('page', 0x1E7000, 8), 0xF9400108, 0xD63F0100, 0x53001C08, 0x350006C8,                                   # IRQL not 0: no reset
         0x2A1503E1, 0x52800020, ('call', 0x134298), 0xAA0003F3,                                                  # x19 = device
         0x52800002, 0x2A1503E1, 0x52800020, ('call', 0x134388), 0x9268DC14, 0xB4000593, 0xB4000560,              # x20 = step of the core clock with set 0 instead of 3
         ('page', 0x41E000, 8), 0xF9479108, 0xF9400508, 0xB40004E8, 0xF9402515, 0xB40004B5,                       # x21 = callback +48
         0x52800028, 0xB90053E8, 0x52804082, 0xD2820001, 0x529A0000, 0x72A1E200, ('page', 0x1E7000, 8), 0xF9415108, 0xD63F0100, 0xB4000100,      # pin 13 at 0xF10D004 (MmMapIoSpaceEx); not readable = awake
         0xB9400408, 0x12000508, 0xB90053E8, 0xD2820001, ('page', 0x1E7000, 8), 0xF9414508, 0xD63F0100,                                          # keep its level, MmUnmapIoSpace
         0xD2800002, 0xF90027E2, 0x52800023, 0xAA1403E1, 0xAA1303E0, 0xAA1503EF, ('page', 0x1E7000, 17), 0xF9432631, 0xD63F0220, 0xD63F01E0,
         0xF94027E2, 0x91000442, 0xF100085F, 0x54FFFE83,                                                          # the same with value 1
         0xB94053E8, 0x34000088, 0x52871000, 0x72A00020, ('call', 0x13B398),                                      # was awake: 80000 us more
         0xF94023F5, 0xA94353F3, 0xA9420FE2, 0xA94107E0, 0xA8C67BFD, ('jump', 0x15CD90)]
    c = [x if isinstance(x, int) else page(AT + 4 * i, x[1], x[2]) if x[0] == 'page' else (BLr if x[0] == 'call' else B)(AT + 4 * i, x[1]) for i, x in enumerate(c)]
    h, vs, va, rs, raw = next(s for s in SEC if s[2] == 0x2000); q = raw + AT - va; assert va + vs <= AT and AT + 4 * len(c) <= va + rs and not any(d[q:q + 4 * len(c)])
    d[q:q + 4 * len(c)] = struct.pack('<%dI' % len(c), *c); struct.pack_into('<I', d, h + 8, AT + 4 * len(c) - va)
    for r in CALLS: w = struct.unpack_from('<I', d, off(r))[0]; assert w == BLr(r, 0x15CD90), hex(w); struct.pack_into('<I', d, off(r), BLr(r, AT))
# the phone's own protected 3D firmware (signed by Xiaomi) under its own name; f6load loads it
old, new = 'qcdxkmsucpurwa.mbn'.encode('utf-16le'), 'f6gfx_zap.mbn'.encode('utf-16le'); z = off(0x587988); assert d[z:z + len(old) + 2] == old + b'\0\0' and d.count(old) == 1; d[z:z + len(old)] = new.ljust(len(old), b'\0')
# events also to the kernel's debug output (test aid, off with --quiet): the driver keeps them in its own memory only, gone after a failed start
if '--quiet' not in sys.argv:
    LOG, CAVE, SLOT = 0x105A4, 0x10D0, 0x1E73D0; h, vs, va, rs, raw = SEC[0]; assert vs == 0xCC and rs == 0x200 and not any(d[off(CAVE):off(CAVE) + 0x130])
    first_ins = struct.unpack_from('<I', d, off(LOG))[0]; assert first_ins == 0xA9BB53F3
    P = lambda op, a, b, imm: op | (imm // 8) << 15 | b << 10 | 31 << 5 | a
    mov = lambda a, b: 0xAA0003E0 | b << 16 | a
    save = [(0, 1, 0), (2, 3, 0x10), (4, 5, 0x20), (6, 7, 0x30), (29, 30, 0x40)]
    c = [0xD10183FF] + [P(0xA9000000, *x) for x in save] + [mov(7, 1), mov(8, 3), mov(3, 2), mov(6, 5), mov(5, 4), mov(4, 8), 0x52800000 | 77 << 5, 0x52800001, None, None, None, 0xD63F0200] + [P(0xA9400000, *x) for x in save] + [0x910183FF, first_ins, None]
    f = CAVE + 4 * len(c); k = c.index(None); pc = CAVE + 4 * k; c[k] = 0x10000000 | (f - pc & 3) << 29 | (f - pc >> 2 & 0x7FFFF) << 5 | 2
    pc += 4; pg = (SLOT >> 12) - (pc >> 12); c[k + 1] = 0x90000000 | (pg & 3) << 29 | (pg >> 2 & 0x7FFFF) << 5 | 16; c[k + 2] = 0xF9400000 | ((SLOT & 0xFFF) // 8) << 10 | 16 << 5 | 16
    c[-1] = B(CAVE + 4 * (len(c) - 1), LOG + 4); blob = b''.join(struct.pack('<I', x) for x in c) + b'f6gfx %x: %x %x %x @%p\n\0'
    assert CAVE + len(blob) <= va + rs; d[off(CAVE):off(CAVE) + len(blob)] = blob; struct.pack_into('<I', d, h + 8, CAVE + len(blob) - va); struct.pack_into('<I', d, off(LOG), B(LOG, CAVE))
# Hang 0x141 while Windows slips a job in between (Unigine Valley, 2026-12-26). Before every job the queue asks a flag in the shared page (+28,
# set and cleared by the driver on the processor): skip this job or not. The chip works a queue off with two threads (BR draws, BV sorts ahead) and BOTH ask for themselves, BV often much
# earlier. If the flag changes in between, one thread is inside the job and the other is not, and they wait for each other for ever. The laptops never use this way (their task switching
# 0x1A is not possible here, see Preemption). Now: both threads meet, BR alone copies the flag to a free place, both meet again and ask the copy. 12 more queue words per job
if True:
    HOOK, FN, ROOM, END, COPY = 0x2B918, 0x2D718, 0x1180, 0x1200, 0xE0; BLa = lambda a, to: 0x94000000 | ((to - a) >> 2 & 0x3FFFFFF)
    one = lambda at, old, new: (struct.unpack_from('<I', d, off(at))[0] == old or sys.exit('queue fix: %x is %x' % (at, struct.unpack_from('<I', d, off(at))[0]))) and struct.pack_into('<I', d, off(at), new)
    one(0x2B88C, 0x1A8802A8, NOP)                 # room in the queue: the 12 words of the other way (cbz above: that way never asks the flag) now always
    one(HOOK, BLa(HOOK, FN), BLa(HOOK, ROOM))
    # meet, BR only; copy: flags, to, from; wait until written; nothing; meet, both. (The switch w7 of the function is NOT a meeting: 0x08000003 turns the second thread off)
    LIT = [0x70970001, 0x80000001, 0x70738005, 0x70928000, 0x70108000, 0x80000003]; at = ROOM; stp = lambda a, b: 0x28810000 | b << 10 | 1 << 5 | a      # stp wA, wB, [x1], #8
    # only x8..x12 may change, as in the function itself: the caller counts on that (x13)
    c = [0xA9BE7BFD, 0xA9010BE1, ('l', 8, 0), ('l', 9, 1), stp(8, 9), ('l', 9, 2), stp(9, 31), 0x91000000 | (COPY - 0x28) << 10 | 2 << 5 | 11, 0xD360FC00 | 11 << 5 | 12, stp(11, 12),
         0xD360FC00 | 2 << 5 | 12, stp(2, 12), ('l', 9, 3), ('l', 10, 4), stp(9, 10), ('l', 9, 5), stp(8, 9), 0xAA0B03E2, 'call', 0xA9410BE1, 0xA8C27BFD, RET]; n = len(c)
    c = [BLa(at + 4 * i, FN) if x == 'call' else 0x18000000 | (n + x[2] - i) << 5 | x[1] if isinstance(x, tuple) else x for i, x in enumerate(c)] + LIT; assert at + 4 * len(c) <= END
    # behind the event copy in the first section: always in memory (the queue is filled under a lock, code that can be paged out must not be used there)
    h, vs, va, rs, raw = SEC[0]; vs, = struct.unpack_from('<I', d, h + 8); q = raw + at - va; assert va + vs <= at and END <= va + rs and not any(d[q:q + END - at]) and struct.unpack_from('<I', d, h + 36)[0] >> 29 & 1
    d[q:q + 4 * len(c)] = b''.join(struct.pack('<I', x) for x in c); struct.pack_into('<I', d, h + 8, at + 4 * len(c) - va)# Test aid (--probe): messages "f6gfx f00x: a b c" at chosen places, to follow the brightness from Windows to the panel. The code sits in the body of 470520, which returns at once (see above)
if '--probe' in sys.argv:
    ROOM, END, SLOT = 0x470528, 0x470940, 0x1E73D0; lw = lambda t, n, o: 0xB9400000 | (o // 4) << 10 | n << 5 | t; lx = lambda t, n, o: 0xF9400000 | (o // 8) << 10 | n << 5 | t; w_ = lambda a, b: 0x2A0003E0 | b << 16 | a
    BL = lambda a, to: 0x94000000 | ((to - a) >> 2 & 0x3FFFFFF); PR = [(a, a + 1, 8 * a) for a in range(0, 18, 2)] + [(29, 30, 0x90)]; pq = lambda op, a, b, imm: op | (imm // 8) << 15 | b << 10 | 31 << 5 | a
    # printer: w0 = number, w1..w3 = values -> DbgPrintEx(77, 0, text, number, a, b, c)
    c = [0xA9BF7BFD, w_(6, 3), w_(5, 2), w_(4, 1), w_(3, 0), 0x52800000 | 77 << 5, 0x52800001, None, None, None, 0xD63F0200, 0xA8C17BFD, 0xD65F03C0]; txt = ROOM + 4 * len(c); body_ = b'f6gfx %x: %x %x %x\n\0'; body_ += b'\0' * (-len(body_) % 4)
    pc = ROOM + 28; c[7] = 0x10000000 | (txt - pc & 3) << 29 | (txt - pc >> 2 & 0x7FFFF) << 5 | 2; pc += 4; pg = (SLOT >> 12) - (pc >> 12); c[8] = 0x90000000 | (pg & 3) << 29 | (pg >> 2 & 0x7FFFF) << 5 | 16; c[9] = lx(16, 16, SLOT & 0xFFF)
    blob = b''.join(struct.pack('<I', x) for x in c) + body_; d[off(ROOM):off(ROOM) + len(blob)] = blob; at = ROOM + len(blob)
    for n, site, ins, prep in [
        (1, 0x439C04, lw(8, 10, 0x26C), [w_(1, 20), lw(2, 10, 0x26C), lw(3, 10, 0x270)]),            # Windows sets percent (interface 1 and 2): value, lock 1, lock 2
        (2, 0x43A450, lw(8, 9, 0x26C), [w_(1, 22), lw(2, 9, 0x26C), lw(3, 9, 0x270)]),               # Windows sets millinits (interface 3): value, locks
        (3, 0x4A5758, lx(8, 0, 0), [w_(1, 21), w_(2, 20), 0x52800003]),                              # handed on: percent, screen
        (4, 0x4B4354, lx(0, 19, 0x5D8), [w_(1, 21), w_(2, 20), 0x52800003]),                         # taken by the screen object: way of the change
        (5, 0x13F9D8, lw(8, 19, 0x5C), [w_(1, 20), lw(2, 19, 0x5C), 0x1E260143]),                    # on the way to the panel: screen, kind of backlight, value (float)
        (6, 0x4A9D8C, lw(8, 21, 8), [w_(1, 22), lw(2, 21, 8), 0x52800003]),                          # lock 2 changes
        (7, 0x4ABAA4, 0xB9026D09, [w_(1, 9), w_(2, 20), w_(3, 26)])]:                                # lock 1 set at the start of the picture
        assert struct.unpack_from('<I', d, off(site))[0] == ins, hex(site)
        c = [0xD10003FF | 0xA0 << 10] + [pq(0xA9000000, *x) for x in PR] + prep + [0x52800000 | (0xF000 | n) << 5]; c += [BL(at + 4 * len(c), ROOM)] + [pq(0xA9400000, *x) for x in PR] + [0x910003FF | 0xA0 << 10, ins]; c += [B(at + 4 * len(c), site + 4)]
        assert at + 4 * len(c) <= END; d[off(at):off(at) + 4 * len(c)] = b''.join(struct.pack('<I', x) for x in c); struct.pack_into('<I', d, off(site), B(site, at)); at += 4 * len(c)
    print('probes up to', hex(at))
# Windows refuses the driver (0xC0000182) unless the version in the file equals DriverVer in the INF: last part = our revision
REV = int(next((x[4:] for x in sys.argv if x.startswith('rev=')), '1')); v = d.find(struct.pack('<II', 0xFEEF04BD, 0x10000)); assert v > 0 and d.find(struct.pack('<II', 0xFEEF04BD, 0x10000), v + 1) < 0
assert struct.unpack_from('<II', d, v + 8) == (31 << 16, 148 << 16); struct.pack_into('<I', d, v + 12, 148 << 16 | REV)
# old signature away, checksum new
o = e + 24; c = o + 112 + 8 * 4; a, n = struct.unpack_from('<II', d, c)
if a: assert a + n == len(d); del d[a:]; struct.pack_into('<II', d, c, 0, 0)
struct.pack_into('<I', d, o + 64, 0); s = 0
for (w,) in struct.iter_unpack('<H', bytes(d) + b'\0' * (len(d) & 1)): s += w; s = (s & 0xFFFF) + (s >> 16)
struct.pack_into('<I', d, o + 64, s + len(d)); open(OUT + r'\f6gfx.sys', 'wb').write(d)

for a, b in (('gen71100_gmu.bin', 'f6gfx_gmu.bin'), ('gen71100_sqe.fw', 'f6gfx_sqe.fw'), ('gen71100_zap.mbn', 'f6gfx_zap.mbn')): shutil.copyfile(FW + '\\' + a, OUT + '\\' + b)
# Qualcomm's 3D libraries for programs (some with corrections, see UPATCH below; the rest unchanged with Qualcomm's signature): Direct3D 11 and 12, shader compiler, DirectML, statistics. ARM64X = for ARM and for emulated x64 programs
import os
UM = ['qcdx11arm64xum.dll', 'qcdx12arm64xum.dll', 'qcgpuarm64xcompilercore.DLL', 'qcdxdmlarm64x.dll', 'qcegparm64x.dll', 'qcdxsdarm64x.dll']
# Vulkan and OpenCL, also Qualcomm's unchanged files (64-bit only, there are no 32-bit ones). The general loaders vulkan-1.dll and OpenCL.dll are part of Windows itself (Microsoft's
# signature, 64- and 32-bit): Qualcomm's INF brings its own ones, we leave those of Windows alone. The loaders find the driver through VulkanDriverName / OpenCLDriverName
UM += ['qcvk_icd_arm64x.json', 'qcvkarm64xum.dll', 'qcvkarm64xcompiler.dll', 'adreno_utils.dll', 'libgsluser.dll', 'OpenCL_adreno.dll', 'CB.dll', 'q3dtools_adreno.dll', 'qcclarm64xcompiler.dll', 'kernelmanager.dll', 'kcl.dll']
for a in UM:
    if not os.path.exists(OUT + '\\' + a) or os.path.getsize(OUT + '\\' + a) != os.path.getsize(Q + '\\' + a): shutil.copyfile(Q + '\\' + a, OUT + '\\' + a)
# Encoders for Windows' media programs (H.264, HEVC) and the library below them; the phone's video unit cannot encode AV1. The way below decodes too: it is in the Direct3D 11 library
VENC = ['qcvidencarm64xum.DLL', 'qcvidencx86um.DLL', 'qcvidencarm64xmfth2648380.dll', 'qcvidencx86mfth2648380.dll', 'qcvidencarm64xmfthevc8380.dll', 'qcvidencx86mfthevc8380.dll'] if VIDEO else []
for a in VENC:
    if not os.path.exists(OUT + '\\' + a) or os.path.getsize(OUT + '\\' + a) != os.path.getsize(Q + '\\' + a): shutil.copyfile(Q + '\\' + a, OUT + '\\' + a)
UM += VENC
MFT = ''
if VIDEO:
    shutil.copyfile(os.path.join(os.path.dirname(FW), 'video', 'vpu30_2v.mbn'), OUT + r'\f6gfx_vss.mbn'); UM.append('f6gfx_vss.mbn')   # this phone's own video firmware, signed by Xiaomi
    # Windows' list of encoders exactly as in Qualcomm's INF, without the entries for AV1
    qi = open(Q + r'\qcdx8380.inf', 'rb').read(); qi = qi.decode('utf-16') if qi[:2] in (b'\xff\xfe', b'\xfe\xff') else qi.decode('utf-8-sig'); qi = qi.replace('\r\n', '\n')
    sec = qi.split('[QCDX_MftRegistration]\n', 1)[1].split('\n[', 1)[0].split('\n'); sec = [re.sub(r',\s+', ', ', x.strip()) for x in sec if x.startswith('HKLM') and '0705ab91' not in x.lower() and '%miracast' not in x.lower()]
    assert len(sec) == 4 * 13 and all('7790ee16' in x.lower() or '5aaffe75' in x.lower() for x in sec), len(sec); MFT = '\n[F6GFX.Mft]\n' + '\n'.join(sec) + '\n'
# The same for 32-bit programs, laid out as in Qualcomm's INF: ordinary x86 files in SysWOW64, the hybrid ones (ARM code inside) under the SAME names in SyChpe32, where Windows
# looks first. Without them a 32-bit program finds no 3D driver at all (Unigine Valley, 2026-12-26: no 3D window)
WOW = [('qcdx11x86um.dll', 'qcdx11chpeum.dll'), ('qcdx12x86um.dll', 'qcdx12chpeum.dll'), ('qcgpux86compilercore.DLL', 'qcgpuchpecompilercore.dll'), ('qcdxdmlx86.dll', 'qcdxdmlchpe.dll'),
       ('qcegpx86.dll', 'qcegpchpe.dll'), ('qcdxsdx86.dll', 'qcdxsdchpe.dll')]
WOWV = '\nqcvidencum.DLL, qcvidencx86um.DLL,,0x00004000' if VIDEO else ''   # name for 32-bit programs as in Qualcomm's INF
for a in [x for p in WOW for x in p]:
    if not os.path.exists(OUT + '\\' + a) or os.path.getsize(OUT + '\\' + a) != os.path.getsize(Q + '\\' + a): shutil.copyfile(Q + '\\' + a, OUT + '\\' + a)
# ---------------------------------------------------------------- corrections in Qualcomm's 3D libraries (rev 52, found 2026-12-27 with Dirt Town)
# 1. Shader compiler, "Assertion failed: PHIUseLI" (result 0xB, Direct3D 12 then drops the device with 0x887A0020; the 32-bit compiler never comes back): when values that meet in one
#    place are moved to memory, it checks if all have the same slot and keeps a register free for moving if not. It looks each value up at the start of the NEXT block; one that ends before
#    is not found and the compiler gives up. Now "not found" takes the way of "not the same slot" (one register is kept free), which is right in both cases.
# 2. Direct3D 12, copies overtake shader writes: work is separated before a copy INTO something (states 0x1400) but not for "shader reads -> copy OUT of it", so the first copy of a
#    piece of work got the data from before the shader. Now the test covers the copy and resolve sources too (0x3C00).
W4 = lambda *a: [(r, struct.pack('<I', x), struct.pack('<I', y)) for r, x, y in a]; COPY = lambda *a: W4(*[(r, 0x52828008, 0x52878008) for r in a])
UPATCH = {
    'qcgpuarm64xcompilercore.DLL': W4((0xC5E63C, 0xB4001E00, 0xB4000E00), (0x1F46AEC, 0xB4001E60, 0xB4000E00)),
    'qcclarm64xcompiler.dll': W4((0xC4E8B4, 0xB4001E00, 0xB4000E00), (0x2013F84, 0xB4001E60, 0xB4000E00)),   # OpenCL, same source
    'qcgpuchpecompilercore.dll': W4((0xDE37A4, 0x340024A0, 0x34001000)),
    'qcgpux86compilercore.DLL': [(0xAC9140, bytes.fromhex('0f84c9020000'), bytes.fromhex('0f8496010000'))],
    'qcdx12arm64xum.dll': COPY(0x24B4C, 0x29960, 0x1CCC88, 0x1D1D7C), 'qcdx12chpeum.dll': COPY(0x27DA4, 0x2D668),
    'qcdx12x86um.dll': [(0x40D25, bytes.fromhex('f7c100140000'), bytes.fromhex('f7c1003c0000'))]}
def checksum(d, at):
    struct.pack_into('<I', d, at, 0); s = 0
    for (w,) in struct.iter_unpack('<H', bytes(d) + b'\0' * (len(d) & 1)): s += w
    while s >> 16: s = (s & 0xFFFF) + (s >> 16)
    struct.pack_into('<I', d, at, s + len(d))
def upatch(name):
    """patched copy without Qualcomm's (now wrong) signature; the package's catalog covers it"""
    d = bytearray(open(Q + '\\' + name, 'rb').read()); pe = struct.unpack_from('<I', d, 60)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]; oh = struct.unpack_from('<H', d, pe + 20)[0]; opt = pe + 24
    sec = [struct.unpack_from('<IIII', d, opt + oh + 40 * i + 8) for i in range(n)]
    for r, old, new in UPATCH[name]:
        o = next(ro + r - va for vs, va, rs, ro in sec if va <= r < va + rs); assert d[o:o + len(old)] == old, (name, hex(r), d[o:o + len(old)].hex()); d[o:o + len(new)] = new
    c = opt + (112 if struct.unpack_from('<H', d, opt)[0] == 0x20B else 96) + 32; a, n = struct.unpack_from('<II', d, c)
    if a: assert a + n == len(d); del d[a:]; struct.pack_into('<II', d, c, 0, 0)
    checksum(d, opt + 64); open(OUT + '\\' + name, 'wb').write(d); print('corrected', name, len(UPATCH[name]), 'places')
for a in UPATCH: upatch(a)
# Our layer in front of the Direct3D 11 library: video decoding with the phone's video unit (drivers\f6vid\dx, build\layer.ps1), everything else goes straight through to Qualcomm's file beside it
LAYER = SCREEN and not VIDEO; D11, D11W = ('f6dx11.dll', 'f6dx11x86.dll') if LAYER else ('qcdx11arm64xum.dll', 'qcdx11x86um.dll'); ONCE = []; LW = LC = ''
if LAYER:
    for a in (D11, D11W): shutil.copyfile(next(x[6:] for x in sys.argv if x.startswith('layer=')) + '\\' + a, OUT + '\\' + a)
    UM.append(D11); ONCE = [D11W]; LW = '\n' + D11W + ',,,0x00004000'; LC = '\n' + D11W
NOPOST = '''; the boot screen belongs to the basic display device (PIC0): Windows must not take the graphics chip for its owner (Microsoft's spelling). Goes away with the screen part
HKLM, SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers, DisableAutoAcpiPostDeivce, %REG_DWORD%, 1
'''
# The package with the screen part has its own device id and service name: it crashes on a firmware without the screen's entries (uefi\make_ssdt.py, --panel), the other one keeps running there
SCR = lambda t: t.replace('%Dev% = F6GFX, ACPI\\F6WA000B', '; revision 2 = firmware with the video unit (image video2); own service name, so the driver without video stays as it is for the older images\n%Dev% = F6GFX, ACPI\\VEN_QCOM&DEV_8635&REV_0002' if VIDEO else '; QCOM8635 since image panel6 (Vulkan and OpenCL want the maker QCOM), F6WA000C up to panel5\n%Dev% = F6GFX, ACPI\\QCOM8635\n%Dev% = F6GFX, ACPI\\F6WA000C').replace('AddService = f6gfx,', 'AddService = f6gfx%s,' % ('v' if VIDEO else 's')).replace('First stage: 3D core, no screens, no video', '3D core, screen' + (', video' if VIDEO else ', video through the driver f6vid')) if SCREEN else t
open(OUT + (r'\f6gfxv.inf' if VIDEO else r'\f6gfxs.inf' if SCREEN else r'\f6gfx.inf'), 'w', newline='\r\n').write(SCR(r'''; Graphics chip of the Poco F6 (Adreno 735): Qualcomm's X1-45 driver, adapted (drivers\f6gfx\make_pkg.py). First stage: 3D core, no screens, no video
[Version]
Signature   = "$Windows NT$"
Class       = Display
ClassGUID   = {4d36e968-e325-11ce-bfc1-08002be10318}
Provider    = %F6%
DriverVer   = 02/28/2026,31.0.148.@REV@
CatalogFile = f6gfx.cat
PnpLockDown = 1

[DestinationDirs]
F6GFX.Files = 13
F6GFX.Wow   = 10, SysWow64
F6GFX.Chpe  = 10, SyChpe32

[SourceDisksNames]
0 = %F6%

[SourceDisksFiles]
f6gfx.sys      = 0
f6gfx_base.bin = 0
f6gfx_ext.bin  = 0
f6gfx_gmu.bin  = 0
f6gfx_sqe.fw   = 0
f6gfx_zap.mbn  = 0
@UMDISK@

[Manufacturer]
%F6% = F6, NTARM64.10.0...16299

[F6.NTARM64.10.0...16299]
%Dev% = F6GFX, ACPI\F6WA000B

[F6GFX.NT]
FeatureScore = D1
CopyFiles    = F6GFX.Files, F6GFX.Wow, F6GFX.Chpe
AddReg       = F6GFX.Reg@MFTREG@

[F6GFX.Files]
f6gfx.sys
f6gfx_base.bin
f6gfx_ext.bin
f6gfx_gmu.bin
f6gfx_sqe.fw
f6gfx_zap.mbn
@UMCOPY@

[F6GFX.Wow]
@WOWCOPY@

[F6GFX.Chpe]
@CHPECOPY@

[F6GFX.Reg]
HKR,, VgaCompatible,     %REG_DWORD%, 0
HKR,, HwQueuedRenderPacketGroupLimitPerNode, %REG_BINARY%, 00,00,00,04
HKR,, InstalledDisplayDrivers, %REG_MULTI_SZ%, qcdx11arm64xum, qcdx11arm64xum, qcdx11arm64xum, qcdx12arm64xum
HKR,, UserModeDriverName, %REG_MULTI_SZ%, <>, %13%\@D11@, %13%\@D11@, %13%\qcdx12arm64xum.dll
HKR,, GpuStatisticsDriverName, %REG_SZ%, %13%\qcdxsdarm64x.dll
HKR,, UserModeDriverNameWow, %REG_MULTI_SZ%, <>, @D11W@, @D11W@, qcdx12x86um.dll
HKR,, GpuStatisticsDriverNameWow, %REG_SZ%, qcdxsdx86.dll
HKR,, VulkanDriverName, %REG_SZ%, %13%\qcvk_icd_arm64x.json
HKR,, OpenCLDriverName, %REG_SZ%, %13%\OpenCL_adreno.dll
; the boot screen belongs to the basic display device (PIC0): Windows must not take the graphics chip for its owner (Microsoft's spelling). Goes away with the screen part
HKLM, SYSTEM\CurrentControlSet\Control\GraphicsDrivers, DisableAutoAcpiPostDeivce, %REG_DWORD%, 1
HKR,, AcpiBaseBootCount, %REG_DWORD%, 0
HKR,, AcpiBaseFile,      %REG_SZ%, f6gfx_base.bin
HKR,, AcpiExtFile,       %REG_SZ%, %13%\f6gfx_ext.bin
HKR,, GmuFwFile,         %REG_SZ%, f6gfx_gmu.bin
HKR,, CpUcodeFile,       %REG_SZ%, f6gfx_sqe.fw
@MFT@
[F6GFX.NT.Services]
AddService = f6gfx, 0x00000002, F6GFX.Service

[F6GFX.Service]
DisplayName   = %Dev%
ServiceType   = 1
StartType     = 3
ErrorControl  = 0
ServiceBinary = %13%\f6gfx.sys

[Strings]
F6  = "F6 WoA"
Dev = "Adreno 735 (Poco F6)"
REG_SZ     = 0x00000000
REG_BINARY = 0x00000001
REG_DWORD  = 0x00010001
REG_MULTI_SZ = 0x00010000
REG_EXPAND_SZ = 0x00020000
QC_ENCODE_H264 = "QCOM Hardware Encoder - H264"
QC_ENCODE_HEVC = "QCOM Hardware Encoder - HEVC"
'''.replace(NOPOST if SCREEN else '\0', '').replace('@UMDISK@', '\n'.join(x + ' = 0' for x in UM + [y for p in WOW for y in p] + ONCE)).replace('@D11@', D11).replace('@D11W@', D11W).replace('@UMCOPY@', '\n'.join(UM)).replace('@WOWCOPY@', '\n'.join(a + ',,,0x00004000' for a, b in WOW) + WOWV + LW).replace('@MFT@', MFT).replace('@MFTREG@', ', F6GFX.Mft' if VIDEO else '').replace('@CHPECOPY@', '\n'.join(a + ', ' + b for a, b in WOW) + LC).replace('@REV@', str(REV))))
print('ok')
