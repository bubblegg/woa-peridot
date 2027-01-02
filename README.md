# Windows 11 on the Poco F6

A full Windows 11 on ARM for the Xiaomi Poco F6 (peridot, Snapdragon 8s Gen 3), with an installer that leads you through all of it.

<p align="center"><img src="docs/pictures/phone.png" alt="A Poco F6 with Windows on ARM on its screen" width="720"></p>

<p align="center">
  <a href="https://github.com/bubblegg/woa-peridot/releases/latest/download/F6-Windows-Installer.zip"><img src="https://img.shields.io/badge/Download%20the%20installer-2F6FED?style=for-the-badge" alt="Download the installer" height="44"></a><br>
  <a href="CHANGES.md">What is new</a> &nbsp;·&nbsp; <a href="#easy-install">Easy install</a> &nbsp;·&nbsp; <a href="#update">Update</a> &nbsp;·&nbsp; <a href="#what-works-and-what-does-not">What works</a>
</p>

> [!WARNING]
> This is a hobby port. **Installing deletes everything on the phone.** Everything was developed on **one phone**.
> Windows runs with test signing on, which weakens its protection against malicious drivers. **Never lock the bootloader again** while Windows is on the phone.
>
> **You do this at your own risk.** Nobody involved in this project is responsible for bricked or damaged phones, lost data, or anything else that goes wrong.
> There is no warranty of any kind. If you are not sure, don't install it.

## Easy install
**You need**
- a Poco F6 with an **unlocked bootloader** and a custom recovery ([OrangeFox](https://orangefox.download) or TWRP for peridot)
- a PC with Windows 11 (x64), 30 GB of free space and a USB data cable
- the **Windows 11 ARM64 image** from [Microsoft](https://www.microsoft.com/software-download/windows11arm64), version 26H2 or newer

**Then**
1. **[Download the installer](https://github.com/bubblegg/woa-peridot/releases/latest/download/F6-Windows-Installer.zip)** and unpack it into a folder with a short path and without spaces, for example `C:\F6`.
2. Open **`Install.cmd`**. Windows may warn you, because the file is not signed: *More info*, *Run anyway*.
3. Choose the Windows image and follow the seven steps.

<p align="center"><img src="docs/pictures/install.png" alt="The installer window: seven steps on the left, here the choice of how much space Windows gets" width="760"></p>

| Step | What the window does |
| --- | --- |
| 1. Get ready | fetches `adb`, `fastboot` and its other tools |
| 2. Back up the phone | saves the phone's own firmware and calibration, about 11 GB. You have a backup already? Use that one |
| 3. Get the parts | downloads the official drivers and compilers, about 2.8 GB, and checks every file |
| 4. Build your kit | makes drivers and a start image that fit your phone |
| 5. Make room | you choose: share the space with Android, or give Windows everything |
| 6. Copy Windows | 10 to 30 minutes |
| 7. Install Windows | the phone sets itself up in about 10 minutes and says `DONE` |

A step opens only when everything before it is really done, and the window asks before it deletes anything. You want to do it by hand, or something went wrong?
[INSTALL](docs/INSTALL.md) has every step with its commands, help for problems, and the way back to Android.

## Update
Windows is on the phone already? Open `Install.cmd` and choose the tab **Update**. It shows what your phone has and brings only what changed. You never have to download the
installer again: every time it opens it looks here for a newer version, and gets it with one button. Windows does not start any more? The tick **Repair** in the same
tab brings all drivers anew through fastboot or the recovery. Windows, your programs and your files stay, and the phone restarts once. Your installer has no such tab? [Do this once](docs/INSTALL.md#updates).

<p align="center"><img src="docs/pictures/update.png" alt="The tab Update: the drivers on the phone next to those of this version" width="760"></p>

## Save partitions
The tab **Tools** saves partitions of the phone to the PC, without installing anything: a full backup (about 11 GB), or only the ones you tick, such as the start image or the
calibration. Every file is compared with the phone. The phone has to be in the recovery. [More](docs/INSTALL.md#save-single-partitions)

## What works and what does not✅ works, ⚠️ works partly, ❌ does not work, ❔ not tried

| Feature | Description | State |
| --- | --- | :---: |
| Graphics | Adreno 735: Direct3D 11 and 12 for ARM, x64 and 32-bit programs, Vulkan and OpenCL for 64-bit programs | ✅ |
| Video | decoding and encoding in hardware, 4K at 60 plays smoothly | ✅ |
| Screen and touch | 60 and 120 Hz, brightness, automatic rotation, touch keyboard that comes up by itself | ✅ |
| Sensors | rotation, gyroscope, compass, light (automatic brightness), proximity | ✅ |
| Speakers and microphones | both speakers, both microphones in stereo | ✅ |
| Wi-Fi | 2.4 and 5 GHz | ✅ |
| Bluetooth | audio and controllers. Weaker reception while Wi-Fi is on | ⚠️ |
| USB-C | hubs, keyboard, mouse, storage | ✅ |
| Files on a PC | the phone appears in the PC's Explorer, like *File transfer* on Android | ✅ |
| Charging | fast charging works | ✅ |
| Sleep and hibernation |  | ✅ |
| Android next to Windows | the installer offers it, but nobody has tried it on a phone yet | ❔ |
| Games with anti-cheat | some refuse to run, because of test signing or the missing TPM | ⚠️ |
| OpenGL | not in the driver | ❌ |
| Earpiece | not as a sound output | ❌ |
| Mobile network | no calls, SMS or mobile data | ❌ |
| Cameras |  | ❌ |
| Fingerprint, NFC, GPS, vibration |  | ❌ |
| Screen over USB-C | the phone's port cannot do it in Android either | ❌ |

The full table and what was tested: [docs/STATUS.md](docs/STATUS.md).

## Why does it build a kit instead of offering ready files?
Many parts belong to Qualcomm, Xiaomi and Microsoft, and we may not pass them on. So the installer holds only our own code and small patches. It fetches the
official parts from their makers, checks them, and takes your phone's own firmware out of your backup. The kit fits only your phone: never give it to anybody.
[BUILD](docs/BUILD.md) describes this part.

## What is in here
| Folder | Content |
| --- | --- |
| `installer/` | the window behind `Install.cmd` |
| `build/` | fetch tool, kit builder, compiler settings, list of the driver packages |
| `drivers/` | our drivers and the scripts that adapt official ones |
| `owner/` | takes firmware, calibration and keys out of your own backup |
| `partition/` | backup, saving single partitions, partition table, way back |
| `setup/` | installer (PC), setup and check (phone) |
| `uefi/` | start image: our additions to [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) |
| `vendor/` | patches for three settings files of Qualcomm |

Licences and credits: [NOTICE.md](NOTICE.md). Reports and changes: [CONTRIBUTING.md](CONTRIBUTING.md). Not affiliated with Xiaomi, Qualcomm or Microsoft.
