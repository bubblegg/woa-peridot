r"""Fetches everything the kit is built from, checks each file by SHA-256 and unpacks it below work\.

  python -I build\get.py                     shows what is missing, asks, then downloads
  python -I build\get.py --have <folder>     looks into this folder (and below) first; right files are copied instead of downloaded
  python -I build\get.py --list              only shows the list

Nothing of this belongs to the repository: compilers and libraries come from Microsoft and LLVM, the driver packages are Qualcomm's.
Each one has its own licence. The graphics driver comes from Dell; its installer is never started, only unpacked.
"""
import argparse, hashlib, json, os, shutil, struct, subprocess, sys, tempfile, urllib.request, zipfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__)); REPO = os.path.dirname(HERE); WORK = os.path.join(REPO, 'work'); DL = os.path.join(WORK, 'dl')
L = json.load(open(os.path.join(HERE, 'inputs.json'), encoding='utf-8'))
SYS = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'System32')
dest = lambda e: os.path.join(WORK, *e['to'].split('/'))
mark = lambda e: os.path.join(dest(e), '.f6_done')
done = lambda e: os.path.exists(mark(e)) and open(mark(e)).read() == e.get('sha256', e.get('commit'))


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        while b := f.read(1 << 22): h.update(b)
    return h.hexdigest()


def run(*cmd, **k):
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', **k)
    if r.returncode: raise SystemExit(f'{os.path.basename(cmd[0])} failed: {(r.stderr or r.stdout)[-800:]}')


def seven_zip_inside(src, out):
    """Dell's installer is never started: the 7z archive in it is cut out"""
    d = open(src, 'rb').read(); p = -1
    while (p := d.find(b'7z\xbc\xaf\x27\x1c', p + 1)) >= 0:
        crc, off, size, _ = struct.unpack_from('<IQQI', d, p + 8)
        if zlib.crc32(d[p + 12:p + 32]) == crc: open(out, 'wb').write(d[p:p + 32 + off + size]); return
    raise SystemExit('no archive found in ' + src)


def unpack(e, f):
    to = dest(e); new = to + '.new'; shutil.rmtree(new, ignore_errors=True); shutil.rmtree(new + '.x', ignore_errors=True); os.makedirs(new); k = e['kind']
    if k == 'zip':
        with zipfile.ZipFile(f) as z: z.extractall(new)
    elif k == 'cab': run(SYS + r'\expand.exe', '-F:*', f, new)
    elif k == 'msi':      # only unpacked ("administrative" copy), nothing is installed. As one text, because msiexec wants the quotes inside TARGETDIR="..."
        r = subprocess.run(f'"{SYS}\\msiexec.exe" /a "{f}" /qn TARGETDIR="{new}.x"')
        if r.returncode: raise SystemExit(f'unpacking {e["name"]} failed ({r.returncode})')
        os.rmdir(new); os.rename(os.path.join(new + '.x', e['pick'][0]), new); shutil.rmtree(new + '.x')
    elif k == 'dell':
        with tempfile.TemporaryDirectory(dir=WORK) as t:
            seven_zip_inside(f, t + r'\p.7z'); os.makedirs(t + r'\x'); run(SYS + r'\tar.exe', '-xf', t + r'\p.7z', '-C', t + r'\x')
            for d, ds, _ in os.walk(t + r'\x'):
                for n in [n for n in ds if n in e['pick']]: shutil.copytree(os.path.join(d, n), os.path.join(new, n), dirs_exist_ok=True)
        if set(os.listdir(new)) != set(e['pick']): raise SystemExit('graphics package: folders not found')
    if os.path.isdir(to): shutil.rmtree(to)
    os.rename(new, to); open(mark(e), 'w').write(e['sha256'])


def download(e, f):
    part = f + '.part'; q = urllib.request.Request(e['url'], headers={'User-Agent': 'Mozilla/5.0'}); n = last = 0
    with urllib.request.urlopen(q, timeout=60) as r, open(part, 'wb') as o:
        while b := r.read(1 << 20):
            o.write(b); n += len(b); k = n * 5 // e['size'] * 20
            if k > last: last = k; print(f'  {e["name"]}: {k} % of {e["size"] >> 20} MB', flush=True)
    s = sha(part)
    if s != e['sha256']: os.remove(part); raise SystemExit(f'{e["name"]}: this is not the expected file (SHA-256 {s}); nothing was kept')
    os.replace(part, f)


def clone(e):
    git = os.path.join(WORK, 'git', 'cmd', 'git.exe'); to = dest(e); env = dict(os.environ, GIT_TERMINAL_PROMPT='0'); g = lambda *a: run(git, '-c', 'core.longpaths=true', *a, env=env)
    if not os.path.isdir(os.path.join(to, '.git')): g('clone', '--no-checkout', e['url'], to)
    g('-C', to, 'checkout', '--detach', e['commit']); g('-C', to, 'submodule', 'update', '--init', '--recursive', '--jobs', '4')
    open(mark(e), 'w').write(e['commit'])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); p.add_argument('--have', action='append', default=[]); p.add_argument('--list', action='store_true'); p.add_argument('--yes', action='store_true'); a = p.parse_args()
    todo = [e for e in L if a.list or not done(e)]
    if not todo: print('Everything is there.'); return
    size = lambda e: e.get('size', 0) if not os.path.exists(os.path.join(DL, e.get('file', '?'))) else 0
    for e in todo: print(f'  {e["name"]:28} {e["size"] / 1e6:7.1f} MB  {e["licence"]:34} {e["url"]}')
    print(f'Together {sum(e["size"] for e in todo) / 1e9:.1f} GB to download, unpacked about 6 GB.')
    if a.list: return
    os.makedirs(DL, exist_ok=True); have = {}
    for h in a.have:
        for d, _, fs in os.walk(h):
            for f in fs: have.setdefault(f.lower(), []).append(os.path.join(d, f))
    for e in todo:                       # first what lies here already
        if 'file' not in e: continue
        f = os.path.join(DL, e['file'])
        for c in [] if os.path.exists(f) else have.get(e['file'].lower(), []):
            if os.path.getsize(c) == e['size'] and sha(c) == e['sha256']: shutil.copyfile(c, f); print('  found:', e['name']); break
    net = [e for e in todo if 'file' not in e or not os.path.exists(os.path.join(DL, e['file']))]
    if net and not a.yes and input(f'Download {len(net)} item(s), {sum(e["size"] for e in net) / 1e9:.1f} GB, from the addresses above? By going on you accept their licences. [y/N] ').strip().lower() != 'y': sys.exit('Nothing downloaded.')
    for e in todo:
        if e['kind'] == 'git': print('  fetching', e['name'], '(takes a while)'); clone(e); continue
        f = os.path.join(DL, e['file'])
        if not os.path.exists(f):
            try: download(e, f)
            except OSError as x:
                if 'page' in e: sys.exit(f'{e["name"]}: {x}\nThe address may have changed. Open {e["page"]}\n  download {e["file"]}\n  into {DL}\n  and start this step again. Do not run the file.')
                sys.exit(f'{e["name"]}: {x}')
        elif sha(f) != e['sha256']: sys.exit(f'{f} is damaged or another version. Delete it and start again.')
        unpack(e, f); print('  ready:', e['name'])
    print('Everything is there.')


if __name__ == '__main__':
    main()
