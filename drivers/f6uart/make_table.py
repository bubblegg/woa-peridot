"""F6UART.bin: Qualcomm's power table of the serial ports (BSRC_UART_4Wire_1.bin from qcuart8380) with one setting changed for \\_SB.UR11, the Bluetooth port:
receiving pin 43 pull-up instead of pull-down, in F0 and F1. While the chip starts, it does not drive this line; pulled down, the port reads that as a
byte 00. If the byte comes after the driver has emptied its buffer, the driver takes it for the first answer, all answers shift by one and the sleep
protocol is never set up (hang at the first wake-up). The Linux device trees with this chip (sc7280 + WCN6750, qup_uart7_rx) use the pull-up for the same reason.
usage: python -I make_table.py <original> <F6UART.bin>"""
import hashlib, struct, sys

ORIGINAL = '4D60DFC47A082DD4630F181BCAF1D0EE714D3C62D2C78A04C8EE326DF7CB2C19'
b = bytearray(open(sys.argv[1], 'rb').read())
if hashlib.sha256(b).hexdigest().upper() != ORIGINAL: sys.exit('not the known original')


def items(p, e):
    while p < e:
        t, n = struct.unpack_from('<HH', b, p)
        yield t, p + 4, n
        p += 4 + max(n, 4)


def num(p, n): return int.from_bytes(b[p:p + n], 'little')


hits = []
def walk(p, e, dev, state):
    l = list(items(p, e))
    if l and l[0][0] == 1:
        head = bytes(b[l[0][1]:l[0][1] + l[0][2]]).rstrip(b'\0').decode()
        if head == 'DEVICE': dev = bytes(b[l[1][1]:l[1][1] + l[1][2]]).rstrip(b'\0').decode()
        if head == 'FSTATE': state = num(*l[1][1:])
        if head == 'TLMMGPIO' and dev == '\\_SB.UR11':
            a = list(items(l[1][1], l[1][1] + l[1][2]))
            if num(*a[0][1:]) == 43: hits.append((state, a[4][1], [num(*x[1:]) for x in a]))
    for t, q, n in l:
        if t == 3: walk(q, q + n, dev, state)


walk(12, len(b), None, None)
if [(s, v) for s, _, v in hits] != [(0, [43, 1, 1, 0, 1, 0]), (1, [43, 0, 0, 0, 1, 0])]: sys.exit('unexpected entries: %r' % hits)
for _, p, _ in hits: b[p] = 3
open(sys.argv[2], 'wb').write(b)
print('changed bytes at', [hex(p) for _, p, _ in hits])
