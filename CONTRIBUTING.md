# Contributing

The most useful thing right now: a report from **another Poco F6**, above all of a complete installation by the guide, whether it worked or not.

**A good report** names the firmware version, storage size, Windows build, the step where it stopped, and has the output of `C:\f6woa\setup\check.cmd` and the end
of `C:\f6woa\setup.log`.

**Never post or commit**
- files of Qualcomm, Xiaomi or Microsoft, changed or not, and no finished kit;
- your backup or parts of it (`persist`, `modemst1`, `modemst2`, `fsg`, `fsc` identify your phone), `batt_key.h`, or the packed `f6wlan.inf` (it holds your network address);
- private keys of certificates;
- memory dumps or full logs you have not looked at. They can contain user and network names, serial numbers and addresses.

**Changes**
- One topic per pull request. Say what you tested, on which firmware and Windows build.
- Fix the cause. No timers, retries or disabled checks that only hide a problem.
- Do not read or write chip registers that neither Android nor this code uses already: many of them reset the phone at once.
- After changing a patched settings file, make a new patch with `build/f6delta.py` and look at its size: it must hold your change, not a copy of the file.
