r"""Poco F6: makes light.bin for the light sensor (drivers\f6sns\light) out of the owner's own Android files.
usage: make_light.py <vendor.xiaomi.sensor.citsensorservice.aidl> <folder etc/sensors/config> <folder persist/sensors> <light.bin>

The sensor sits under the screen and also sees the screen's own light. How much the sensor sees of every place around it (the weights) is in Android's program; the formula for lux and this phone's own
calibration from the factory are in its settings. They are only taken from the backup here. Set 0 is for the screens n16t 36 0f 0b and 42 0a 0c, set 1 for 42 02 0a, as Android's program chooses them."""
import json, math, os, struct, sys

CELL = 5
# area: places of the weights (outer, middle, inner) relative to the list that find_list() looks for
# win: white at full brightness under Windows, as a part of Android's table (visible, infrared). Set 0 measured on a phone with 36 0f 0b; for 42 02 0a Android's own table already fits Windows' picture
SETS = [dict(json='lightSensorConfig.json', cali='lightSensorCali.json', area=(-0x18BC8, -0x18B58, -0x188B8), win=(0.972, 0.860)),
        dict(json='lightSensorConfigSec.json', cali='lightSensorCaliSec.json', area=(-0x48728, -0x486B8, -0x48418), win=(1.0, 1.0))]


def find_list(b, top):
    """a list that only this program has: brightness 2167, one switch, twelve times 255 ^ exponent"""
    p = struct.pack('<2d', 2167.0, 1.0); r = []; i = b.find(p)
    while i >= 0:
        v = struct.unpack_from('<14d', b, i) if i + 112 <= len(b) else ()
        if v and all(abs(x / 255 ** top - 1) < 1e-9 for x in v[2:]): r.append(i)
        i = b.find(p, i + 8)
    if len(r) != 1: raise ValueError('the weights are not where they should be')
    return r[0]


def doubles(b, at, n):
    if at < 0 or at + 8 * n > len(b): raise ValueError('file too short')
    v = struct.unpack_from(f'<{n}d', b, at)
    if not all(math.isfinite(x) and 0 < x < 1.5 for x in v): raise ValueError('these are not the weights')
    return v


def area(cw, lists):
    """the weight of every cell of 5 x 5 pixels: fine in the middle, coarse outside, as Android's program builds it"""
    r = [int(x) for x in cw['Radius'].split(',')]; cx, cy = (int(x) for x in cw['Center'].split(','))
    if r != [20, 20, 20, 20, 50, 50, 50, 50, 75, 50, 75, 75, 5, 10, 25]: raise ValueError('another area around the sensor')
    left, top, cols, rows = -75, -50, 30, 25; w = [0.0] * (cols * rows)

    def ring(size, l, out, hole):
        i = 0
        for y in range(out[1], out[3], size):
            for x in range(out[0], out[2], size):
                if hole and hole[0] <= x < hole[2] and hole[1] <= y < hole[3]: continue
                for q in range(0, size, CELL):
                    for p in range(0, size, CELL): w[(y + q - top) // CELL * cols + (x + p - left) // CELL] = l[i] / (size / CELL) ** 2
                i += 1
        if i != len(l): raise ValueError('another number of weights')
    mid, inner = (-50, -50, 50, 50), (-20, -20, 20, 20)
    ring(25, lists[0], (left, top, 75, 75), mid); ring(10, lists[1], mid, inner); ring(5, lists[2], inner, None); s = sum(w)
    return (cx + left + 1, cy + top + 1, cols, rows, CELL), [x / s for x in w]


def rows_of(d): return [tuple(float(x) for x in r.split(',')) for r in d['data_w']]


def one_set(b, s, config, persist):
    als = json.load(open(os.path.join(config, s['json']), encoding='utf-8'))['Als']; coef = [float(x) for x in als['channel_coef']['coef_data'].split(',')]
    at = find_list(b, float(als['cwbInfo']['PowPara'].split(',')[1])); head, w = area(als['cwbInfo'], [doubles(b, at + d, n) for d, n in zip(s['area'], (14, 84, 64))])
    ori = rows_of(als['panel_Info_cali_ori']); scale, cali, own = 1.0, ori, False
    if len(coef) != 7 or ori[-1][0] != 2167 or not all(1000 < x < 1e6 for x in ori[-1][1:]): raise ValueError('another calculation')
    try:
        c = json.load(open(os.path.join(persist, s['cali']), encoding='utf-8'))['Als']; x = float(c['channel_scale']['scale_data']); t = rows_of(c['panel_Info_cali'])
        if 0.2 < x < 5 and t[-1][0] == 2167 and all(0.2 < a / o < 5 for a, o in zip(t[-1][1:], ori[-1][1:])): scale, cali, own = x, t, True
    except (OSError, KeyError, ValueError, IndexError): pass      # the phone has one screen, so only one of the two files exists
    return struct.pack('<5iI', *head, own) + struct.pack('<10d', *(a * k for a, k in zip(cali[-1][1:], s['win'])), scale, *coef) + struct.pack(f'<{len(w)}f', *w), own


def make(service, config, persist):
    b = open(service, 'rb').read()
    if b[:4] != b'\x7fELF': raise ValueError('not the program that was expected')
    r = [one_set(b, s, config, persist) for s in SETS]; body = b''.join(x for x, _ in r)
    return struct.pack('<4sIII', b'F6LT', 2, 16 + len(body), 0) + body, [o for _, o in r]


if __name__ == '__main__':
    if len(sys.argv) != 5: sys.exit(__doc__)
    data, own = make(*sys.argv[1:4]); open(sys.argv[4], 'wb').write(data); print(f'light.bin: {len(data)} bytes, calibration of this phone: ' + ('set ' + ' and '.join(str(i) for i, o in enumerate(own) if o) if any(own) else 'none'))