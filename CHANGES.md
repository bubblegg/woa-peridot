# Changes

The newest version is on top. The installer window reads the numbers here (tab *Update*).

## 2027.1.24
- **New tab *Tools*: save partitions of the phone without installing anything.** Either a full backup, or only the partitions you tick in a list with names, sizes and what they are for. One button ticks the calibration that only your phone has. Every file is compared with the phone, every run gets its own new folder, and nothing is overwritten. The phone has to be in the recovery; the tab can start it from fastboot.
- A full backup from this tab is the same as the one of step 2 and can be used there with *I already have one*.
- The backup shows how far it is while it copies the large partitions.
- By hand: `partition\save_partitions.ps1`. No driver changed.

## 2027.1.23- **The microphones work.** Windows shows the bottom and the top microphone as one stereo microphone. Recording and playing at the same time works. Driver `f6snd` 1.0.0.26.
- **Proximity sensor.** This phone has no chip for it. Like Android, the audio processor now sends ultrasound through the earpiece and listens with a microphone. Programs see a normal Windows proximity sensor. It reports *near* when the phone is lifted to the ear, and it runs only while a program asks for it. The parts for it come from your own Android backup; if a backup does not have them, everything else still works. Drivers `f6sns` 1.0.0.21 and `f6rpc` 1.0.0.11.
- New start image: it lets the audio processor fetch these parts.

## 2027.1.22
- **Automatic brightness is switched on by the installation and the update.** Windows itself leaves it off, so the light sensor did nothing after an update until somebody switched it on in Settings > System > Display > Brightness. It is switched on once; if you switch it off, later updates leave it off.

## 2027.1.21
- **The update no longer stops with "Inf2Cat failed: f6sns".** That happened with 2027.1.20 when the backup had another Android than the one this was made with: a file of the light sensor came out empty then. The phone itself was not changed by it. Just update again.
- **The light sensor no longer needs anything from Android's program for it.** How strongly the sensor sees the picture around it was measured on a phone instead. Your phone's own factory calibration is still used. If a backup does not have it, the usual values of this model are taken, so automatic brightness works with every backup. Driver `f6sns` 1.0.0.17.

## 2027.1.20
- **Light sensor and automatic brightness.** The sensor sits under the screen and also sees the screen's own light. A small helper (service `f6light`) looks at the picture right around the sensor, works out how much light the screen adds there and takes it away, as Android does. Nothing of the picture is kept or sent. It rests while the screen is off. Switch it on or off in Settings > System > Display > Brightness. Your phone's own factory calibration is taken from your backup. All three screen types are recognised by themselves. Driver `f6sns` 1.0.0.16.
- **New versions come faster and in the same window.** "Get the new version" and "Update the phone" fetch only the files that really changed. The window only opens again when the installer itself changed. "Update the phone" gets the newest version first and then goes on by itself.

## 2027.1.19
- **The phone no longer switches itself off so easily in heavy 3D.** In FurMark the graphics chip has peaks of a few hundredths of a second, far above its average (108.5 °C measured, average 93 °C),
  and our emergency switch-off at 110 °C was too close to them. It is at 115 °C now, still below the 120 °C at which the phone's own hardware cuts off. Speed and the heat brakes are the same as before.
  Tried on one phone: two runs with a fan, of 10 and 2 minutes, went through, but neither reached 110 °C, so the last proof is missing. New start image.
- **Wi-Fi no longer dies until the next restart because of our own driver.** Since 2027.1.12 the loader driver asked the Wi-Fi processor which voltage it needs. That processor only serves one caller, so after that it refused everything from the real Wi-Fi driver, its wake-up calls too. It stopped itself sooner or later, and switching Wi-Fi off and on failed until a restart. Now the loader only reads along when the Wi-Fi driver asks. Tried on one phone: off and on failed every time before, and works now.
- If Wi-Fi ever crashes again, the phone keeps the reason in `C:\f6woa\wifi_crash.txt`. Before, the restart wiped it out.
- Wi-Fi: chips that ask for less than 968 mV get their voltage too, as in Android. Before, they got none. Loader driver 1.0.6.5.

