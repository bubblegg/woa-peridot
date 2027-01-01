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
    for part in 'vendor_a', 'odm_a':      # changed systems can have it in another place
        r = subprocess.run([sys.executable, '-I', os.path.join(here, 'super_files.py'), sys.argv[1], part, '/batterysecret$', t], capture_output=True, text=True, encoding='utf-8', errors='replace')
        if os.path.exists(os.path.join(t, 'batterysecret')): break
    else: sys.exit('STOP: the battery program batterysecret is not in this system. ' + r.stderr.strip()[-600:])
    d = open(os.path.join(t, 'batterysecret'), 'rb').read()
# two keys in its .data; the program takes the second one on "peridot". Tried on the phone 2026-12-24: 3 of 3 right answers
# the keys lie right in front of the table of steps, in every build of the program
steps = bytes.fromhex('01000000050000000200000005000000'); e = d.find(steps)
if e < 0x220 or d.find(steps, e + 1) >= 0 or any(len(set(d[q:q + 32])) < 12 for q in range(e - 0x200, e, 32)): sys.exit('STOP: this batterysecret is not known, its keys were not found')
k = d[e - 0x200:e - 0x1E0]
# the charger's: ten question numbers of 16 bytes, one key of 32 bytes for each
seed, key = d[e - 0x1E0:e - 0x140], d[e - 0x140:e]
row = lambda b: ', '.join('0x%02X' % x for x in b)
rows = lambda b, n: ',\n    '.join('{ %s }' % row(b[i:i + n]) for i in range(0, len(b), n))
open(sys.argv[2], 'w', newline='\n').write(
    '/* made by owner/make_batt_key.py from the phone\'s own backup; not to be published */\n'
    'static const UCHAR batt_key[32] = { %s };\nstatic const UCHAR pd_seed[10][16] = {\n    %s };\nstatic const UCHAR pd_key[10][32] = {\n    %s };\n'
    % (row(k), rows(seed, 16), rows(key, 32)))
print('batt_key.h written, program', hashlib.sha256(d).hexdigest()[:16])
