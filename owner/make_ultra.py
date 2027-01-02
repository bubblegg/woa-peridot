r"""Poco F6: the ultrasound path of the proximity sensor out of the phone's own Android, as one file for the sound driver f6snd.
usage: make_ultra.py <Fluence_acdb_cal.acdb> <out file>
The calibration file holds the graphs of the audio processor (which module is joined to which) and the settings of each module. Everything is found by its number, not by
its place in the file, so that other versions of Android work as well. Layout of the out file: drivers\f6snd\snd_core.h (ultra_ok)."""
import struct, sys

SEND, HEAR, MIC = 0xB000019A, 0xB000013F, 0xB0000140          # Xiaomi's sub graphs: send, listen, microphone
RX, TX = 0x870010A8, 0x870010A9                               # the two modules of the makers of the detection (capi_elus_rx.so, capi_elus_tx.so)
SENDER, LISTENER, SPLIT_OUT, SPLIT_MIC, JOIN, LINE, CONV = 0x496E, 0x45CC, 0x4B39, 0x4844, 0x4843, 0x4845, 0x40CA
PARTS = (0x08001001, 0x08001000, 0x08001002, 0x08001003, 0x08001004, 0x08001061)          # graph, containers, modules, their inputs and outputs, links, control links
SETTINGS = [(SENDER, p) for p in (0x0800122E, 0x0800122F, 0x08001230, 0x08001233, 0x08001026)] + [(LISTENER, p) for p in (0x0800122E, 0x08001230, 0x08001231, 0x08001233, 0x08001026)]

if len(sys.argv) != 3: sys.exit(__doc__)
a = open(sys.argv[1], 'rb').read(); w = lambda o: struct.unpack_from('<I', a, o)[0]; W = lambda *v: struct.pack(f'<{len(v)}I', *v)
sec, o = {}, 12
while o + 8 <= len(a): n = w(o + 4); sec[a[o:o + 4].decode('latin1')] = (o + 8, min(n, len(a) - o - 8)); o += 8 + n
missing = [n for n in ('POOL', 'CDLU', 'CDDE', 'CDDO') if n not in sec]
if missing: sys.exit(f'STOP: not a calibration file of the kind known here ({", ".join(missing)} missing)')
P, pn = sec['POOL']


def graph_at(o):
    """one sub graph's definition: number, size, list of properties, then parameters {number: (entries, words)}; None = it is something else here"""
    size = w(o + 4)
    if not 64 < size < 8192 or o + 8 + size > P + pn: return None
    q = o + 8; q += 4 + w(q)
    if q + 4 > o + 8 + size: return None
    stop = q + 4 + w(q); q += 4; r = {}
    if stop > o + 8 + size: return None
    while q + 12 <= stop:
        iid, pid, k = w(q), w(q + 4), w(q + 8)
        if iid == 0: q += 4; continue                         # filler
        if iid != 1 or pid >> 16 != 0x0800 or k < 4 or k % 4 or q + 12 + k > stop: return None
        v = struct.unpack_from(f'<{k // 4}I', a, q + 12); r[pid] = (v[0], v[1:]); q += 12 + k
    return r if all(p in r for p in PARTS[:4]) else None


def graph(number):
    found, o, key = [], a.find(W(number), P), W(number)
    while 0 <= o < P + pn - 8:
        r = graph_at(o)
        if r and r not in found: found.append(r)
        o = a.find(key, o + 1)
    if len(found) != 1: sys.exit(f'STOP: ultrasound graph {number:X}: {len(found)} definitions, 1 expected')
    return found[0]


def settings():
    """lists (count, module, parameter, module, ...) in CDDE, the places of the values in CDDO; CDLU says which belong together"""
    (L, ln), (E, en), (O, on), got = sec['CDLU'], sec['CDDE'], sec['CDDO'], {}
    for i in range(L, L + ln - 8, 4):
        e, d = w(i), w(i + 4)
        if e + 12 > en or d + 12 > on: continue
        c = w(E + e)
        if not 2 <= c <= 200 or w(O + d) != c or e + 4 + 8 * c > en or d + 4 + 4 * c > on: continue
        for j in range(c):
            k = (w(E + e + 4 + 8 * j), w(E + e + 8 + 8 * j)); q = w(O + d + 4 + 4 * j)
            if k in SETTINGS and q + 4 <= pn and w(P + q) <= 256: got.setdefault(k, set()).add(a[P + q + 4:P + q + 4 + w(P + q)])
    bad = [f'{m:X}/{p:X}: {len(got.get((m, p), ()))}' for m, p in SETTINGS if len(got.get((m, p), ())) != 1]
    if bad: sys.exit('STOP: ultrasound settings not clear: ' + ', '.join(bad))
    return {k: next(iter(v)) for k, v in got.items()}


fill = lambda b, n: b + bytes(-len(b) % n)
def param(iid, pid, b, whole=True): return W(iid, pid, len(fill(b, 8)) if whole else len(b), 0) + fill(b, 8)
def opened(number): r = graph(number); return b''.join(param(1, p, W(r[p][0], *r[p][1])) for p in PARTS if p in r)
def link(*v): return param(1, 0x08001004, W(1, *v))
def name(mid, file, tag): return fill(W(0x00030002, 2, mid, len(tag) << 16 | len(file), 0) + (file + tag).encode(), 4)


s = settings(); OPEN, SET, LOAD, UNLOAD = range(4)
rec = [(LOAD, fill(W(2, 2, 1) + name(RX, 'capi_elus_rx.so', 'capi_elus_rx') + name(TX, 'capi_elus_tx.so', 'capi_elus_tx'), 8)), (UNLOAD, W(2, 2, RX, TX)),
       (OPEN, opened(SEND)), (OPEN, opened(HEAR)), (OPEN, opened(MIC)), (OPEN, link(SPLIT_MIC, 1, JOIN, 2)), (OPEN, link(SPLIT_OUT, 3, LISTENER, 4)),
       (OPEN, param(1, 0x08001061, W(1, SENDER, 0x80000000, LISTENER, 0x80000000, 2, 0x08001062, 8, 1, 0x08001232, 0x0800136F, 4, 1))),
       (SET, param(LINE, 0x08001063, W(1, 5, 16))), (SET, param(LINE, 0x08001017, W(96000, 0x10010, 1))), (SET, param(LINE, 0x08001018, W(1))),
       (SET, param(LINE, 0x0800108A, W(0x300001))), (SET, param(LINE, 0x08001176, W(0))), (SET, param(CONV, 0x08001024, W(96000, 0x10010, 1)))]
rec += [(SET, param(*k, s[k], False)) for k in SETTINGS]
b = b'F6US' + W(1, SEND, HEAR, MIC, LISTENER, SPLIT_OUT, 1, len(rec)) + b''.join(W(k, len(d)) + d for k, d in rec)
if max(len(d) for _, d in rec) > 2008: sys.exit('STOP: an ultrasound graph is too large')
open(sys.argv[2], 'wb').write(b); print(f'ultrasound path: {len(rec)} parts, {len(b)} bytes')
