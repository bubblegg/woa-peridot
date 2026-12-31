# Windows 11 on the Poco F6 (peridot, Snapdragon 8s Gen 3 / SM8635)

Sources, patches and scripts for a complete Windows on ARM (WoA) setup on the Xiaomi Poco F6: start image, drivers, installer.

**There are no ready files to download here.** Many parts belong to Qualcomm, Xiaomi and Microsoft, and we may not pass them on. This
repository holds our own code and small patches. One command fetches the official parts, checks them, takes your phone's own
firmware out of your backup, and builds a *kit* that fits your phone.

> [!WARNING]
> This is a hobby port. **It deletes everything on the phone, and Android is gone until you undo it.** You need an unlocked bootloader. Windows
> runs with test signing on, which weakens its protection against malicious drivers. Everything was developed on **one phone**, and
> **nobody has installed it on a second one yet.** Please read [docs/STATUS.md](docs/STATUS.md) first.

## What works
| | |
| --- | --- |
| **Graphics** | Adreno 735 with Direct3D 11 and 12, Vulkan and OpenCL, for ARM, x64 and 32-bit programs. 60 and 120 Hz |
| **Video** | hardware decoding and encoding, 4K at 60 plays smoothly |
| **Screen** | touch, brightness, automatic rotation, touch keyboard that comes up by itself |
| **Wi-Fi, Bluetooth** | Wi-Fi 6E chip with 2.4 and 5 GHz (2.4 Gbit/s link), Bluetooth with audio and controllers |
| **Sound** | both speakers |
| **USB-C** | hubs, keyboard, mouse, storage, charging (up to 46 W seen) |
| **Connection to a PC** | the phone's files in the PC's Explorer over USB, like *File transfer* on Android |
| **Power** | battery display, sleep states of all cores, hibernation, temperature protection |

**Not there:** mobile network, cameras, microphones, earpiece, fingerprint reader, NFC, GPS, a screen over USB-C (the phone's port cannot do that in Android either).

## How it goes
1. Unlock the bootloader and install a custom recovery (OrangeFox or TWRP for peridot).
2. Get a Windows 11 ARM64 image, version 26H2 or newer.
3. Download this repository into a folder with a short path and at least 30 GB of space, and open **`Install.cmd`**.

The window leads through seven steps: it fetches its tools and the official drivers, backs your phone up, takes the firmware out of that backup, builds your
kit, lets you **choose how much space Windows gets** (or remove Android), and installs Windows. It asks before it deletes anything.

Everything can be done by hand too: [INSTALL](docs/INSTALL.md) and [BUILD](docs/BUILD.md) describe the same steps with their commands.

## What is in here
| Folder | Content |
| --- | --- |
| `installer/` | the window behind `Install.cmd` |
| `build/` | fetch tool, kit builder, compiler settings, list of the driver packages |
| `drivers/` | our drivers and the scripts that adapt official ones |
| `owner/` | takes firmware, calibration and keys out of your own backup |
| `partition/` | backup, partition table, way back |
| `setup/` | installer (PC), setup and check (phone) |
| `uefi/` | start image: our additions to [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) |
| `vendor/` | patches for three settings files of Qualcomm |

Licences and credits: [NOTICE.md](NOTICE.md). Reports and changes: [CONTRIBUTING.md](CONTRIBUTING.md). Not affiliated with Xiaomi, Qualcomm or Microsoft.
