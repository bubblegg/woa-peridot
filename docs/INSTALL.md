# Installing

> [!WARNING]
> **This was developed and tested on one phone** ([what was tested](STATUS.md)); a few people are trying it on theirs. You are
> a tester: take only a phone you can do without, and please [report](../CONTRIBUTING.md) how it went.
>
> **All apps, photos and files on the phone are deleted.** Copy what you want to keep to another place first; the backup below does not contain them.
> **Never lock the bootloader again** while anything of this is on the phone: that can make it unusable.

**You need:** a Poco F6 (peridot) with unlocked bootloader and Xiaomi's original system in slot a, a USB data cable, a PC with Windows 11, the
[platform-tools](https://developer.android.com/tools/releases/platform-tools) (`adb`, `fastboot`), a custom recovery for peridot, and a
**Windows 11 ARM64 image, version 26H2 (build 26300 or newer)**. Older versions do not work with the graphics driver.

**The easy way is the installer**, a window that does all of this: [download it](https://github.com/bubblegg/woa-peridot/releases/latest/download/F6-Windows-Installer.zip),
unpack it into a folder with a short path and without spaces, for example `C:\F6`, and open `Install.cmd`. A step opens only when everything before it is really done. The steps below are the same by hand.

`installer\prepare.ps1` puts `adb` and `fastboot` into `work\platform-tools`. Put that folder into your PATH, or name the programs with `-Adb` and `-Fastboot`.

**How to get into fastboot:** hold *Volume Down* while the phone starts.

## 1. Back up the phone
1. Install a custom recovery that gives the PC root access. OrangeFox R12.0 is the one used here; others such as TWRP should work too but have not been
   tried. The scripts test yours before they change anything. Xiaomi's own recovery does not work. Install it as described on its page and start it (hold *Volume Up* while the phone starts). Connect the phone to the PC.
2. Save every partition:

   ```
   powershell -ExecutionPolicy Bypass -File partition\backup.ps1 -Out D:\f6_backup
   ```

   About 11 GB. Every copy is compared with the phone. It must end with `BACKUP COMPLETE`.
3. **Copy the folder to a second place.** It holds your phone's own calibration and radio data. If they are lost, nobody can replace them. Keep them
   private: they identify your phone.

### Save single partitions
The tab **Tools** of `Install.cmd` does the same backup at any time, or saves only the partitions you tick. It needs nothing but adb and fastboot, which it fetches by itself (8 MB).
The phone has to be in the recovery. Each run makes a new folder; nothing is overwritten. Your apps, photos and files, and the Windows partition, are not included.

- **Windows starts by itself on the phone?** The recovery needs Android's start image and cannot start as it is. Bring the phone to fastboot and press *Start the recovery*: the tab
  asks, and writes Android's start image from your backup. Windows then does not start until you bring it back with the tab **Update** and the tick **Repair**.
- A full backup of a phone that is divided for Windows already cannot be used for installing. Keep the one from before.

By hand, with the phone in the recovery:

```
powershell -ExecutionPolicy Bypass -File partition\save_partitions.ps1 -Out D:\f6_parts -Only "boot_a,persist,gpt"
powershell -ExecutionPolicy Bypass -File partition\save_partitions.ps1 -Out D:\f6_backup2 -All
```

`gpt` stands for the partition tables of all storage units.

## 2. Build your kit
See [BUILD.md](BUILD.md). You get a folder, here `D:\f6_kit`.

## 3. Make room for Windows
Start the recovery again. First only look (this changes nothing):

```
powershell -ExecutionPolicy Bypass -File partition\partition.ps1 -Backup D:\f6_backup -WindowsGB 200 -Check
```

If it says `Everything is ready`, run it without `-Check`. It asks you to type `ERASE` and reads the result back.

The command needs your choice, also together with `-Check`:
- `-WindowsGB 200`: Android stays, empty like a new phone, and Windows gets 200 GB (at least 64; at least 24 stay for Android). The table has only one free
  place, so the partition `rawdump`, which only takes memory dumps after a crash, becomes the start partition. Before Android's first start, format the
  data partition in the recovery. To change over between the two you need the PC for now.
- `-RemoveAndroid`: Windows gets everything.

## 4. Copy Windows
In a PowerShell **as administrator**, with the phone in fastboot:

```
powershell -ExecutionPolicy Bypass -File D:\f6_kit\setup\install.ps1 -Iso D:\Windows11_arm64.iso
```

The script starts the phone with your `boot.img` and tells you when to **keep pressing Volume Up**. Choose *Mass Storage Mode* on the phone. The
rest runs by itself and takes 10 to 30 minutes. Keyboards, time zone and formats are taken from your PC, the language from the Windows image. It must end with `ALL STEPS DONE`.

## 5. Install Windows
Hold *Power* for about 10 seconds until the phone restarts, and keep holding *Volume Down* until fastboot appears. Then:

```
powershell -ExecutionPolicy Bypass -File D:\f6_kit\setup\make_permanent.ps1 -Backup D:\f6_backup
```

It starts the recovery, writes your `boot.img` in place of Android's start image (which is in your backup), marks it as good, and starts Windows. Without that mark
the phone gives up on a start image after 7 starts, so do not just flash it with fastboot. From now on the phone starts Windows by itself. The recovery no longer
starts, because it needs Android's start image (way back: see below).

**Now leave the phone alone for about 10 minutes.** It installs its drivers in three stages, restarts after each one and shows what it is doing. Touch works after
the second stage, the full picture after the third. It is finished when the window on the phone says `DONE`.

Afterwards:
- **Set a password** (*Settings > Accounts > Sign-in options*). The setup made an administrator called "User" without one.
- Turn off driver updates by Windows Update, so that these drivers are not replaced.

## 6. Check
Double-click `C:\f6woa\setup\check.cmd` on the phone. It changes nothing and says for every point whether it is right.

## Files between the phone and a PC
Connect the phone to a PC with a USB cable. The phone asks **Show your files to the PC?** Tap **Show files**, and `Poco F6` appears in the PC's Explorer under
*This PC*, like Android with *File transfer*. The PC needs no program for it. Until you agree the PC sees an empty phone, and it asks again with every new cable.

- `My files` holds your desktop, documents, downloads, music, pictures and videos, `Drive C` everything that your account may open.
- The phone has to be awake and signed in. While the files are shown it does not fall asleep by itself.
- The power button still puts it to sleep, and for the PC that is a pulled cable: a copy that was running stops, start it again. After waking the phone asks again.
- You do not want it: run `C:\f6woa\setup\file_transfer.ps1 -Remove` as administrator and restart. Without `-Remove` it puts it back.

## If something goes wrong
| What you see | What to do |
| --- | --- |
| A download breaks off | start the step again, it goes on where it stopped |
| The phone went off, or the cable came loose, while room was made for Windows | start the recovery again and press the same button again. It puts the old table back if the new one was only written in part, and goes on |
| Phone stuck at the logo or a blue screen | hold *Power* for about 10 seconds, then fastboot and `fastboot boot boot.img` again |
| The log says `STOPPED: stage ...` | the setup gave up after two tries, so the phone cannot restart for ever. Look at the last driver named in `C:\f6woa\setup.log` and report it |
| Windows does not start after an update or a broken driver | tab **Update**, tick **Repair** (see [Repair](#repair)). Windows, programs and files stay |
| Windows does not start at all | `fastboot boot boot.img`, press *Volume Up*, *Mass Storage Mode*: the PC sees the Windows partition and you can read `f6woa\setup.log` |
| Trouble only after the phone slept (no Wi-Fi, no USB, it does not wake up) | switch the sleep of the whole chip off: `reg add HKLM\SYSTEM\CurrentControlSet\Services\qcpep_8480\Parameters /v ChipSleep /t REG_DWORD /d 0 /f` as administrator, and restart. The phone then sleeps as before 2027.1.12 and uses more battery. Please report it. Delete the value to switch it on again |
| A setting is wrong in the check | run `C:\f6woa\setup\machine_setup.ps1` as administrator; it only changes what is wrong |
| You want to put the kit there again | `install.ps1 -OnlyKit` keeps Windows and your files |

**Never install Qualcomm's own package `qcglink7280`** (for example from a driver collection). With its settings this phone resets without a word.

## Back to Android
1. If you did step 5: `fastboot flash boot_a D:\f6_backup\boot_a.img`
2. Start the recovery and run `partition\partition.ps1 -Backup D:\f6_backup -Undo`. This deletes Windows.
3. Start the recovery once more and format the data partition (OrangeFox and TWRP: *Format data*). Android starts like a new phone.

Only the first step was used here. The undo step was tested on files, not on a phone. If it does not help, Xiaomi's official fastboot package for exactly your
version restores everything. Do not let its tool lock the bootloader (`clean all`, not `clean all and lock`).

## Updates
Windows, your programs and your files stay. Open `Install.cmd` and choose the tab **Update**.

**No such tab?** Then your installer is older than 2027.1.2. Download the new one once, and copy everything in it over your old folder. Do not delete the
folder `work` or your backup in it: they hold your certificate, and the backup of your phone that nobody can replace. From then on the tab does it:

1. The installer looks on GitHub for a newer version by itself every time it opens (it only reads the list of versions there, nothing about you is sent).
   If there is one, *Get the new version* brings it into this folder; your backup, certificate and parts stay. (In a clone made with git it runs `git pull`.)
   **Look on GitHub** asks again and shows what is new.
2. Connect the phone with Windows running, tap **Show files** on it, and press **Look at the phone**. The list shows every driver: what the phone has, what this
   version has, and what needs an update. A phone with a version before 2027.1.2 cannot tell yet; it gets everything and leaves out by itself what it has.
3. Choose the backup of this phone if it is not set. The drivers are built with its keys.
4. **Update the phone** builds only what is needed and sends it. On the phone tap **Install now** and then **Yes**. (Versions before 2027.1.2 do not ask: open
   `Downloads`, `F6_update_...` and start `UPDATE`.) The phone restarts once, checks itself for about two minutes, and the window shows the result
   after you have tapped **Show files** once more.

New drivers are only registered and run from that restart on, the running ones are never stopped. Nothing is replaced by something older. A new start image is
written only when the version brings one, and only over the one of the kit before. What happened is in `C:\f6woa\update.log`.

### Update through Mass Storage Mode
For a phone that the PC does not see while Windows runs. It is the same update, only the way to the phone is another one. Windows, programs, files and accounts stay.

1. Bring the phone to Mass Storage Mode: keep pressing *Volume Up* while the logo shows, and choose *Mass Storage Mode* in the menu. Or bring it to fastboot (hold *Volume Down* while it
   starts): the installer then starts it from there and tells you when to press *Volume Up*.
2. Tab **Update**: under *Phone* it says *In Mass Storage Mode* or *In fastboot*. Leave **Repair** unticked and press **Update the phone**. Windows on the PC asks for permission, because
   the phone's storage is written directly.
3. When the window says so, hold *Power* for about 10 seconds until the phone restarts, then let go. It installs the update before the sign-in, shows each step and restarts once by itself.
4. Unlock the phone and tap **Show files**, then the window shows the result. If the PC still does not see the phone, double-click `C:\f6woa\setup\check.cmd` on the phone instead.

Was the phone hibernated, what was still open there is lost. By hand: `setup\install.ps1 -Update -Fastboot <fastboot.exe> -Adb <adb.exe> -Backup <folder>` from a complete kit, as administrator.

### Repair
For a phone whose Windows does not start any more, or when an update went wrong. Windows, programs, files and accounts stay; what was still open is lost.

1. Tab **Update**, tick **Repair**, choose the backup of this phone. Bring the phone to fastboot (hold *Volume Down* while it starts) or to the recovery.
2. **Repair the phone** builds a complete kit and starts the phone with its start image. Keep pressing *Volume Up* and choose *Mass Storage Mode* when the window says so.
   Windows on the PC asks for permission, because the phone's storage is written directly.
3. When the window says so, hold *Power* for about 10 seconds and keep holding *Volume Down* until fastboot appears. Then leave the phone alone for about 5 minutes:
   it shows each step on its screen, restarts once or twice by itself and checks itself.

All drivers of this project are switched off first, so Windows starts even if one of them is broken, and then puts the new ones in by itself. A driver that is newer than
the one in the kit stays. By hand: `setup\install.ps1 -Repair -Fastboot <fastboot.exe> -Adb <adb.exe> -Backup <folder>` from a complete kit, as administrator.
The result is in `C:\f6woa\update.log`. A Windows that was damaged itself cannot be repaired this way.
