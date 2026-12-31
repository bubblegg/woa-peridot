"""F6WPSS.bin: the table of power requests that qcsubsys7280 hands to the power driver (f6pep) for \\_SB.WPSS. Empty on purpose:
the requests are for the time while the processor starts (the driver withdraws them afterwards, state REQUEST_F1), and on the F6 the
firmware has started it already. Form: 'AeoB', length of the whole table, number of entries.
usage: python -I make_bin.py <F6WPSS.bin>"""
import struct, sys

open(sys.argv[1], 'wb').write(b'AeoB' + struct.pack('<II', 12, 0))
