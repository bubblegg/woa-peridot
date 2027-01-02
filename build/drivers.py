r"""Compiles our drivers for ARM64 (unsigned). Used by build\kit.py; on its own:

  python -I build\drivers.py <owner files> [driver ...]        results: work\out\obj\<driver>\<driver>.sys

<owner files> is the output of owner\owner_files.py: f6pmgl needs the phone's own charger and battery keys (keys\batt_key.h).
"""
import glob, json, os, subprocess, sys
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain as T

SRC = os.path.join(T.REPO, 'drivers'); OBJ = os.path.join(T.WORK, 'out', 'obj')
# driver -> extra import libraries (relative to the WDK's km\ARM64 library folder)
SMALL = {'f6btn': [], 'f6ipcc': ['wdmsec.lib'], 'f6load': ['wdmsec.lib'], 'f6pmgl': [r'ucm\1.0\UcmCxStub.lib', 'battc.lib', 'cng.lib', 'wmilib.lib'], 'f6rpc': [],
         'f6sector': ['fltMgr.lib'], 'f6sns': ['vhfkm.lib'], 'f6touch': [], 'f6tsens': [], 'f6vid': ['wdmsec.lib']}
FILTERS = ('f6sector',)      # file system filters: no KMDF
ALL = list(SMALL) + ['f6snd', 'f6pep']
NS = {'m': 'http://schemas.microsoft.com/developer/msbuild/2003'}
BASE = [T.KMLIB + '\\' + l for l in ('BufferOverflowFastFailK.lib', 'ntoskrnl.lib', 'hal.lib')]
KMDF = [T.KMDFLIB + r'\WdfLdr.lib', T.KMDFLIB + r'\WdfDriverEntry.lib']


def version(name):
    return next(p['version'] for p in json.load(open(os.path.join(T.REPO, 'build', 'packages.json')))['packages'] if p['name'] == name)


def folder(name):
    d = os.path.join(OBJ, name); os.makedirs(d, exist_ok=True); return d


def small(name, owner):
    """one folder of C files (and at most a little assembler), KMDF or file filter"""
    src, od = os.path.join(SRC, name), folder(name); inc, defs, objs = [], [], []
    if name == 'f6pmgl':
        inc = [os.path.join(owner, 'keys')]
        if not os.path.exists(os.path.join(inc[0], 'batt_key.h')): raise SystemExit('f6pmgl: keys\\batt_key.h is missing in the owner files')
    if name == 'f6vid':       # its power table is made from readable numbers
        inc = [od]; defs = [f'F6VID_VERSION="{version(name)}"']
        r = subprocess.run([sys.executable, '-I', os.path.join(src, 'make_table.py'), os.path.join(od, 'table.h'), os.path.join(od, 'vid.bin')], capture_output=True, text=True)
        if r.returncode: raise SystemExit('f6vid: power table failed\n' + r.stderr)
    for c in sorted(glob.glob(src + r'\*.c')):
        o = os.path.join(od, os.path.splitext(os.path.basename(c))[0] + '.obj'); objs.append(o)
        rc, t = T.run([T.CL] + T.CFLAGS_C + ['/W4', '/WX', '/wd4201'] + ['/I' + p for p in inc + T.SYS_INC] + ['/D' + d for d in T.DEFS + ['POOL_NX_OPTIN=1'] + defs] + ['/Fo' + o, c], os.path.basename(c))
        if rc: raise SystemExit(f'{name}: compile failed\n{t}')
    for c in sorted(glob.glob(src + r'\*.asm')):
        o = os.path.join(od, os.path.splitext(os.path.basename(c))[0] + '_asm.obj'); objs.append(o); rc, t = T.run([T.ARMASM, '-nologo', '-o', o, c])
        if rc: raise SystemExit(f'{name}: assembler failed\n{t}')
    f = name in FILTERS
    return T.link(od, name, objs, BASE + ([] if f else KMDF) + [T.ARM64RT] + [T.KMLIB + '\\' + l for l in SMALL[name]], entry='GsDriverEntry' if f else 'FxDriverEntry')


def light():
    """f6light.exe: the helper of f6sns for the light sensor, a small service (drivers\\f6sns\\light)"""
    od = folder('light'); o, e = os.path.join(od, 'f6light.obj'), os.path.join(od, 'f6light.exe'); k = T.SDK + r'\microsoft.windows.sdk.cpp.arm64\c'; h = T.SDKC + rf'\Include\{T.VER}'
    rc, t = T.run([T.CL, '/c', '/nologo', '/O2', '/MT', '/W4', '/WX', '/GS', '/Gy', '/GR-', '/guard:cf', '/std:c++17', '/X', '/d1trimfile:' + T.REPO + '\\', '/DUNICODE', '/D_UNICODE'] +
                  ['/I' + p for p in (T.MSVC + r'\include', h + r'\ucrt', h + r'\um', h + r'\shared')] + ['/Fo' + o, os.path.join(SRC, 'f6sns', 'light', 'f6light.cpp')], 'f6light.cpp')
    if rc: raise SystemExit('f6light: compile failed\n' + t)
    rc, t = T.run([T.LINK, '/nologo', '/OUT:' + e, '/SUBSYSTEM:WINDOWS,10.00', '/MACHINE:ARM64', '/INCREMENTAL:NO', '/OPT:REF', '/OPT:ICF', '/guard:cf', '/Brepro', '/DYNAMICBASE', '/NXCOMPAT'] +
                  ['/LIBPATH:' + p for p in (T.MSVC + r'\lib\arm64', k + r'\ucrt\arm64', k + r'\um\arm64')] + [o] + [n + '.lib' for n in ('kernel32', 'user32', 'gdi32', 'advapi32', 'wtsapi32')])
    if rc: raise SystemExit('f6light: link failed\n' + t)
    return e


