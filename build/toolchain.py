r"""Where the compilers, the WDK packages and the signing tools are, plus the flags all drivers share.

Everything is found below <repo>\work, where build\get.py puts it. Overrides (environment):
  WOA_MSVC   ...\VC\Tools\MSVC\<version>   (default: newest one with the ARM64 compiler, found through vswhere)
  WOA_SDK    folder with the unpacked NuGet packages        WOA_LLVM   folder with bin\clang-cl.exe
"""
import glob, os, subprocess, sys, time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(REPO, 'work')
VER = '10.0.28000.0'
KMDF_MINOR = '33'
NTDDI = '0x0A00000C'   # NTDDI_WIN10_NI (Windows 11 22H2, 22621)


def _msvc():
    if os.environ.get('WOA_MSVC'):
        return os.environ['WOA_MSVC']
    vw = os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe'); roots = []
    if os.path.exists(vw):
        roots = subprocess.run([vw, '-all', '-products', '*', '-property', 'installationPath'], capture_output=True, text=True).stdout.split('\n')
    c = [d for r in roots if r.strip() for d in glob.glob(os.path.join(r.strip(), r'VC\Tools\MSVC\*')) if os.path.exists(d + r'\bin\Hostx64\arm64\cl.exe')]
    return max(c, key=lambda d: [int(x) for x in os.path.basename(d).split('.')]) if c else ''


MSVC = _msvc()
SDK = os.environ.get('WOA_SDK', os.path.join(WORK, 'sdk'))
LLVM = os.environ.get('WOA_LLVM', os.path.join(WORK, 'llvm'))
WDK = SDK + r'\microsoft.windows.wdk.arm64\c'
SDKC = SDK + r'\microsoft.windows.sdk.cpp\c'
CL = MSVC + r'\bin\Hostx64\arm64\cl.exe'
LINK = MSVC + r'\bin\Hostx64\arm64\link.exe'
ARMASM = MSVC + r'\bin\Hostx64\arm64\armasm64.exe'
ARM64RT = SDK + r'\microsoft.windows.sdk.cpp.arm64\c\um\arm64\arm64rt.lib'
TRACEWPP = SDKC + rf'\bin\{VER}\x64\tracewpp.exe'
WPPCFG = SDKC + rf'\bin\{VER}\WppConfig\Rev1'
SIGNTOOL = SDK + rf'\microsoft.windows.sdk.buildtools\bin\{VER}\x64\signtool.exe'
INF2CAT = SDK + rf'\microsoft.windows.wdk.x64\c\bin\{VER}\x86\Inf2Cat.exe'
KMLIB = WDK + rf'\Lib\{VER}\km\ARM64'
KMDFLIB = WDK + rf'\Lib\wdf\kmdf\ARM64\1.{KMDF_MINOR}'
SYS_INC = [WDK + rf'\Include\{VER}\km\crt', WDK + rf'\Include\{VER}\km', WDK + rf'\Include\{VER}\shared',
           SDKC + rf'\Include\{VER}\shared', WDK + rf'\Include\wdf\kmdf\1.{KMDF_MINOR}', MSVC + r'\include']
DEFS = ['_ARM64_', 'ARM64', '_USE_DECLSPECS_FOR_SAL=1', 'STD_CALL', 'DEPRECATE_DDK_FUNCTIONS=1', 'MSC_NOOPT',
        '_WIN32_WINNT=0x0A00', 'WINVER=0x0A00', 'WINNT=1', f'NTDDI_VERSION={NTDDI}',
        'KMDF_VERSION_MAJOR=1', f'KMDF_VERSION_MINOR={KMDF_MINOR}']
# /d1trimfile + /PDBALTPATH keep the builder's folder (often a user name) out of the binaries; /Brepro makes them reproducible
CFLAGS = ['/c', '/nologo', '/O2', '/Z7', '/GF', '/Gm-', '/Zp8', '/GS', '/Gy', '/fp:precise', '/Qspectre', '/guard:cf',
          '/Zc:wchar_t-', '/Zc:forScope', '/Zc:inline', '/GR-', '/kernel', '/d1trimfile:' + REPO + '\\',
          '/FI' + SDKC + rf'\Include\{VER}\shared\warning.h', '/X']
CFLAGS_C = CFLAGS + ['-cbstring', '/d1import_no_registry', '/d2AllowCompatibleILVersions', '/d1nodatetime', '/TC']
LFLAGS = ['/nologo', '/INCREMENTAL:NO', '/NODEFAULTLIB', '/DRIVER', '/SUBSYSTEM:NATIVE,10.00', '/MACHINE:ARM64', '/DEBUG',
          '/OPT:REF', '/OPT:ICF', '/RELEASE', '/kernel', '/osversion:10.0', '/guard:cf', '/IGNORE:4078,4221,4198', '/Brepro', '/PDBALTPATH:%_PDB%']
LFLAGS_C = LFLAGS + ['/MERGE:_TEXT=.text;_PAGE=PAGE', '/debugtype:pdata']


def check():
    """names of what is missing, in words"""
    miss = [] if MSVC else ['Visual Studio with the C++ build tools for x64/x86, ARM64 and ARM64EC']
    if MSVC:
        for lib, what in ((r'x86\libcmt.lib', 'x64/x86'), (r'arm64\libcmt.lib', 'ARM64'), (r'arm64ec\chkstk_arm64ec.obj', 'ARM64EC')):
            if not os.path.exists(MSVC + '\\lib\\' + lib): miss.append(f'Visual Studio: C++ build tools for {what} (libraries)')
    if not all(os.path.exists(p) for p in SYS_INC[:5] + [ARM64RT, KMLIB, KMDFLIB, TRACEWPP, SIGNTOOL, INF2CAT]): miss.append('Windows SDK and WDK packages (build\\get.py)')
    if not os.path.exists(LLVM + r'\bin\clang-cl.exe'): miss.append('LLVM (build\\get.py)')
    return miss


def rename(a, b):
    """a folder or file that was written a moment ago can still be held by a virus scanner: wait for it, up to a minute"""
    for i in range(120):
        try: return os.rename(a, b)
        except PermissionError:
            if i == 119: raise
            time.sleep(0.5)


def run(cmd, quiet=None):
    """Run a tool with a clean INCLUDE/LIB; returns its output without the echoed file name."""
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', env=dict(os.environ, INCLUDE='', LIB=''))
    return r.returncode, '\n'.join(l for l in (r.stdout + r.stderr).splitlines() if l.strip() and l.strip() != quiet)


def link(out, name, objs, libs, entry='FxDriverEntry', flags=LFLAGS_C):
    rsp = os.path.join(out, 'link.rsp')
    with open(rsp, 'w') as f: f.write('\n'.join(f'"{o}"' for o in objs + libs))
    sysf = os.path.join(out, name + '.sys')
    rc, t = run([LINK, f'/OUT:{sysf}', f'/PDB:{os.path.join(out, name + ".pdb")}', '/ENTRY:' + entry] + flags + ['@' + rsp])
    if rc: raise SystemExit(f'{name}: link failed\n{t}')
    return sysf
