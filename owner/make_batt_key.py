"""Poco F6: writes drivers/f6pmgl/batt_key.h, the keys for checking the answers of the battery (f6pmgl.c, check_battery) and of the charger (check_supply), from the phone's own
Android program vendor/bin/batterysecret. It is made from the user's own backup, so it is not part of the source: do not publish the file.
usage: make_batt_key.py <super.img> <out batt_key.h>"""
import hashlib
import os
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
with tempfile.TemporaryDirectory() as t:
    subprocess.run([sys.executable, '-I', os.path.join(here, 'super_files.py'), sys.argv[1], 'vendor_a', '^/bin/batterysecret$', t], check=True, stdout=subprocess.DEVNULL)
    d = open(os.path.join(t, 'batterysecret'), 'rb').read()
# two keys in its .data; the program takes the second one on "peridot". Tried on the phone 2026-12-24: 3 of 3 right answers
if len(d) != 37392: sys.exit('STOP: not the known batterysecret')
k = d[0x84B8:0x84D8]
# the charger's: ten question numbers of 16 bytes, one key of 32 bytes for each
seed, key = d[0x84D8:0x8578], d[0x8578:0x86B8]
if d[0x86B8:0x86C8].hex() != '01000000050000000200000005000000': sys.exit('STOP: the step table does not follow the keys')
row = lambda b: ', '.join('0x%02X' % x for x in b)
rows = lambda b, n: ',\n    '.join('{ %s }' % row(b[i:i + n]) for i in range(0, len(b), n))
open(sys.argv[2], 'w', newline='\n').write(
    '/* made by owner/make_batt_key.py from the phone\'s own backup; not to be published */\n'
    'static const UCHAR batt_key[32] = { %s };\nstatic const UCHAR pd_seed[10][16] = {\n    %s };\nstatic const UCHAR pd_key[10][32] = {\n    %s };\n'
    % (row(k), rows(seed, 16), rows(key, 32)))
print('batt_key.h written, program', hashlib.sha256(d).hexdigest()[:16])