def sound():
    """f6snd: C++ on Windows' sound framework (PortCls)"""
    od = folder('f6snd'); o = os.path.join(od, 'f6snd.obj'); inc = [p for p in T.SYS_INC if '\\wdf\\' not in p]; defs = [d for d in T.DEFS if not d.startswith(('KMDF', 'MSC_NOOPT'))]
    rc, t = T.run([T.CL] + T.CFLAGS + ['/W4', '/WX', '/wd4201', '/wd4100', '/wd4595', '/TP'] + ['/I' + p for p in inc] + ['/D' + d for d in defs + ['POOL_NX_OPTIN=1', '_NEW_DELETE_OPERATORS_']] +
                  ['/Fo' + o, os.path.join(SRC, 'f6snd', 'f6snd.cpp')], 'f6snd.cpp')
    if rc: raise SystemExit('f6snd: compile failed\n' + t)
    return T.link(od, 'f6snd', [o], BASE + [T.KMLIB + '\\' + n for n in ('portcls.lib', 'ks.lib', 'ksguid.lib', 'ntstrsafe.lib')] + [T.ARM64RT], entry='GsDriverEntry', flags=T.LFLAGS)


def pep():
    """QualcommPEP (qcpep8635.vcxproj, Release|ARM64) without the Visual Studio WDK toolset: tracewpp + cl + link"""
    proj = os.path.join(SRC, 'f6pep', 'qcpep8635'); od = folder('f6pep'); vcx, = glob.glob(os.path.join(glob.escape(proj), '*.vcxproj')); root = ET.parse(vcx).getroot()
    cfg = "'$(Configuration)|$(Platform)'=='Release|ARM64'"
    clc = [g for g in root.findall('m:ItemDefinitionGroup', NS) if g.get('Condition', '').replace(' ', '') == cfg][0].find('m:ClCompile', NS)
    split = lambda k: [x for x in clc.find('m:' + k, NS).text.split(';') if x and '%(' not in x]
    incs = [od if x == '$(IntDir)' else os.path.normpath(os.path.join(proj, x)) for x in split('AdditionalIncludeDirectories')]
    scan = clc.find('m:WppScanConfigurationData', NS).text.replace('$(MSBuildProjectDirectory)', proj); srcs = []
    for it in root.iter('{%s}ClCompile' % NS['m']):
        if not it.get('Include'): continue
        s = os.path.normpath(os.path.join(proj, it.get('Include'))); on = it.find('m:ObjectFileName', NS); w = it.find('m:WppEnabled', NS)
        srcs.append((s, os.path.join(od, os.path.basename(on.text.replace('$(IntDir)', '')) if on is not None else os.path.splitext(os.path.basename(s))[0] + '.obj'), w is not None and w.text == 'true'))
    rc, t = T.run([T.TRACEWPP, '-km', f'-cfgdir:{T.WPPCFG}', f'-odir:{od}', f'-scan:{scan}', '-p:' + clc.find('m:WppModuleName', NS).text, '-gen:{km-WdfDefault.tpl}*.tmh'] + [s for s, _, w in srcs if w])
    if rc: raise SystemExit('f6pep: tracewpp failed\n' + t)
    flags = T.CFLAGS_C + ['/W3', '/WX-'] + ['/I' + p for p in incs + T.SYS_INC] + ['/D' + d for d in T.DEFS + split('PreprocessorDefinitions')]
    one = lambda a: (a[0],) + T.run([T.CL] + flags + (['/DENABLE_WPP_RECORDER=1'] if a[2] else []) + ['/Fo' + a[1], a[0]], os.path.basename(a[0]))
    with ThreadPoolExecutor(os.cpu_count()) as ex: bad = [f'{s}\n{t}' for s, rc, t in ex.map(one, srcs) if rc]
    if bad: raise SystemExit('f6pep: compile failed\n' + '\n'.join(bad))
    return T.link(od, 'qcpep', [o for _, o, _ in srcs], BASE + [T.KMLIB + r'\wmilib.lib'] + KMDF + [T.KMLIB + r'\wpprecorder.lib', T.ARM64RT], flags=T.LFLAGS_C + ['/pdbcompress'])


def build(owner, want=ALL):
    one = lambda n: pep() if n == 'f6pep' else sound() if n == 'f6snd' else small(n, owner)
    if 'f6sns' in want: light()
    with ThreadPoolExecutor(4) as ex: r = dict(zip(want, ex.map(one, want)))
    for n, f in r.items(): print(f'  built {os.path.basename(f):14} {os.path.getsize(f):9} bytes')
    return r


if __name__ == '__main__':
    if len(sys.argv) < 2: sys.exit(__doc__)
    if T.check(): sys.exit('Missing: ' + '; '.join(T.check()))
    build(os.path.abspath(sys.argv[1]), sys.argv[2:] or ALL)
