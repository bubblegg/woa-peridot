r"""Poco F6: takes everything that belongs to the phone's owner or to its makers out of the owner's OWN backup: firmware, calibration, keys. None of it is part of the sources, none of it may be passed on.
usage: owner_files.py <backup folder> <out folder> [--board bd_n16tgl.elf]
  backup folder: super.img (Android's system partitions, still the original ones), modem_a.img, bluetooth_a.img, dsp_a.img, persist.img
  out folder:    gpu, video, audio, bt, wifi, keys, light, sensor_files (the last one goes to the phone, see setup\machine_setup.ps1 -Sensors)
The backup is only read. The Wi-Fi address is only checked here, never shown; build\kit.py takes it from persist.img itself."""
import os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

here = os.path.dirname(os.path.abspath(__file__)); a = sys.argv[1:]; board = 'bd_n16tgl.elf'   # the global phone; other countries' phones have another one in the same folder
if '--board' in a: k = a.index('--board'); board = a[k + 1]; del a[k:k + 2]
if len(a) != 2: sys.exit(__doc__)
backup, out = a; img = lambda n: os.path.join(backup, n)
need = [n for n in ('super.img', 'modem_a.img', 'bluetooth_a.img', 'dsp_a.img', 'persist.img') if not os.path.exists(img(n))]
if need: sys.exit('STOP: missing in the backup: ' + ', '.join(need))
if os.path.exists(out) and os.listdir(out): sys.exit(f'STOP: {out} is not empty')

LIGHT = 'vendor.xiaomi.sensor.citsensorservice.aidl'      # Android's program for the light sensor: make_light.py takes the numbers of its calculation
OPTIONAL = {LIGHT}      # without it only the light sensor is missing
# (partition of super.img, path there, where to). A path ending in / takes all files directly in it
SUPER = [('vendor_a', '/firmware/gen71100_gmu.bin', 'gpu'), ('vendor_a', '/firmware/gen71100_sqe.fw', 'gpu'), ('odm_a', '/firmware/gen71100_zap.mbn', 'gpu'), ('odm_a', '/firmware/vpu30_2v.mbn', 'video'),
         ('odm_a', '/firmware/aw882xx_acf.bin', 'audio'), ('odm_a', '/bin/hw/' + LIGHT, 'light'), ('odm_a', '/etc/sensors/config/', 'sensor_files/odm/etc/sensors/config'), ('vendor_a', '/etc/sensors/sns_reg_config', 'sensor_files/vendor/etc/sensors'),
         ('vendor_a', '/etc/sensors/config/chre_dynamic_sensors.json', 'sensor_files/vendor/etc/sensors/config')] + \
        [('vendor_a', '/lib/rfsa/adsp/' + n, 'sensor_files/vendor/lib/rfsa/adsp') for n in ('chre_qsh_shim.so', 'nearby.napp_header', 'nearby.so')]
DSP = ['libc++.so.1', 'libc++abi.so.1', 'libeai_lpi.so', 'libsns_device_mode_skel.so', 'libsns_direct_channel_skel.so', 'libsns_dynamic_loader_skel.so', 'libsns_remote_proc_state_skel.so', 'lsm6dso.so',
       'lsm6dso_island.so', 'lsm6dso_normal.so', 'sns_tppe.so']
# what Android's kernel says about the chip; the hub reads it to choose its settings. The same on every phone of this model
SOC = {'hw_platform': 'MTP', 'platform_subtype': 'Unknown', 'platform_subtype_id': '0', 'platform_version': '65536', 'revision': '1.0', 'soc_id': '614'}


def run(tool, *args):
    r = subprocess.run([sys.executable, '-I', os.path.join(here, tool), *args], capture_output=True, text=True, encoding='utf-8', errors='replace')
    if 'Traceback' in r.stderr: raise SystemExit(f'STOP: {os.path.basename(args[0])} in the backup cannot be read ({tool}: {r.stderr.strip().splitlines()[-1][-200:]})')
    if r.returncode or 'FAILED' in r.stdout: raise SystemExit(f'STOP: {tool}: {(r.stderr or r.stdout).strip()[-900:]}')
    return r.stdout


def put(src, folder, name=None):
    d = os.path.join(out, *folder.split('/')); os.makedirs(d, exist_ok=True); shutil.copyfile(src, os.path.join(d, name or os.path.basename(src)))


