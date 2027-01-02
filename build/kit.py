r"""Builds the complete kit for one phone: boot image, signed drivers, setup scripts.

  python -I build\kit.py --backup <folder> --country <XX> --out <new folder> [--board <file>] [--boot <boot.img>] [--no-boot] [--only <package> ...]
  python -I build\kit.py ... --update [<package> ...] [--no-boot]      a small kit for a phone that has this Windows already (installer window, tab "Update")

  --backup   what partition\backup.ps1 saved from YOUR phone. Firmware, calibration, keys and the Wi-Fi address come from there
  --country  two letters of the country the phone is used in (US, DE, IN ...): decides which Wi-Fi channels are allowed
  --board    Wi-Fi board file of phones that are not the global model (default bd_n16tgl.elf)
  --boot     take a boot image that is already built instead of building it      --no-boot   leave it out
  --only     only these packages, without the rest of the kit (for people who change a driver)
  --update   only these packages (none: only settings and programs), but with the setup scripts. setup\update.ps1 installs it

The kit holds files of Qualcomm, Xiaomi and Microsoft and your phone's own keys and addresses. It is for YOUR phone: never publish it, never give it away.
"""
import argparse, glob, hashlib, json, os, re, shutil, struct, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import toolchain as T
import drivers as DRV
import f6delta
import sources

R, X = T.REPO, os.path.join(T.WORK, 'x')
Q7, Q8, GPU = os.path.join(X, '7280'), os.path.join(X, '8380'), os.path.join(X, 'gpu')
D = lambda *a: os.path.join(R, 'drivers', *a)
rd = lambda p: open(p, 'rb').read()
PKG = {p['name']: p for p in json.load(open(os.path.join(HERE, 'packages.json')))['packages']}
# our own drivers: package -> files besides the INF. {o} = owner's files, {b} = built files
OWN = {'f6load': [], 'f6ipcc': [], 'f6touch': [], 'f6btn': [], 'f6tsens': [], 'f6pmgl': [], 'f6rpc': [], 'f6sns': ['{o}/light/light.bin', '{b}/light/f6light.exe'], 'f6sector': [], 'f6snd': ['{o}/audio/aw882xx_acf.bin', '{o}/audio/ultra.bin']}
OFFICIAL = {n: (Q8 if n.endswith('8380') else Q7) for n, p in PKG.items() if p['kind'] == 'official'}


def wr(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'wb').write(b)


def py(script, *args):
    r = subprocess.run([sys.executable, '-I', script, *args], capture_output=True, text=True, encoding='utf-8', errors='replace')
    if r.returncode: raise SystemExit(f'{os.path.basename(script)} failed:\n{r.stdout[-1500:]}{r.stderr[-1500:]}')
    return r.stdout


def ps(script, *args):
    r = subprocess.run(['powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', script, *args], capture_output=True, text=True, errors='replace')
    if r.returncode or 'did not' in r.stderr: raise SystemExit(f'{os.path.basename(script)} failed:\n{r.stdout[-1500:]}{r.stderr[-1500:]}')
    return r.stdout


def own_inf(name):
    """the INF with the version of packages.json"""
    t = open(D(name, name + '.inf'), encoding='latin1', newline='').read(); t, n = re.subn(r'(DriverVer\s*=\s*\d\d/\d\d/\d{4}\s*,\s*)[\d.]+', lambda m: m[1] + PKG[name]['version'], t)
    if n != 1: raise SystemExit(f'{name}.inf: no single DriverVer')
    return t


def patched_inf(name, original):
    return f6delta.apply(rd(original), rd(os.path.join(R, 'vendor', 'patches', name + '.inf.f3d')))