## 2027.1.18
- **Updating while Windows runs on the phone** no longer stops with a window "cannot copy qcdx11chpeum.dll" when the update brings a new graphics driver. Windows does not let even an administrator write to the folder for that file, so the update is now installed by Windows itself, as it already was with Mass Storage Mode. Programs that are open do not get in the way.
- **Battery for older programs.** Programs that ask for the battery the older way (WMI: `root\wmi`, classes such as `BatteryStatus`) get an answer. Windows' own display and newer programs had it already. Driver `f6pmgl` 1.1.0.9.
- **Power driver:** it had a door for administrators' tools that could only end in a blue screen, because the code behind it needs far more memory than Windows gives a driver. Such requests are refused now. Nothing used it in daily life. Power driver 1.0.8635.61.
- **Video:** the phone could crash in rare cases when a program closed a video, because the driver still used the closed stream for a moment. Fixed, together with three rarer cases of the same kind. Video driver 1.0.0.17. Damaged HEVC and AV1 videos that a player does not check itself can no longer hang it.
- **Video in programs:** a program that threw away a picture's memory in one thread while another one was still decoding could crash. Fixed. Pictures that are decoded into another program's memory no longer come too late, and memory smaller than the video is no longer written past its end. Graphics driver 31.0.148.63.
- **Recording and video calls:** when a program changed the picture size while encoding, the encoder could crash the program or send broken pictures. Fixed.
- **Touch screen:** the driver now shares the line to the power chip with the other drivers properly, sends a "finger lifted" again if Windows missed it, and no longer gives up when the touch chip does not answer for a while. Driver `f6touch` 1.3.0.1.
- **Files over USB:** copying to the phone no longer gets stuck when a virus scanner holds the new file for a moment. Files and folders with very long paths can be seen and copied; before, a new one could end the whole connection.
- **Gyroscope and compass.** Windows now has the phone's gyroscope, magnetometer, compass, orientation and tilt, next to the motion sensor that turns the screen. Apps and web pages can use them.
  The values come from the phone's own sensor hub, as in Android. Right after a start the compass says itself that it is not exact yet: move the phone around a little.
- All sensors, the motion sensor included, are now switched off while the screen is off. Before, a program that kept one open could use battery in standby.
- Updates are safer when they bring a start image: if it reads back wrong, it is written again, and if that does not help, the one from before is put back. Before, the phone could restart into a damaged one.
- Making room for Windows: if the phone goes off or the cable comes loose in the middle of writing the partition table, pressing the button again puts the old table back and goes on. Before, it refused. It also looks first whether every file of the backup has its full size.
- An installation or update no longer stops because another program has its log file open for a moment.
- Downloads go on where they stopped when the connection breaks off, also after the installer was closed. A damaged file is fetched again by itself.
- The installer asks only for the free space that is still needed: 30 GB for a first installation, about 4 GB for an update when everything is downloaded already.
- If the phone is unplugged while an update is sent to it, the installer says so at once. Sensor files that were only copied in part are completed.
- Sensor driver 1.0.0.12. No new start image.
## 2027.1.16
- **Screen type `n16t_42_02_0a`: made for the black screen after a start.** With 2027.1.15 the noise is gone there, but the screen stayed dark after a start until it was switched off and on
  with the power button. At a start the screen is still running when it gets its reset, and in that state it needs longer before it can be woken than after sleep. Now the driver looks
  whether the screen was running and only then waits 80 ms more.
- Tried on a phone with the type `n16t_36_0f_0b`: start, screen off and on, 60 and 120 Hz. Confirmed on a phone with `n16t_42_02_0a` on 2 January 2027. Only the graphics driver is new (31.0.148.60).
## 2027.1.15
- **Screen type `n16t_42_02_0a`: the noise should be gone.** The screen gets its picture compressed and needs a table that says how to unpack it. Android sends that table every time the
  screen is switched on, the graphics driver did not. The other two types have the full table in their own set-up, this one only has a summary: once it had slept or had a reset, it
  could not unpack the picture any more. Since 2027.1.11, which added the reset, that happened at every start. Now every screen gets the table, as in Android.
