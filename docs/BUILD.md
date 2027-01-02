# Building your kit

You need a PC with **Windows 11 (24H2 or newer), x64**, about 30 GB of free space for backup, downloads and kit, and the finished backup of your phone
([INSTALL, step 1](INSTALL.md#1-back-up-the-phone)). Run all commands in PowerShell, in the folder of this repository.

## 1. Tools

```
powershell -ExecutionPolicy Bypass -File installer\prepare.ps1
```

This puts `adb`, `fastboot` and Python into the folder `work` and tells you whether Microsoft's compiler is missing. If it is, run the same command with
`-Compiler` in a PowerShell as administrator: it starts Microsoft's own installer for the free "Build Tools" with just the parts needed (x64/x86, ARM64 and
ARM64EC compilers and the Spectre-mitigated libraries, about 3 GB). That part has not been tried on a PC without a compiler yet.

The commands below use `work\python\python.exe`; a Python 3.12 or 3.13 of your own from python.org is fine too.

## 2. Everything else

```
work\python\python.exe -I build\get.py
```

It shows each file with size, source and licence, asks once, downloads, and compares every checksum. A wrong file is thrown away. Broken off? Start it again, it goes on where it stopped. Together about 2.8 GB:

| What | From |
| --- | --- |
| Windows SDK and WDK | Microsoft (NuGet) |
| LLVM | LLVM project |
| Git | Git for Windows |
| Qualcomm's driver packages | [WOA-Project/Qualcomm-Reference-Drivers](https://github.com/WOA-Project/Qualcomm-Reference-Drivers) |
| Graphics driver for the Adreno X1-45 | [Dell](https://www.dell.com/support/home/drivers/driversdetails?driverid=5njdy), driver 5NJDY. Its installer is never started, only unpacked |
| Mu-Silicium (UEFI source) | [Project Silicium](https://github.com/Project-Silicium/Mu-Silicium) |

If you have some of the files already, name their folder: `build\get.py --have D:\Downloads`.

## 3. Your certificate (once)

```
powershell -ExecutionPolicy Bypass -File build\make_cert.ps1
```

Windows only loads drivers that are signed. This makes a certificate of your own, and your phone will trust only that one. The private key stays on
your PC and cannot be exported.

## 4. The kit

```
work\python\python.exe -I build\kit.py --backup D:\f6_backup --country DE --out D:\f6_kit
```

- `--backup`: the folder of your backup. Firmware, calibration and keys come from there.
- `--country`: two letters of the country you use the phone in. It decides which Wi-Fi channels and how much power are allowed.

After one to five minutes you have a folder with `boot.img`, 31 driver packages and the setup. The builder stops with a clear message when something
does not fit; it never leaves a half-finished kit.

> [!CAUTION]
> **Never publish or pass on the kit.** It holds files of Qualcomm, Xiaomi and Microsoft, and your phone's own keys and network address. It does not
> fit another phone anyway.

### Other versions of the phone
Made and tested with the firmware **`OS2.0.109.0.VNPEUXM`** (HyperOS 2, Android 14, Europe). Others may well work, but have not been tried.
- Windows uses the firmware of **slot a**. A phone that fell to slot b is set back by itself, also by the repair (`setup\slot.ps1`), if slot a worked on it before.
- Wi-Fi board file: the kit uses `bd_n16tgl.elf` (global model). Phones for other countries have another one in the same place; choose it
  with `--board`.
- Storage: the numbers come from your phone's own partition table. Only the 512 GB model was tried.

## Changing something
- **Every change of a driver or of the start image needs a new version**, otherwise no phone gets it in an update. `python -I build\sources.py --set` finds what
  changed and raises the numbers; the kit is not built before. Describe the change in [`CHANGES.md`](../CHANGES.md) under a new version of the project.
- **A start image of your own on your phone:** set the number `KeepBoot` = 1 in `HKLM\SOFTWARE\F6WoA` on the phone. Updates and repairs then never replace it.
- **No release per version.** Push to `main`: every installer finds the new version there by itself. There is one release, `installer`, with one file for
  people who start; GitHub replaces that file with every new version ([installer.yml](../.github/workflows/installer.yml)). It holds exactly what is in this repository, no kit and no files of other makers.
- A small kit for a phone that has this Windows: `python -I build\kit.py --update f6snd f6sns --no-boot --backup ... --country ... --out ...`
- One driver: `python -I build\kit.py --only f6snd --backup ... --country ... --out ...` builds just that package.
- Versions and the order of installation: [`build/packages.json`](../build/packages.json).
- A patch for an official settings file: `python -I build\f6delta.py make <original> <changed> <patch>`.
- The start image alone: `uefi\build_uefi.ps1 -Out boot.img`. What we add and why is at the top of that script.
- The drivers write logs when the folder `C:\f6dev\logs` exists on the phone.
