r"""Power table of the sound device for the power driver (f6pep), handed in at the start by f6snd.   make_table.py <out power_table.h>
The microphone chip WCD937x runs on LDO7_B, 1.8 V (device tree: wcd937x-codec, cdc-vdd-buck, cdc-vdd-rxtx and cdc-vddpx, all regulator-pmxr2230-l7), always on while the sound part is there. Without a vote
of its own it only had power as long as the Bluetooth driver held the same supply. Form and numbers as in drivers\f6bt\make_bin.py (1 = LDO, mode 7 = full power).
The bias of the microphones comes from the 3.3 V converter BOB1, which also feeds the touch and storage supplies and is never off; the power driver has no vote for converters of this kind."""
import struct, sys


def aeob(x):
    if isinstance(x, list): t, d = 3, b''.join(map(aeob, x))
    elif isinstance(x, str): t, d = 1, x.encode() + b'\0'
    else: t, d = 0, struct.pack('<Q', x)
    return struct.pack('<HH', t, len(d)) + d.ljust(4, b'\0')


vote = lambda uv, on, mode: ['PMICVREGVOTE', ['PPP_RESOURCE_ID_LDO7_B', 1, uv, on, mode, 0]]
t = aeob(['DEVICE', '\\_SB.SND0', ['COMPONENT', 0, ['FSTATE', 0]], ['DSTATE', 0, vote(1800000, 1, 7)], ['DSTATE', 3, vote(0, 0, 4)]])
b = b'AeoB' + struct.pack('<II', 12 + len(t), 1) + t; n = len(b); b += bytes(-n % 8)
open(sys.argv[1], 'w', newline='\n').write('/* made by make_table.py */\n#pragma once\nstatic const unsigned long long power_table[] = {\n%s};\n#define POWER_TABLE_BYTES %du\n' % (''.join('    0x%016xull,\n' % v for v in struct.unpack('<%dQ' % (len(b) // 8), b)), n))
print(n, 'bytes')
