"""Poco F6: writes drivers/f6pmgl/therm_100k.h, the resistances of the board's heat sensors at -40 ... 127 C, from Android's own qcom-vadc-common.ko (adcmap7_100k).
usage: make_therm.py <qcom-vadc-common.ko> <out therm_100k.h>"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kodata import Ko
d = Ko(sys.argv[1]).data('adcmap7_100k'); t = [struct.unpack_from('<Ii', d, i) for i in range(0, len(d), 8)]
if [y for _, y in t] != [-40960 + 1024 * i for i in range(168)]: sys.exit('STOP: not one entry per degree')
if any(a[0] <= b[0] for a, b in zip(t, t[1:])): sys.exit('STOP: not falling')
r = [str(x) for x, _ in t]
open(sys.argv[2], 'w', newline='\r\n').write('/* made by tools/make_therm.py: Ohm at -40, -39 ... 127 C, adcmap7_100k of the phone\'s qcom-vadc-common.ko */\nstatic const LONG therm_100k[] = {\n'
    + ''.join('    ' + ', '.join(r[i:i + 14]) + ',\n' for i in range(0, 168, 14)) + '};\n')
