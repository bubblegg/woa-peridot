"""F6BT.bin: the power table the Bluetooth driver (qcbtfmuart_hsp7280) hands to the power driver (f6pep) for \\_SB.BTH0. Form as in Qualcomm's
BSRC_BT.bin (component 0 with an empty F-state, supplies in the D-states); names and lowest voltages from this phone's device tree (node bt_wcn6750:
supplies as listed below). Kind 2 = SMPS (mode 6 automatic), 1 = LDO (mode 7 high power). Numbers are 8 bytes wide as in the original.
usage: python -I make_bin.py <F6BT.bin>"""
import struct, sys

# Tried 2026-12-25 and left out: LDO18_B 2800000 + LDO4_E 1776000 (antenna switch in the radio firmware's table). Both were really on, reception did not change.
SUPPLY = [('SMPS3_E', 2, 1600000), ('LDO7_B', 1, 1800000), ('SMPS1_B', 2, 1856000), ('SMPS3_B', 2, 968000), ('SMPS2_B', 2, 1256000)]


def aeob(x):
    if isinstance(x, list): t, d = 3, b''.join(map(aeob, x))
    elif isinstance(x, str): t, d = 1, x.encode() + b'\0'
    else: t, d = 0, struct.pack('<Q', x)
    return struct.pack('<HH', t, len(d)) + d.ljust(4, b'\0')


on = lambda n, k, uv: ['PMICVREGVOTE', ['PPP_RESOURCE_ID_' + n, k, uv, 1, 6 if k == 2 else 7, 0]]
off = lambda n, k, uv: ['PMICVREGVOTE', ['PPP_RESOURCE_ID_' + n, k, 0, 0, 4, 0]]
t = aeob(['DEVICE', '\\_SB.BTH0', ['COMPONENT', 0, ['FSTATE', 0]], ['DSTATE', 0] + [on(*s) for s in SUPPLY], ['DSTATE', 3] + [off(*s) for s in SUPPLY[::-1]]])
open(sys.argv[1], 'wb').write(b'AeoB' + struct.pack('<II', 12 + len(t), 1) + t)
