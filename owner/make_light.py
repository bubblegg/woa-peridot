r"""Poco F6: makes light.bin for the light sensor (drivers\f6sns\light): this phone's own calibration from the factory, out of the owner's backup.
usage: make_light.py <folder etc/sensors/config> <folder persist/sensors> <light.bin>

The factory measured how much of its own screen's light each phone's sensor sees, and how sensitive it is. Without that (a changed Android, an emptied partition) the usual values of this model are taken:
the light sensor then still works, only a little less exactly. Set 0 is for the screens n16t 36 0f 0b and 42 0a 0c, set 1 for 42 02 0a, as in Android."""
import json, os, struct, sys

LUX = (1.297, 0, 75.131, 1.25, -0.312, 62.477, 0.728)      # from the sensor's two numbers to lux, the same for every phone
# white: a white screen at full brightness as the sensor of a usual phone sees it (visible, infrared)
# win: Windows' white as a part of Android's. Set 0 measured on a phone with 36 0f 0b; for 42 02 0a Android's own numbers already fit Windows' picture
SETS = [dict(json='lightSensorConfig.json', cali='lightSensorCali.json', white=(113500.0, 16600.0), win=(0.972, 0.860)),
        dict(json='lightSensorConfigSec.json', cali='lightSensorCaliSec.json', white=(96300.0, 11500.0), win=(1.0, 1.0))]


def read(folder, name):
    try: return json.load(open(os.path.join(folder, name), encoding='utf-8'))['Als']
    except (OSError, KeyError, ValueError, TypeError): return None


def full(table):
    """the row for full brightness"""
    r = [float(x) for x in table['data_w'][-1].split(',')]
    if len(r) != 3 or r[0] != 2167 or not all(10000 < x * f < 1000000 for x, f in zip(r[1:], (1, 8))): raise ValueError('another table')
    return r[1:]


def one_set(s, config, persist):
    white, lux, scale, own = s['white'], LUX, 1.0, False; c = read(config, s['json']); p = read(persist, s['cali'])
    try:
        v = [float(x) for x in c['channel_coef']['coef_data'].split(',')]
        if len(v) == 7 and all(a == b or 0.2 < a / b < 5 for a, b in zip(v, LUX)): lux = v
    except (KeyError, ValueError, TypeError, AttributeError, ZeroDivisionError): pass
    try: white = full(c['panel_Info_cali_ori'])
    except (KeyError, ValueError, TypeError, AttributeError, IndexError): pass
    try:
        x = float(p['channel_scale']['scale_data']); w = full(p['panel_Info_cali'])
        if 0.2 < x < 5 and all(0.2 < a / b < 5 for a, b in zip(w, white)): white, scale, own = w, x, True
    except (KeyError, ValueError, TypeError, AttributeError, IndexError): pass      # the phone has one screen, so only one of the two files exists
    return struct.pack('<2I10d', own, 0, *(a * k for a, k in zip(white, s['win'])), scale, *lux), own


def make(config, persist):
    r = [one_set(s, config, persist) for s in SETS]; body = b''.join(x for x, _ in r)
    return struct.pack('<4sIII', b'F6LT', 3, 16 + len(body), 0) + body, [o for _, o in r]


if __name__ == '__main__':
    if len(sys.argv) != 4: sys.exit(__doc__)
    data, own = make(*sys.argv[1:3]); open(sys.argv[3], 'wb').write(data); print('light sensor: ' + ("this phone's own calibration, set " + ' and '.join(str(i) for i, o in enumerate(own) if o) if any(own) else 'no calibration in this backup, taking the usual values of this model'))