class Kit:
    def __init__(s, a, owner, out):
        s.a, s.owner, s.drv, s.sign = a, owner, os.path.join(out, 'drivers'), []

    def put(s, pkg, name, data, sign=False):
        p = os.path.join(s.drv, pkg, name); wr(p, data); s.sign += [p] * sign

    def inf(s, n, t=None): s.put(n, n + '.inf', (own_inf(n) if t is None else t).encode('latin1'))

    def package(s, n):
        o = lambda *p: os.path.join(s.owner, *p); d = os.path.join(s.drv, n); os.makedirs(d, exist_ok=True)
        if n in OFFICIAL: shutil.copytree(os.path.join(OFFICIAL[n], n), d, dirs_exist_ok=True, ignore=shutil.ignore_patterns('.f6_done')); return
        if n in OWN:
            s.inf(n); s.put(n, n + '.sys', rd(s.built[n]), True)
            for f in OWN[n]: f = f.format(o=s.owner, b=DRV.OBJ); s.put(n, os.path.basename(f), rd(f), f.endswith('.exe'))
            return
        getattr(s, n)(d, o)

    # ---- power driver, video unit
    def f6pep(s, d, o):
        t = open(D('f6pep', 'qcpep8635.inf.template'), encoding='latin1', newline='').read().replace('@VERSION@', PKG['f6pep']['version']).replace('@START@', '0').replace('@CCGP@', py(os.path.join(HERE, 'make_ccgp.py'), 'cluster').strip())
        if re.search('@[A-Z]+@', t): raise SystemExit('f6pep: placeholder left in the INF')
        s.put('f6pep', 'qcpep8635.inf', t.encode('latin1')); s.put('f6pep', 'qcpep.sys', rd(s.built['f6pep']), True)

    def f6vid(s, d, o):
        l = py(D('f6vid', 'mft', 'make_mft_inf.py')).splitlines()
        if l[0] != '[Vid_Mft]': raise SystemExit('f6vid: encoder registration')
        s.inf('f6vid', own_inf('f6vid').replace(';@MFT@', '\r\n'.join(l[1:]))); s.put('f6vid', 'f6vid.sys', rd(s.built['f6vid']), True); s.put('f6vid', 'f6vid_fw.mbn', rd(o('video', 'vpu30_2v.mbn')))
        for f in ('f6enc.dll', 'f6encx86.dll'): s.put('f6vid', f, rd(os.path.join(DRV.OBJ, 'mft', f)), True)

    # ---- our settings for unchanged official drivers
    def f6glink(s, d, o): s.inf('f6glink'); s.put('f6glink', 'qcglink7280.sys', rd(os.path.join(Q7, 'qcglink7280', 'qcglink7280.sys')))
    def f6rtr(s, d, o): s.inf('f6rtr')
    def f6urs(s, d, o): s.inf('f6urs')
    def f6wpss(s, d, o): s.inf('f6wpss'); py(D('f6wpss', 'make_bin.py'), d + r'\F6WPSS.bin')
    def f6uart(s, d, o): s.inf('f6uart'); py(D('f6uart', 'make_table.py'), os.path.join(Q8, 'qcuart8380', 'BSRC_UART_4Wire_1.bin'), d + r'\F6UART.bin')

    def f6pdsr(s, d, o):
        s.inf('f6pdsr')
        for f in glob.glob(D('f6pdsr', '*.jsn')): s.put('f6pdsr', os.path.basename(f), rd(f))

    def f6bt(s, d, o):
        q = os.path.join(Q7, 'qcbtfmuart_hsp7280'); s.put('f6bt', 'f6bt.inf', patched_inf('f6bt', q + r'\qcbtfmuart_hsp7280.inf')); s.put('f6bt', 'qcbtfmuart_hsp7280.sys', rd(q + r'\qcbtfmuart_hsp7280.sys'))
        s.put('f6bt', 'msbtfw11.tlv', rd(o('bt', 'msbtfw12.tlv'))); s.put('f6bt', 'msnv11.bin', rd(o('bt', 'msnv12.bin'))); py(D('f6bt', 'make_bin.py'), d + r'\F6BT.bin')   # the names the driver asks for

    def f6wlan(s, d, o):
        q = os.path.join(Q7, 'qcwlan7280'); t = patched_inf('f6wlan', q + r'\qcwlan7280.inf').decode('latin1')
        m = {x.lower().decode() for x in re.findall(rb'wlan0=([0-9A-Fa-f]{12})\0', rd(os.path.join(s.a.backup, 'persist.img')))}
        if len(m) != 1 or int(min(m)[:2], 16) & 3: raise SystemExit('persist.img of the backup holds no single factory Wi-Fi address')
        if t.count('@WIFI_ADDRESS@') != 1 or t.count('@COUNTRY@') != 1: raise SystemExit('f6wlan: place for address or country not found')
        s.put('f6wlan', 'f6wlan.inf', t.replace('@WIFI_ADDRESS@', ':'.join(re.findall('..', m.pop()))).replace('@COUNTRY@', s.a.country).encode('latin1')); s.put('f6wlan', 'qcwlan7280.sys', rd(q + r'\qcwlan7280.sys'))
        for f, g in ((s.a.board, 'bdwlan.elf'), ('regdb_xiaomi.bin', 'regdb.bin'), ('Data.msc', 'Data.msc')): s.put('f6wlan', g, rd(o('wifi', f)))

    # ---- official drivers with small changes; each script checks that it has the known original in front of it
    def f6gpio(s, d, o):
        q = os.path.join(Q7, 'qcgpio7280'); s.put('f6gpio', 'f6gpio.inf', patched_inf('f6gpio', glob.glob(q + r'\*.inf')[0])); py(D('f6gpio', 'make_sys.py'), q + r'\qcgpio.sys', d + r'\qcgpio.sys'); s.sign.append(d + r'\qcgpio.sys')

    def f6smmu(s, d, o): py(D('f6smmu', 'make_pkg.py'), os.path.join(Q8, 'qcsmmu8380'), d); s.sign.append(d + r'\f6smmu.sys')
    def f6iommu(s, d, o): py(D('f6iommu', 'make_pkg.py'), Q8, d)

    def f6gfxs(s, d, o):
        rev = PKG['f6gfxs']['version'].split('.')[-1]
        py(D('f6gfx', 'make_pkg.py'), os.path.join(GPU, 'qcdx8380'), os.path.join(GPU, 'qcdxext_crd8380'), o('gpu'), d, 'rev=' + rev, 'steps=11', '--quiet', 'screen', 'novideo', 'layer=' + os.path.join(DRV.OBJ, 'dx')); s.sign.append(d + r'\f6gfx.sys')


