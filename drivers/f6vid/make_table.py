r"""Power table of the video unit for the power driver (f6pep), handed in at runtime by f6vid.   make_table.py <out table.h> <out table.bin>
Order as in msm_video.ko and Linux (iris_vpu_power_on_controller / _hw): supply, outer switch, inner switch, reset of the bus side, clocks.
Component 0: F0 = switched on, F1 = off. Set 0: inner switch in the hands of the unit (0) or ours (1). Set 1: speed 0-4 (533, 444, 366, 338, 240 MHz), 5 = clocks off.
Supply levels per speed as in Qualcomm's table (part G3MD of the graphics package); the bus shares are ours: enough for 4K at 60 at the top."""
import struct, sys

def aeob(x):
    if isinstance(x, list): t, d = 3, b''.join(map(aeob, x))
    elif isinstance(x, str): t, d = 1, x.encode() + b'\0'
    else: t, d = 0, struct.pack('<Q', x)
    return struct.pack('<HH', t, len(d)) + d.ljust(4, b'\0')

clock = lambda n, *v: ['CLOCK', [n, *v]]
switch = lambda n, v: ['FOOTSWITCH', [n, v]]
rail = lambda v: ['NPARESOURCE', [1, '/arc/client/rail_mmcx', v]]
bus = lambda m, s, peak, average: ['BUSARB', [3, 'ICBID_MASTER_' + m, 'ICBID_SLAVE_' + s, peak, average]]
OUT, IN, AXI = 'video_cc_mvs0c_gdsc', 'video_cc_mvs0_gdsc', 'gcc_video_axi0_clk'
BASE = ['gcc_video_xo_clk', 'gcc_video_ahb_clk', 'video_cc_xo_clk']; CORE = ['video_cc_mvs0c_clk', 'video_cc_mvs0_clk']
on = [rail(0x40)] + [clock(c, 1) for c in BASE] + [switch(OUT, 1), switch(IN, 1), clock(AXI, 14), ['DELAY', [2]], clock(AXI, 15), clock(AXI, 1), clock('video_cc_ahb_clk', 1)]
off = [clock('video_cc_ahb_clk', 2), clock(AXI, 2), switch(IN, 2), switch(OUT, 2)] + [clock(c, 2) for c in BASE[::-1]] + [rail(0)]
SPEED = [(533333333, 0x180, 300000000, 15000000000), (444000000, 0x100, 300000000, 12000000000), (366000000, 0xC0, 150000000, 9000000000), (338000000, 0x80, 150000000, 7000000000), (240000000, 0x40, 75000000, 4000000000)]
sp = [['PSTATE', i, rail(l)] + [bus('APPSS_PROC', 'VENUS_CFG', c, 0), bus('VIDEO_P0', 'EBI1', b, b // 2)] + [clock(n, 3, hz, 3) for n in CORE] + [clock(n, 1) for n in CORE] for i, (hz, l, c, b) in enumerate(SPEED)]
sp += [['PSTATE', 5] + [clock(n, 2) for n in CORE[::-1]] + [bus('VIDEO_P0', 'EBI1', 0, 0), bus('APPSS_PROC', 'VENUS_CFG', 0, 0), rail(0)]]
t = aeob(['DEVICE', '\\_SB.VID0', ['COMPONENT', 0, ['FSTATE', 0] + on, ['FSTATE', 1] + off,
      ['PSTATE_SET', 0, 0, ['PSTATE', 0, switch(IN, 3)], ['PSTATE', 1, switch(IN, 4)], ['PREPARE_PSTATE', 1], ['ABANDON_PSTATE', 1]],
      ['PSTATE_SET', 1, 0] + sp + [['PREPARE_PSTATE', 5], ['ABANDON_PSTATE', 5]]]])
open(sys.argv[2], 'wb').write(b'AeoB' + struct.pack('<II', 12 + len(t), 1) + t)
b = b'AeoB' + struct.pack('<II', 12 + len(t), 1) + t; b += bytes(-len(b) % 8)
open(sys.argv[1], 'w', newline='\n').write('/* made by make_table.py */\n#pragma once\n#define SPEED_OFF %du\nstatic const ULONG speed_hz[SPEED_OFF] = {%s};\nstatic const ULONG64 power_table[] = {\n%s};\n#define POWER_TABLE_BYTES %du\n' % (len(SPEED), ', '.join(str(s[0]) for s in SPEED), ''.join('    0x%016xull,\n' % v for v in struct.unpack('<%dQ' % (len(b) // 8), b)), 12 + len(t)))
print(12 + len(t), 'bytes')