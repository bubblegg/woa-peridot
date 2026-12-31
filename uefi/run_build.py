"""Starts Mu-Silicium's own build_uefi.py. Its only use of "make" is the tiny start code (BootShim); those two commands are run here, so that no make program is needed."""
import runpy, subprocess, sys

real = subprocess.run


def run(cmd, *a, **k):
    if isinstance(cmd, list) and cmd[0] == 'make':
        r = real(['clang', '--target=aarch64-linux-gnu', '-c', 'BootShim.S', '-o', 'BootShim.elf', *['-D' + d for d in cmd[1:]]], *a, **k)
        return r if r.returncode else real(['llvm-objcopy', '-O', 'binary', 'BootShim.elf', 'BootShim.bin'], *a, **k)
    return real(cmd, *a, **k)


subprocess.run = run; sys.path.insert(0, '.'); sys.argv = ['build_uefi.py'] + sys.argv[1:]; runpy.run_path('build_uefi.py', run_name='__main__')