- The reset now comes at the same moment as in Android, when the data lines to the screen are already up.
- Tried on a phone with the type `n16t_36_0f_0b`. For the other two the data sent to the screen was checked on the PC; they are not confirmed on a phone yet.
  Needs the new start image and the graphics driver 31.0.148.59, the update brings both. If you see nothing but noise: update
  [through Mass Storage Mode](docs/INSTALL.md#update-through-mass-storage-mode), the phone's start menu does not need this driver.

## 2027.1.14
- **The PC sees the phone while Windows runs.** On a phone that was set up only with this project, *Show files* never came up and *Look at the phone* found nothing: Windows needs a few more
  USB settings than the setup made. They come with every update. If your PC does not see the phone yet, take the way [through Mass Storage Mode](docs/INSTALL.md#update-through-mass-storage-mode) this once.

## 2027.1.13
- **The normal update works through Mass Storage Mode, too.** The tab *Update* sees by itself whether the phone runs Windows, shows its storage or is in fastboot. Then it puts the update straight
  into the phone's Windows, without *Show files* and without the repair: no driver is switched off, and what the phone has already is left out. [How it goes](docs/INSTALL.md#update-through-mass-storage-mode).

## 2027.1.12
- **The whole chip sleeps now.** In standby the main supply of the chip goes off and the memory goes to sleep, no longer only the cores. Needs the new start image, `f6pep` and `f6load`;
  the update brings all three. It also works after hibernation and Fast Startup. Tried on one phone. If it makes trouble: [how to switch it off](docs/INSTALL.md#if-something-goes-wrong).
- The Wi-Fi processor gets the sleep signals and the voltage that Android gives it, with the value that each phone's own chip asks for, and again after hibernation.

## 2027.1.11
- **The screen gets a reset every time it is switched on, as in Android.** Without it the screen type `n16t_42_02_0a` came back with noise at full brightness after the screen was off,
  and after Fast Startup. Tried on a phone with the type `n16t_36_0f_0b`; on the other two types it is not confirmed yet. Comes with the graphics driver 31.0.148.55.

## 2027.1.10
- **Copying and repairing find the phone's storage more safely.** While the PC took in the phone's many partitions, their numbers could still change, and the repair stopped with
  `No MSFT_Partition objects found`. The two partitions are now found by their place and size every time, and the installer waits until the storage has settled.

## 2027.1.9
- **Phones whose Android ran from system b.** Android has two systems, a and b, in the same space. The kit builder always read the table of system a. If system b was in use,
  that table is outdated, and building ended with `unpack_from requires a buffer`. Now the system in use is read, and only one that can be read completely is taken.
- More ways in which changed systems store their files are read (ext4 with small folders inside their own entry, the block lists of ext2 and ext3). Firmware that a changed
  system keeps in another place is found there.
- If something in the backup cannot be read, everything that is wrong is said at once, in plain words.

## 2027.1.8
- **A backup that was broken off is noticed and completed.** The largest file, `super.img`, is copied last. When the copying stopped in the middle, the check still said
  "BACKUP OK", and building the drivers ended later with `unpack_from requires a buffer`. Now every file is compared with the size in the phone's own partition table, and
  *Repair the phone* first fetches what is missing from the phone, also when it is divided for Windows already.

## 2027.1.7
- **Downloading the parts shows its progress to the end.** The last and largest part (the UEFI source, about 1.5 GB) ran without a sign of life and looked stuck after
  the graphics driver. A download that was broken off goes on where it can, and one that stands still is given up instead of waiting for ever.
- **Closing the window during a step is fine now:** opened again, it follows the step that is still running. Before, it crashed when the same step was started again.

## 2027.1.6
- **A phone that fell to slot b is set back to slot a by itself**, when installing and when repairing, and slot a is marked as good again. Before, the installer stopped
  there.

## 2027.1.5
- **The installer looks for new versions by itself** every time it opens, also before a first installation, and gets them with one button. You never have to
  download it again.
- **Repair through fastboot or the recovery:** a tick in the tab *Update* brings all drivers, settings and start files anew, also when Windows does not start any
  more. Windows, programs and files stay.
- Backups of phones whose system partitions are ext4 instead of erofs work now ("owner_files.py failed ... AssertionError").

## 2027.1.4
- **All three screens of the Poco F6 are supported.** The phone was built with `n16t_36_0f_0b`, `n16t_42_02_0a` and `n16t_42_0a_0c`; until now only the first one worked.
  The start image asks the phone's boot loader which one is there and uses the description that belongs to it. Tested so far: `n16t_36_0f_0b`.
- **Touch also works with the second touch chip**, Goodix GT9916R (touch driver 1.3.0.0). The driver finds out by itself which chip the phone has.

## 2027.1.3
- **One file to download:** the installer is now a release of its own, `F6-Windows-Installer.zip`.
- The installer says at once when its folder is in a place where the build tools cannot work, and when it was opened without unpacking the ZIP.

## 2027.1.2
- **New: update without installing Windows again.** The installer window has a tab *Update*. It shows what is installed on the phone, looks for a newer version on
  GitHub, and brings only what changed. Programs and files stay, the phone restarts once.
- The installer opens a step only when the result of every step before it is really there.
- Files over USB: tells the window on the PC which drivers the phone has.

## 2027.1.1
- Hibernation with a PC on the cable no longer ends in a blue screen (USB-C driver 1.1.0.8 and the file transfer program belong together).

## 2026.12.31
- First public version.