def from_super(part, t):
    want = [(p, to) for q, p, to in SUPER if q == part]; got = {}
    for k, (p, to) in enumerate(want):   # one folder each: the reader drops the paths
        d = os.path.join(t, part, str(k)); rx = '^' + re.escape(p) + ('[^/]+$' if p.endswith('/') else '$'); s = run('super_files.py', img('super.img'), part, rx, d); n = os.listdir(d)
        if p.endswith('/') and 'NOTE:' in s: raise SystemExit(f'STOP: {s.strip()[-700:]}')      # a folder that is damaged would only look complete
        if not n and not p.endswith('/'):      # changed systems can have it in another place
            for q in dict.fromkeys((part, 'vendor_a', 'odm_a')):
                run('super_files.py', img('super.img'), q, '/' + re.escape(os.path.basename(p)) + '$', d); n = os.listdir(d)
                if n: print(f'{p} was in another place of {q}'); break
        if not n and os.path.basename(p) in OPTIONAL: continue
        if not n: raise SystemExit(f'STOP: {p} is not in the Android system of this backup, also not in another place. {s.strip()[-400:]}')
        for x in n: put(os.path.join(d, x), to)


def either(job, t):      # the phone has this firmware twice, for system a and system b. Either will do, but one of them can be empty or broken
    first = None
    for s in 'ab':
        try: return job(t + '/' + s, s)
        except (Exception, SystemExit) as e: first = first or e
    raise first


def from_dsp(t, s):
    run('ext4_look.py', img(f'dsp_{s}.img'), t + '/dsp', '/adsp/')
    for n in DSP: put(os.path.join(t, 'dsp', 'adsp', n), 'sensor_files/vendor/dsp/adsp')


def from_persist(t):
    run('ext4_look.py', img('persist.img'), t + '/persist', '/sensors/'); s = os.path.join(t, 'persist', 'sensors')
    if not os.path.isdir(s): raise SystemExit('STOP: no sensor calibration in persist.img')
    shutil.copytree(s, os.path.join(out, 'sensor_files', 'mnt', 'vendor', 'persist', 'sensors'))
    m = set(re.findall(rb'wlan0=([0-9A-Fa-f]{12})\0', open(img('persist.img'), 'rb').read()))
    print('Wi-Fi address of the factory: ' + ('found' if len(m) == 1 else f'NOT clear ({len(m)} candidates)'))


def from_fat(t, s):
    run('fatget.py', img(f'modem_{s}.img'), r'(?i)/qca6750/(%s|regdb_xiaomi\.bin|Data\.msc)$' % re.escape(board), t + '/wifi'); run('fatget.py', img(f'bluetooth_{s}.img'), r'(?i)/(msbtfw12\.tlv|msnv12\.bin)$', t + '/bt')
    for f, to, n in ((board.lower(), 'wifi', board), ('regdb_xiaomi.bin', 'wifi', None), ('data.msc', 'wifi', 'Data.msc')): put(os.path.join(t, 'wifi', f), to, n)
    for f in ('msbtfw12.tlv', 'msnv12.bin'): put(os.path.join(t, 'bt', f), 'bt')


def light():
    """the numbers for the light sensor. Another Android version can have another program: then the phone works without automatic brightness, and this says so"""
    d = os.path.join(out, 'light'); os.makedirs(d, exist_ok=True); s = os.path.join(out, 'sensor_files'); f = os.path.join(d, LIGHT)
    try:
        if not os.path.exists(f): raise SystemExit("Android's program for it is not in this backup")
        print(run('make_light.py', f, os.path.join(s, 'odm', 'etc', 'sensors', 'config'), os.path.join(s, 'mnt', 'vendor', 'persist', 'sensors'), os.path.join(d, 'light.bin')).strip())
    except SystemExit as e: open(os.path.join(d, 'light.bin'), 'wb').close(); print(f'NOTE: no light sensor and no automatic brightness: {str(e)[-300:]}')
    if os.path.exists(f): os.remove(f)


def keys(t): os.makedirs(os.path.join(out, 'keys'), exist_ok=True); run('make_batt_key.py', img('super.img'), os.path.join(out, 'keys', 'batt_key.h'))


with tempfile.TemporaryDirectory() as t:
    os.makedirs(out, exist_ok=True)
    with ThreadPoolExecutor(6) as p:
        bad = []      # everything that is wrong is said at once, not one thing with every try
        for j in [p.submit(from_super, 'vendor_a', t), p.submit(from_super, 'odm_a', t), p.submit(either, from_dsp, t), p.submit(from_persist, t), p.submit(either, from_fat, t), p.submit(keys, t)]:
            try: j.result()
            except SystemExit as e: bad.append(str(e))
            except Exception as e: bad.append(f'STOP: {type(e).__name__}: {e}')
    if bad: sys.exit('\n'.join(dict.fromkeys(bad)))
light()
d = os.path.join(out, 'sensor_files', 'sys', 'devices', 'soc0'); os.makedirs(d, exist_ok=True)
for n, v in SOC.items(): open(os.path.join(d, n), 'wb').write(v.encode() + b'\n')
for n in sorted(os.listdir(out)): print(f'{n}: {sum(len(f) for _, _, f in os.walk(os.path.join(out, n)))} files')