def file_transfer(out):
    # the program that shows the phone's files on a PC (apps\f6files): plain .NET, for the compiler that every Windows has
    csc = os.path.join(os.environ['SystemRoot'], r'Microsoft.NET\Framework64\v4.0.30319\csc.exe'); src = os.path.join(R, 'apps', 'f6files')
    r = subprocess.run([csc, '/nologo', '/warn:4', '/optimize+', '/target:winexe', '/platform:anycpu', '/out:' + out] + [os.path.join(src, f) for f in ('Mtp.cs', 'Usb.cs', 'PhoneInfo.cs', 'Program.cs')], capture_output=True, text=True, errors='replace')
    if r.returncode: raise SystemExit('f6files: ' + r.stdout[-1500:])


def cat_names(d):
    r = set()
    for i in glob.glob(d + r'\*.inf'):
        b = rd(i); t = b.decode('utf-16') if b[:2] in (b'\xff\xfe', b'\xfe\xff') else b.decode('latin1'); r |= {m.strip().lower() for m in re.findall(r'(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*"?([^";\r\n]+?)"?\s*(?:;.*)?$', t)}
    return r


def sign(kit, names):
    th = open(os.path.join(T.WORK, 'signing', 'thumbprint.txt')).read().strip()

    def tool(files):
        r = subprocess.run([T.SIGNTOOL, 'sign', '/q', '/fd', 'sha256', '/sha1', th, '/s', 'My'] + files, capture_output=True, text=True)
        if r.returncode: raise SystemExit('signing failed: ' + r.stdout + r.stderr)
    if kit.sign: tool(kit.sign)          # before the catalogs: they hold the checksums of the signed files

    def catalog(n):
        d = os.path.join(kit.drv, n); r = subprocess.run([T.INF2CAT, '/driver:' + d, '/os:10_NI_ARM64'], capture_output=True, text=True)
        return n, '' if not r.returncode and cat_names(d) <= {os.path.basename(c).lower() for c in glob.glob(d + r'\*.cat')} else r.stdout + r.stderr
    ours = [n for n in names if n not in OFFICIAL]        # the official ones keep Qualcomm's signature
    with ThreadPoolExecutor(6) as ex: bad = [f'{n}\n{t}' for n, t in ex.map(catalog, ours) if t]
    if bad: raise SystemExit('Inf2Cat failed: ' + '\n'.join(bad))
    if ours: tool([c for n in ours for c in glob.glob(os.path.join(kit.drv, n, '*.cat'))])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for n in ('backup', 'country', 'out'): p.add_argument('--' + n, required=True)
    p.add_argument('--board', default='bd_n16tgl.elf'); p.add_argument('--boot'); p.add_argument('--no-boot', action='store_true'); p.add_argument('--only', nargs='+'); p.add_argument('--update', nargs='*'); a = p.parse_args(); sources.check()
    out = os.path.abspath(a.out); a.backup = os.path.abspath(a.backup); t0 = time.time(); say = lambda m: print(f'[{int(time.time() - t0):4} s] {m}', flush=True)
    if not re.fullmatch('[A-Z]{2}', a.country): sys.exit('--country: two capital letters, for example DE')
    if os.path.exists(out) and os.listdir(out): sys.exit(f'{out} is not empty; give a new folder')
    final, out = out, out + '.unfinished'      # gets its real name only when everything is done
    miss = T.check() + [f'official package {n} (build\\get.py)' for q, l in ((Q7, ['qcglink7280', 'qcgpio7280', 'qcwlan7280', 'qcbtfmuart_hsp7280']), (Q8, ['qcsmmu8380', 'qciommu', 'qciommuext8380']), (GPU, ['qcdx8380', 'qcdxext_crd8380'])) for n in l if not os.path.isdir(os.path.join(q, n))]
    miss += [f'official package {n} (build\\get.py)' for n, q in OFFICIAL.items() if not os.path.isdir(os.path.join(q, n))]
    if not os.path.exists(os.path.join(T.WORK, 'signing', 'thumbprint.txt')): miss.append('your certificate (build\\make_cert.ps1)')
    if miss: sys.exit('Still missing:\n  ' + '\n  '.join(miss))
    names = a.update if a.update is not None else a.only or list(PKG); wrong = [n for n in names if n not in PKG]
    if wrong: sys.exit('unknown package: ' + ', '.join(wrong))

    say('taking firmware, calibration and keys out of the backup'); owner = os.path.join(T.WORK, 'owner'); shutil.rmtree(owner, ignore_errors=True); print(py(os.path.join(R, 'owner', 'owner_files.py'), a.backup, owner, '--board', a.board).strip())
    say('compiling'); shutil.rmtree(out, ignore_errors=True); kit = Kit(a, owner, out); os.makedirs(kit.drv); jobs = [lambda: DRV.build(owner, [n for n in names if n in DRV.ALL])]
    lib = lambda s, o: ps(os.path.join(HERE, s), '-Sdk', T.SDK, '-Llvm', T.LLVM, '-Msvc', T.MSVC, '-Out', DRV.folder(o))
    if 'f6gfxs' in names: jobs.append(lambda: lib('layer.ps1', 'dx'))
    if 'f6vid' in names: jobs.append(lambda: lib('encoders.ps1', 'mft'))
    with ThreadPoolExecutor(3) as ex: kit.built = [f.result() for f in [ex.submit(j) for j in jobs]][0]
    say('putting the packages together'); [kit.package(n) for n in names]
    if names and subprocess.run([sys.executable, '-I', os.path.join(HERE, 'inf_check.py')] + [os.path.join(kit.drv, n) for n in names if n not in OFFICIAL]).returncode: sys.exit('a settings file is wrong')
    say('signing'); sign(kit, names)
    if not a.only:
        if a.boot: shutil.copyfile(a.boot, os.path.join(out, 'boot.img'))
        elif not a.no_boot: say('building the boot image, this takes a few minutes'); ps(os.path.join(R, 'uefi', 'build_uefi.ps1'), '-Out', os.path.join(out, 'boot.img'), '-Python', sys.executable, '-Sdk', T.SDK, '-Llvm', T.LLVM)
        if not a.no_boot: print(py(os.path.join(R, 'uefi', 'check_uefi_img.py'), os.path.join(out, 'boot.img'), os.path.join(a.backup, 'boot_a.img')).strip().splitlines()[-1])
        st = os.path.join(out, 'setup'); shutil.copytree(os.path.join(R, 'setup'), st); wr(st + r'\packages.json', json.dumps(dict(json.load(open(os.path.join(HERE, 'packages.json'), encoding='utf-8')), project=sources.project()), indent=1).encode()); shutil.copyfile(os.path.join(T.WORK, 'signing', 'f6_test.cer'), st + r'\f6_test.cer')
        shutil.copytree(os.path.join(owner, 'sensor_files'), st + r'\sensor_files'); file_transfer(st + r'\f6files.exe')
        if a.update is not None:      # what UPDATE.cmd on the phone needs to know about a driver is its version; a wrong one would never be installed
            for n in names:
                if cat_names(os.path.join(kit.drv, n)) != {PKG[n].get('cat', n + '.cat').lower()}: raise SystemExit(f'{n}: packages.json has the wrong catalog name')
        files = {os.path.relpath(os.path.join(d, f), out): hashlib.sha256(rd(os.path.join(d, f))).hexdigest() for d, _, fs in os.walk(out) for f in fs}; json.dump(files, open(st + r'\checksums.json', 'w'), indent=0)
    if os.path.isdir(final): os.rmdir(final)
    T.rename(out, final); say(f'kit ready: {final}, {len(names)} driver packages'); print('It holds your phone\'s own keys and addresses: never publish it or give it away.')


if __name__ == '__main__':
    main()
