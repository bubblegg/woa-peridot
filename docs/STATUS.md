# What works and what does not

State of 2 January 2027. Everything here was seen on the phone it was developed on: 512 GB, firmware `OS2.0.109.0.VNPEUXM`, Windows 11 26H2 (26300).

✅ works, ⚠️ works partly, ❌ does not work, ❔ not tried

| Feature | Description | State |
| --- | --- | :---: |
| CPU | 8 cores, all speeds, sleep states of the cores and of the whole chip | ✅ |
| Internal storage |  | ✅ |
| Display | 1220 x 2712, 60 and 120 Hz, brightness, off and on. The rate does not lower itself when nothing moves | ✅ |
| Touchscreen | the touch keyboard comes up when a text field is tapped | ✅ |
| GPU | Adreno 735: Direct3D 11 and 12 for ARM64, x64 and 32-bit programs. Vulkan and OpenCL for ARM64 and x64 programs only, Qualcomm's driver has no 32-bit version of them. Up to 1100 MHz. Under lasting load heat sets the limit (835 to 950 MHz seen) | ✅ |
| Ray tracing | not in Direct3D 12. Vulkan offers it, but gives wrong pictures: do not use it | ❌ |
| OpenGL | not in the driver. Microsoft's compatibility pack from the Store has not been tried | ❌ |
| Video | decoding of H.264, HEVC, VP9 and AV1, encoding of H.264 and HEVC | ✅ |
| Old 32-bit games that load for ever | `f6sector` lets them read this storage with its 4096-byte sectors. Tried with Just Cause 2 | ✅ |
| Games with anti-cheat | some refuse to run, because of test signing or because the phone has no TPM | ⚠️ |
| Speakers | at Xiaomi's level. Without Xiaomi's calculated speaker protection, so be careful with extreme volume boosters | ✅ |
| Earpiece | not as a sound output of its own. The proximity sensor uses it | ❌ |
| Microphones | the bottom and the top one, as one stereo microphone. Recording and playing at the same time works. Tried on one phone | ✅ |
| Analog USB-C headphones |  | ❔ |
| Wi-Fi | 2.4 and 5 GHz, comes up by itself, keeps the factory address. 6 GHz was not tried | ✅ |
| Bluetooth | audio and controllers work. Weaker reception while Wi-Fi is on. The radio used to hang after some starts; not seen in the last nine starts, cause unknown. If it happens, wait one or two minutes or restart the phone. Do not disable it in the device manager, that can make it stay away | ⚠️ |
| Side buttons | power and volume | ✅ |
| Battery | level and state | ✅ |
| Charging | fast charging works | ✅ |
| USB devices on the phone | keyboard, mouse, storage, hubs, also through a hub that charges at the same time | ✅ |
| Files on a PC | after a question on the phone. About 25 MB/s to the phone and 19 MB/s from it. Goes on when only the screen switches itself off; the power button ends a running copy | ✅ |
| Screen over USB-C | the phone's port cannot do it in Android either | ❌ |
| Accelerometer | with automatic screen rotation | ✅ |
| Gyroscope, compass | also orientation and tilt for apps. The compass needs to be moved around after a start before it is exact, as in Android | ✅ |
| Light sensor | automatic brightness (Settings > System > Display > Brightness). The sensor sits under the screen; a small helper takes the screen's own light away, as Android does. Measured on one phone with the screen 36 0f 0b | ✅ |
| Proximity sensor | this phone has no chip for it. As in Android, ultrasound from the earpiece and a microphone measure it, with the parts from your own Android. It reports *near* when the phone is lifted to the ear, not for a hand over a phone that lies on the table. It runs only while a program asks for it. Windows itself does nothing with it. Tried on one phone | ✅ |
| Temperature sensors | used to limit the speed | ✅ |
| Modern Standby | the whole chip sleeps: its main supply was off for 73 to 92 % of the time in sleeps of 8 to 11 minutes, with Wi-Fi connected. Wakes up at once with the power button. A timer of Windows (a scheduled task with "wake the computer") does not wake it in time, also without the sleep of the whole chip. The battery use of a whole night, and compared with Android, has not been measured | ✅ |
| Hibernation |  | ✅ |
| Fast Startup | with the sleep of the whole chip afterwards, too | ✅ |
| Mobile network | no calls, SMS or mobile data | ❌ |
| Cameras |  | ❌ |
| Fingerprint, NFC, GPS |  | ❌ |
| Vibration, flashlight, infrared | no drivers | ❌ |

## Has it been tested?
| Part | Tested |
| --- | --- |
| The drivers and the start image in daily use | yes, on one phone |
| **A complete installation with the window** | **yes, once**, on 29 December 2026: from an empty folder to a finished Windows, on that same phone, Android removed. It started with a backup made earlier |
| The kit builder | yes: from an empty folder it makes the same packages and the same start image as on that phone (but for dates and signatures) |
| A download that breaks off, a phone that goes off while room is made | only on the PC, with a made-up server and a made-up phone |
| Fetch tool | tools, Git, the graphics driver and Mu-Silicium downloaded for real; for the other files copies from earlier were used, with the same checksums |
| Files over USB | yes, on that phone, also asleep and awake again during a copy, and through hibernation (this needs `f6pmgl` 1.1.0.8 and the `f6files` that came with it: with the version before, hibernating with a PC on the cable ended in a blue screen, 0x9F). Hibernating in the middle of a copy has not been tried. Needs 2027.1.14 on a phone that was set up only with this project |
| Update without installing Windows again | yes, on that phone: two drivers and one setting, one restart, everything right afterwards. Not tried: a new start image, a new graphics driver, and a phone with a version before 2027.1.2 |
| Installing Microsoft's compiler from the window | no |
| Keeping Android next to Windows | only on files and a simulated phone |
| Recoveries | OrangeFox R12.0 only |
| Backup | done on that phone with an earlier version of the script |
| Tab *Tools* | full backup: yes, on that phone, which also has Windows on it. Single partitions: only with a made-up phone so far |
| Partition table | yes, also over a Windows that was there before; 256 GB only on files, with a made-up phone |
| Removing Windows again | only on files and a simulated phone |
| Other phones, other firmware, 256 GB | a few people are trying it on their phones. Not tested by us |

## Good to know
- **Interrupts stay on their core.** Windows normally moves them around; on this phone that can crash Qualcomm's hypervisor, which is signed and cannot be corrected.
  The setup switches it off. Do not switch it on again (`machine_setup.ps1` explains it).
- **Test signing** is needed because the drivers carry your own certificate. Some games with anti-cheat refuse to run because of that, or because the phone has no TPM.
- **Old 32-bit programs** can fail on storage with 4096-byte sectors. The file filter `f6sector` solves that for programs that read directly.
- The **USB numbers** of the file transfer (1209:0004) are test numbers of [pid.codes](https://pid.codes), until the project has its own.
- A **stuck start** after a crash happens now and then: hold *Power* for about 10 seconds.
