# Runs on the phone: brings newer drivers and settings onto a phone that has this Windows already. Programs, files and accounts stay. Log: C:\f6woa\update.log
#   (nothing)   from a folder Downloads\F6_update_..., where the PC put it as install.ps1 together with package.zip (started by UPDATE.cmd, as administrator): unpacks it and goes on with
#   -Install    compares, installs what is newer, restarts the phone once
#   -After      the task after that restart: checks the phone and says so to the PC
#   -Look       with -Install: only says what it would do
#   -Repair     with -Install: the PC has switched the drivers off (install.ps1 -Repair), and Windows' setup runs this before the sign-in. Every driver is put in again, except newer ones, which
#               are only switched on. Most devices are not there without the power driver; they get their new driver all the same. A second part after one more restart is only needed
#               when a device has no driver at all, or a package without a device of its own is missing
#   -FromPC     with -Install: the PC has put this update into the phone's storage (install.ps1 -Update), and Windows' setup runs it before the sign-in. Otherwise a normal update
# The running drivers are never stopped: each new one is only registered for its device and runs from the next start on. Swapping the graphics driver while it runs can hang the phone,
# and most others only work together with each other's right version. Nothing is ever replaced by something older.
param([switch]$Install, [switch]$After, [switch]$Look, [switch]$Repair, [switch]$FromPC)
$ErrorActionPreference = 'Stop'; $home1 = "$env:SystemDrive\f6woa"; $log = "$home1\update.log"; $key = 'HKLM:\SOFTWARE\F6WoA'; $task = 'F6WoAUpdate'; $window = 'F6WoAUpdateWindow'; $work = 'F6WoAInstall'
function Say([string]$s) { Write-Host "  $s"; if (Test-Path $home1) { foreach ($i in 1..10) { try { "$(Get-Date -Format 's') $s" | Out-File $log -Append -Encoding utf8 -ErrorAction Stop; break } catch { Start-Sleep -Milliseconds 100 } } } }      # the window that shows the progress reads it at the same time: never stop because of that
function Set-Mark([string]$n, $v, [string]$type = 'String') { if (-not $Look) { if (-not (Test-Path $key)) { New-Item $key -Force | Out-Null }; Set-ItemProperty $key $n $v -Type $type } }
function Read-Inf([string]$f) { $t = [IO.File]::ReadAllText($f); if ($t.IndexOf([char]0) -ge 0) { $t = [IO.File]::ReadAllText($f, [Text.Encoding]::Unicode) }; $t }
function Get-InfVersion([string]$t) { [regex]::Match($t, '(?im)^\s*DriverVer\s*=\s*[\d/]+\s*,\s*([\d.]+)').Groups[1].Value }
function Get-InfCatalog([string]$t) { [regex]::Match($t, '(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*"?([\w.\-]+)').Groups[1].Value.ToLower() }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { 'Please start UPDATE.cmd, it asks for permission.'; exit 99 }

# The question on the phone comes from a program that Windows runs in emulation, and everything started from there is emulated too. Windows installs drivers only for native programs (E0000235)
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') {
    if ($env:F6_NATIVE) { 'STOPPED: the update could not be started as a native program.'; exit 1 }; $env:F6_NATIVE = '1'
    $more = @($(if ($Install) { '-Install' }), $(if ($After) { '-After' }), $(if ($Look) { '-Look' })) -ne $null -join ' '
    cmd.exe /v:on /c "start `"Poco F6 update`" /b /wait /machine arm64 powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" $more & exit !errorlevel!"; exit $LASTEXITCODE
}

if ($After) {
    $ErrorActionPreference = 'Continue'; Say 'the phone has restarted, checking it in a minute'; Start-Sleep 60
    $r = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\check.ps1"); $n = $LASTEXITCODE; foreach ($l in $r) { Say "  $l" }
    Set-Mark Update $(if ($n) { "done, $n point(s) wrong" } else { 'done' }); Say 'finished'; Unregister-ScheduledTask $task, $window, $work -Confirm:$false -ErrorAction SilentlyContinue; Write-VolumeCache $env:SystemDrive[0]; exit 0
}

# The installation itself runs as Windows (SYSTEM), as in an update from outside. Files of the graphics driver go to C:\Windows\SyChpe32, where even an administrator may not write:
# Windows then opened a window "cannot copy qcdx11chpeum.dll" and the update could not go on. A task has no window, so this one shows what the task writes into the log
function Install-AsWindows {
    if (-not $Look) { Remove-Item $log -Force -ErrorAction SilentlyContinue }; $n = @(Get-Content $log -ErrorAction SilentlyContinue).Count
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$home1\new\setup\update.ps1`" -Install$(if ($Look) { ' -Look' })"; $c = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 30)
    Register-ScheduledTask $work -Action $a -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) -Settings $c -Force | Out-Null; Start-ScheduledTask $work; $t0 = Get-Date
    while ($true) {
        Start-Sleep 1; $r = (Get-ScheduledTaskInfo $work).LastTaskResult; $end = (Get-ScheduledTask $work).State -eq 'Ready' -and $r -notin 267009, 267011      # running, not started yet
        $l = @(Get-Content $log -Encoding UTF8 -ErrorAction SilentlyContinue); while ($n -lt $l.Count) { Write-Host "  $($l[$n] -replace '^\S+ ')"; $n++ }
        if ($end) { break }; if ($r -eq 267011 -and ((Get-Date) - $t0).TotalSeconds -gt 60) { throw 'Windows did not start the installation' }
    }
    Unregister-ScheduledTask $work -Confirm:$false -ErrorAction SilentlyContinue; if ($r) { $s = "$((Get-ItemProperty $key -ErrorAction SilentlyContinue).Update)"; if (-not $Look -and $s -notlike 'stopped*') { throw "the installation ended too early ($r)" } }; -not $r
}

if (-not $Install) {
    $Host.UI.RawUI.WindowTitle = 'Poco F6 update'; Write-Host "`n  Poco F6: installing the update. Please leave the phone on.`n" -ForegroundColor Cyan; $ok = $false
    try {
        $zip = "$PSScriptRoot\package.zip"; $want = [IO.File]::ReadAllText("$PSScriptRoot\checksum.txt").Trim(); $until = (Get-Date).AddMinutes(10); $said = $false
        while ($true) {
            $have = try { (Get-FileHash $zip).Hash } catch { '' }; if ($have -eq $want) { break }
            if ((Get-Date) -gt $until) { throw 'the update did not arrive completely, please send it again' }; if (-not $said) { Write-Host '  waiting for the PC to finish copying ...'; $said = $true }; Start-Sleep 3
        }
        # only for the system and administrators: it holds keys and addresses of this phone
        New-Item -ItemType Directory -Force $home1 | Out-Null; icacls.exe $home1 /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' /Q | Out-Null; if ($LASTEXITCODE) { throw 'the folder could not be protected' }
        Set-Mark Package $want.Substring(0, 12); Set-Mark Update 'installing'      # the PC waits for the result of this very package
        if (Test-Path "$home1\new") { Remove-Item -LiteralPath "$home1\new" -Recurse -Force }
        Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::ExtractToDirectory($zip, "$home1\new")
        $ok = Install-AsWindows
        if (-not $Look) { Get-ChildItem (Split-Path $PSScriptRoot) -Directory -Filter 'F6_update*' | Where-Object { Test-Path "$($_.FullName)\UPDATE.cmd" } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue }      # they hold keys of this phone
    } catch { Write-Host "  STOPPED: $($_.Exception.Message)" -ForegroundColor Red; Set-Mark Update "stopped: $($_.Exception.Message)" }
    if ($Look) { exit [int](-not $ok) }
    if ($ok) { Write-Host "`n  The phone restarts in a few seconds." -ForegroundColor Cyan; Start-Sleep 20 } else { Write-Host "`n  The update was not finished. The reason is above." -ForegroundColor Red; $null = Read-Host '  Press Enter to close' }
    exit [int](-not $ok)
}

# ---------------------------------------------------------------- -Install, from the unpacked folder
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class NextStart {
  const string S = "setupapi.dll";
  [DllImport(S, SetLastError = true)] static extern IntPtr SetupDiCreateDeviceInfoList(IntPtr g, IntPtr w);
  [DllImport(S, SetLastError = true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr l);
  [DllImport(S, SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "SetupDiOpenDeviceInfoW")] static extern bool Open(IntPtr l, string id, IntPtr w, uint f, IntPtr d);
  [DllImport(S, SetLastError = true, EntryPoint = "SetupDiGetDeviceInstallParamsW")] static extern bool GetP(IntPtr l, IntPtr d, IntPtr p);
  [DllImport(S, SetLastError = true, EntryPoint = "SetupDiSetDeviceInstallParamsW")] static extern bool SetP(IntPtr l, IntPtr d, IntPtr p);
  [DllImport(S, SetLastError = true)] static extern bool SetupDiBuildDriverInfoList(IntPtr l, IntPtr d, uint t);
  [DllImport(S, SetLastError = true, EntryPoint = "SetupDiEnumDriverInfoW")] static extern bool EnumD(IntPtr l, IntPtr d, uint t, uint i, IntPtr r);
  [DllImport(S, SetLastError = true, EntryPoint = "SetupDiSetSelectedDriverW")] static extern bool Sel(IntPtr l, IntPtr d, IntPtr r);
  [DllImport(S, SetLastError = true)] static extern bool SetupDiCallClassInstaller(uint f, IntPtr l, IntPtr d);
  [DllImport(S)] static extern bool SetupSetNonInteractiveMode(bool on);
  static IntPtr Buf(int size, int cb) { IntPtr p = Marshal.AllocHGlobal(size); for (int i = 0; i < size; i++) Marshal.WriteByte(p, i, 0); Marshal.WriteInt32(p, cb); return p; }
  static string E(string w) { return w + " failed " + Marshal.GetLastWin32Error().ToString("X8"); }
  // "ok", "other" (this INF is not for this device) or what went wrong
  public static string Run(string id, string inf) {
    SetupSetNonInteractiveMode(true);      // a question of Windows that nobody sees would stop the update for ever; this way it is an error with a number
    IntPtr l = SetupDiCreateDeviceInfoList(IntPtr.Zero, IntPtr.Zero), d = Buf(32, 32), p = Buf(584, 584), r = Buf(1568, 1568);
    try {
      if (!Open(l, id, IntPtr.Zero, 0, d)) return E("opening the device"); if (!GetP(l, d, p)) return E("reading its settings");
      // only this INF, quiet, and Windows' device manager is not called: the device keeps running with the old driver until the restart
      const int F = 0x10000 | 0x20000 | 0x800000; Marshal.WriteInt32(p, 4, Marshal.ReadInt32(p, 4) | F); Marshal.WriteInt32(p, 8, Marshal.ReadInt32(p, 8) | 0x800); byte[] b = Encoding.Unicode.GetBytes(inf + "\0"); Marshal.Copy(b, 0, (IntPtr)(p.ToInt64() + 60), b.Length);
      if (!SetP(l, d, p)) return E("changing its settings"); if (!SetupDiBuildDriverInfoList(l, d, 2)) return E("reading the INF"); if (!EnumD(l, d, 2, 0, r)) return Marshal.GetLastWin32Error() == 259 ? "other" : E("choosing the driver"); if (!Sel(l, d, r)) return E("selecting the driver");
      GetP(l, d, p); if ((Marshal.ReadInt32(p, 4) & 0x20000) == 0) return "the flag against stopping the device got lost";
      foreach (uint f in new uint[] { 0x18, 0x15, 0x22, 0x20, 0x02 }) { bool ok = SetupDiCallClassInstaller(f, l, d); int e = Marshal.GetLastWin32Error(); if (!ok && e != unchecked((int)0xE000020E)) return "step " + f.ToString("x") + " failed " + e.ToString("X8"); }
      return "ok"; } finally { SetupDiDestroyDeviceInfoList(l); } } }
"@
# a window that shows what happens, for whoever is signed in now or after the next start
function Show-Progress([string]$from) {
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$from\progress.ps1`" -Update"; $c = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 20)
    Register-ScheduledTask $window -Action $a -Trigger (New-ScheduledTaskTrigger -AtLogOn) -Principal (New-ScheduledTaskPrincipal -GroupId 'S-1-5-32-544' -RunLevel Highest) -Settings $c -Force | Out-Null
}
# --- for -Repair
function Set-SetupCommand([bool]$on) { $k = 'HKLM:\SYSTEM\Setup'; Set-ItemProperty $k CmdLine $(if ($on) { "powershell.exe -NoProfile -ExecutionPolicy Bypass -File $home1\new\setup\update.ps1 -Install -Repair" } else { '' }); Set-ItemProperty $k SetupType $(if ($on) { 2 } else { 0 }) -Type DWord; Write-VolumeCache $env:SystemDrive[0] }
# this script must not end before the restart, otherwise Windows goes on to the sign-in
function Restart-Phone { Write-VolumeCache $env:SystemDrive[0]; shutdown.exe /r /f /t 3; Start-Sleep 60; Restart-Computer -Force; Start-Sleep 60 }
$note = "$home1\repair.txt"; $second = $false; $broken = $false
function Enable-Service([string[]]$names) { foreach ($l in [IO.File]::ReadAllLines($note)) { if ($l -match '^(\S+) ([0-3])$' -and $Matches[1] -in $names) { $k = "HKLM:\SYSTEM\CurrentControlSet\Services\$($Matches[1])"; if ((Get-ItemProperty $k -ErrorAction SilentlyContinue).Start -eq 4) { Set-ItemProperty $k Start ([int]$Matches[2]) -Type DWord } } } }
function Get-DeviceInf([string]$id) { $k = (Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Enum\$id" -ErrorAction SilentlyContinue).Driver; if ($k) { "$((Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$k" -ErrorAction SilentlyContinue).InfPath)".ToLower() } }
# every device this Windows has ever seen, also those that are not there now, in the form that Win32_PnPEntity gives
function Get-KnownDevices { $e = 'HKLM:\SYSTEM\CurrentControlSet\Enum'; foreach ($b in Get-ChildItem $e -ErrorAction SilentlyContinue) { foreach ($d in Get-ChildItem -LiteralPath $b.PSPath -ErrorAction SilentlyContinue) { foreach ($i in Get-ChildItem -LiteralPath $d.PSPath -ErrorAction SilentlyContinue) {
    $h = $i.GetValue('HardwareID'); if ($h) { [pscustomobject]@{ DeviceID = "$($b.PSChildName)\$($d.PSChildName)\$($i.PSChildName)"; HardwareID = @($h); CompatibleID = @() } } } } } }
# Windows does not copy a package again that it has already, even if its files were damaged since
function Repair-Store([string]$from, [string]$inf) {
    $c = @(Get-ChildItem $from -Filter *.cat)[0]; $h = (Get-FileHash $c.FullName).Hash; $n = 0
    foreach ($d in Get-ChildItem "$env:SystemRoot\System32\DriverStore\FileRepository" -Directory -Filter "$($inf)_*") {
        if (-not (Test-Path "$($d.FullName)\$($c.Name)") -or (Get-FileHash "$($d.FullName)\$($c.Name)").Hash -ne $h) { continue }
        foreach ($f in Get-ChildItem $from -Recurse -File) { $t = $d.FullName + $f.FullName.Substring($from.Length); if ($(if (Test-Path $t) { (Get-FileHash $t).Hash -ne (Get-FileHash $f.FullName).Hash } else { $f.Extension -eq '.sys' })) { Copy-Item $f.FullName $t -Force; $n++ } }
    }; $n }
try {
    if ($FromPC) {      # the command is taken out first: whatever happens from here on, the next start is a normal one
        Set-SetupCommand $false; try { $Host.UI.RawUI.WindowTitle = 'Poco F6 update' } catch {}; Start-Service Schedule -ErrorAction SilentlyContinue
        Write-Host "`n  Poco F6: installing the update. The phone restarts once by itself, this takes about 3 minutes.`n  Please leave it alone.`n" -ForegroundColor Cyan
    }
    if ($Repair) {
        $run = 1 + [int](Get-Content "$home1\repair_round.txt" -ErrorAction SilentlyContinue); try { $Host.UI.RawUI.WindowTitle = 'Poco F6 repair' } catch {}; Start-Service Schedule -ErrorAction SilentlyContinue; Write-Host "`n  Poco F6: repairing. The phone restarts once or twice by itself, this takes about 5 minutes.`n  Touch works again at the end. Please leave it alone.`n" -ForegroundColor Cyan; if ($run -gt 3) { throw 'the repair did not come to its end' }
        [IO.File]::WriteAllText("$home1\repair_round.txt", "$run"); Write-VolumeCache $env:SystemDrive[0]; $second = [IO.File]::ReadAllLines($note) -contains 'second'
    }
    $new = Split-Path $PSScriptRoot; if (-not $Look -and (-not $Repair -or $run -eq 1)) { Remove-Item $log -Force -ErrorAction SilentlyContinue }; if ($Repair) { Say "repair, $(if ($second) { 'second' } else { 'first' }) part (start $run)"; Set-SetupCommand $true; Say 'letting Windows finish its own start'; Start-Sleep 15; for ($i = 0; $i -lt 60 -and (Get-Process TiWorker, TrustedInstaller -ErrorAction SilentlyContinue); $i++) { if ($i % 6 -eq 0) { Say "Windows is busy with its own maintenance, waiting ($([int]($i / 6)) of 10 minutes at most)" }; Start-Sleep 10 }; Say 'checking the files of the repair' }; Set-Mark Update 'installing'
    if ($FromPC) { Say 'update put here by the PC; letting Windows finish its own start'; Start-Sleep 15; for ($i = 0; $i -lt 60 -and (Get-Process TiWorker, TrustedInstaller -ErrorAction SilentlyContinue); $i++) { Start-Sleep 10 } }
    $sums = [IO.File]::ReadAllText("$PSScriptRoot\checksums.json") | ConvertFrom-Json; $bad = @($sums.PSObject.Properties | Where-Object { -not (Test-Path "$new\$($_.Name)") -or (Get-FileHash "$new\$($_.Name)").Hash -ne $_.Value }); if ($bad.Count) { throw "the update is damaged: $($bad[0].Name)" }
    $list = [IO.File]::ReadAllText("$PSScriptRoot\packages.json") | ConvertFrom-Json; Say "update to version $($list.project)"
    if (Get-ScheduledTask F6WoASetup -ErrorAction SilentlyContinue) { throw 'the first setup of this phone is not finished yet' }
    if ([int](Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion').CurrentBuild -lt 26300) { throw 'this Windows is too old, version 26H2 is needed' }
    Add-Type -AssemblyName System.Windows.Forms; $p = [Windows.Forms.SystemInformation]::PowerStatus; if (-not $Repair -and $p.BatteryLifePercent -lt 0.3 -and $p.PowerLineStatus -ne 'Online') { throw 'please charge the phone to at least 30 % first' }

    $cer = New-Object Security.Cryptography.X509Certificates.X509Certificate2 "$PSScriptRoot\f6_test.cer"
    foreach ($s in 'Root', 'TrustedPublisher') { if (-not (Test-Path "Cert:\LocalMachine\$s\$($cer.Thumbprint)")) { if (-not $Look) { certutil.exe -addstore -f $s "$PSScriptRoot\f6_test.cer" | Out-Null; if ($LASTEXITCODE) { throw "Windows does not take the certificate ($s)" } }; Say "certificate of this kit added: $s" } }

    # what the phone has now, by the name of the catalog: the version that devices use. A newer one that only lies in Windows' driver store (an update that stopped) does not count;
    # packages that no device names (settings for other drivers, the file filter) count by what is in the store
    $used = @{}; foreach ($c in Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class') { foreach ($d in Get-ChildItem $c.PSPath -ErrorAction SilentlyContinue) { $p = $d.GetValue('InfPath'); if ($p -match '^oem\d+\.inf$') { $used[$p.ToLower()] = $true } } }
    $have = @{}; $store = @{}; $catOf = @{}; foreach ($f in Get-ChildItem "$env:SystemRoot\INF" -Filter 'oem*.inf') { $t = Read-Inf $f.FullName; $v = Get-InfVersion $t; $c = Get-InfCatalog $t; if (-not $v -or -not $c) { continue }; $catOf[$f.Name.ToLower()] = $c; foreach ($h in @($store) + $(if ($used[$f.Name.ToLower()]) { $have })) { if ($null -ne $h -and (-not $h[$c] -or [version]$v -gt [version]$h[$c])) { $h[$c] = $v } } }
    foreach ($c in @($store.Keys)) { if (-not $have[$c]) { $have[$c] = $store[$c] } }
    $devices = @($(if ($Repair -or $FromPC) { Get-KnownDevices } else { Get-CimInstance Win32_PnPEntity -Filter 'Present = TRUE' }) | ForEach-Object { [pscustomobject]@{ Id = $_.DeviceID; Hw = @($_.HardwareID) + @($_.CompatibleID) | Where-Object { $_ } | ForEach-Object { $_.ToUpper() } } }); $last = @(); $n = 0; $open = $false
    foreach ($q in $list.packages) {
        $i = @(Get-ChildItem "$new\drivers\$($q.name)" -Filter *.inf -ErrorAction SilentlyContinue); if (-not $i) { continue }; if ($i.Count -ne 1) { throw "$($q.name): more than one INF" }
        $t = Read-Inf $i[0].FullName; $v = Get-InfVersion $t; $c = Get-InfCatalog $t; $side = $t -match '(?im)^\s*Class\s*=\s*"?Extension' -or $t -match '(?im)^\[DefaultInstall'
        $svc = @([regex]::Matches($t, '(?im)^\s*AddService\s*=\s*([^,\s]+)\s*,') | ForEach-Object { $_.Groups[1].Value })
        if ($have[$c] -and [version]$have[$c] -ge [version]$v -and (-not $Repair -or $side -or [version]$have[$c] -gt [version]$v)) { if ($Repair) { Enable-Service $svc }; Say "driver $($q.name): $($have[$c]) is there already"; continue }
        $g = Get-AuthenticodeSignature @(Get-ChildItem "$new\drivers\$($q.name)" -Filter *.cat)[0].FullName; if ($g.Status -ne 'Valid' -and -not $Look) { throw "driver $($q.name): Windows does not trust its signature ($($g.Status))" }
        $n++; $from = if ($have[$c]) { $have[$c] } else { 'new' }
        # settings for another driver, and the file filter, belong to no device of their own: Windows has to install them itself. That comes last, right before the restart
        if ($side) { if ($Repair -and -not $second) { $open = $true; continue }; $last += , @($q.name, $i[0].FullName, $from, $v); continue }
        $ids = @([regex]::Matches($t, '(?im)^[^;\r\n=]+=\s*[^,;\r\n]+,\s*"?([A-Z0-9_]+\\[^\s,;"]+)') | ForEach-Object { $_.Groups[1].Value.ToUpper() } | Select-Object -Unique); $to = @($devices | Where-Object { @($_.Hw | Where-Object { $_ -in $ids }).Count })
        if ($Look) { Say "driver $($q.name): $from -> $v, for $($to.Id -join ', ')"; continue }
        if ($Repair) { Say "driver $($q.name) ..." }; $o = pnputil.exe /add-driver $i[0].FullName; $oem = [regex]::Match(($o -join "`n"), 'oem\d+\.inf').Value; if (-not $oem) { throw "driver $($q.name): Windows did not take it. $(($o | Where-Object { $_ -match '\S' }) -join ' ')" }
        if ($Repair) {
            # the very same package: switch it on. The same driver in another version: as in an update. A device that has lost its driver: Windows installs it, but only when the power driver runs again
            $z = Repair-Store "$new\drivers\$($q.name)" $i[0].Name; $done = 0; $wait = -not $to.Count
            foreach ($d in $to) {
                $now = Get-DeviceInf $d.Id; if ($now -eq $oem) { $done++; continue }
                if ($now -and $catOf[$now] -eq $c) { $r = [NextStart]::Run($d.Id, "$env:SystemRoot\INF\$oem"); if ($r -ne 'ok') { throw "driver $($q.name): $r" }; $done++ }
                elseif ($second) { $o = pnputil.exe /add-driver $i[0].FullName /install; if ($LASTEXITCODE -notin 0, 259, 3010) { throw "driver $($q.name): $(($o | Where-Object { $_ -match '\S' }) -join ' ')" }; $done++ } else { $wait = $true } }
            if ($wait) { $open = $true } elseif ($done) { Enable-Service $svc }
            Say "driver $($q.name): $v $(if ($wait) { if ($second) { 'ok, its device is not there at the moment' } else { 'waits for the second part' } } else { 'ok, runs after the restart' })$(if ($z) { ", $z damaged file(s) replaced" })"; Write-VolumeCache $env:SystemDrive[0]; continue
        }
        $done = 0; foreach ($d in $to) { $r = [NextStart]::Run($d.Id, "$env:SystemRoot\INF\$oem"); if ($r -eq 'ok') { $done++ } elseif ($r -ne 'other') { throw "driver $($q.name): $r" } }
        Say "driver $($q.name): $from -> $v, $(if ($done) { 'ok, runs after the restart' } else { 'ok, its device is not there at the moment' })"; Write-VolumeCache $env:SystemDrive[0]
    }

    if ($Repair -and -not $second -and $open) {
        [IO.File]::AppendAllText($note, "second`r`n"); Say 'first part done. Restarting'; Restart-Phone; exit 0
    }
    if ($Repair) { Enable-Service @([IO.File]::ReadAllLines($note) | ForEach-Object { ($_ -split ' ')[0] }) }      # whoever is still off: its device is not there at the moment

    $old = (Get-ItemProperty $key -ErrorAction SilentlyContinue).BootSum; if (-not $old) { $old = try { ([IO.File]::ReadAllText("$home1\setup\checksums.json") | ConvertFrom-Json).'boot.img' } catch { '' } }
    if ($Look) { foreach ($x in $last) { Say "driver $($x[0]): $($x[2]) -> $($x[3]), last" }; Say "start image: $(if (Test-Path "$new\boot.img") { 'newer' } else { 'stays' })"; exit 0 }
    if (Test-Path "$new\drivers") { foreach ($d in Get-ChildItem "$new\drivers" -Directory) { robocopy.exe $d.FullName "$home1\drivers\$($d.Name)" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "copying $($d.Name) failed" } } }
    robocopy.exe "$new\setup" "$home1\setup" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw 'copying the setup failed' }; $s = "$home1\setup"
    foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\machine_setup.ps1") { Say "  $l" }
    foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\file_transfer.ps1") { Say "  $l" }; if ($LASTEXITCODE) { throw 'the file transfer program could not be replaced' }

    # the start image: only when this version brings a newer one, and only over the one of the kit before
    if (Test-Path "$new\boot.img") {
        # KeepBoot = 1 (number, in HKLM\SOFTWARE\F6WoA): for people with a start image of their own
        $sum = $sums.'boot.img'; if ((Get-ItemProperty $key -ErrorAction SilentlyContinue).KeepBoot) { Say 'start image: your own one stays (KeepBoot)'; Set-Mark Boot $list.boot.version DWord }
        elseif (-not $Repair -and [int](Get-ItemProperty $key -ErrorAction SilentlyContinue).Boot -ge [int]$list.boot.version) { Say 'start image: the phone has this version already'; if ($old) { Set-Mark BootSum $old } }
        elseif (-not $old -and -not $Repair) { Say 'start image: not known which one the phone has, it stays. Write the new one with the installer (docs\INSTALL.md, Updates)' }
        else {
            $r = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\update_boot.ps1" -Image "$new\boot.img" -Sha256 $sum $(if ($Repair) { '-Repair' } else { '-Was', $old })); $e = $LASTEXITCODE; foreach ($l in $r) { Say "  start image: $l" }
            if ($e -eq 0) { Set-Mark Boot $list.boot.version DWord; Set-Mark BootSum $sum } elseif ($e -eq 4) { $broken = $true; throw 'the start image in the phone is damaged. Do not restart the phone' } elseif ($e -ne 3) { throw 'the start image was not written' }
        }
    } elseif ($old) { Set-Mark BootSum $old }

    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$s\update.ps1`" -After"; $c = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 20)
    Register-ScheduledTask $task -Action $a -Trigger (New-ScheduledTaskTrigger -AtStartup) -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) -Settings $c -Force | Out-Null
    Show-Progress $s
    foreach ($x in $last) { $o = pnputil.exe /add-driver $x[1] /install; $e = $LASTEXITCODE; if ($e -notin 0, 259, 3010) { throw "driver $($x[0]): $(($o | Where-Object { $_ -match '\S' }) -join ' ') ($e)" }; Say "driver $($x[0]): $($x[2]) -> $($x[3]), ok" }
    if ($Repair) {
        if ((Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Power').HibernateEnabled -and -not (Test-Path "$env:SystemDrive\hiberfil.sys")) { powercfg.exe /h on }      # the PC deleted its file
        Set-SetupCommand $false; Remove-Item $note, "$home1\repair_round.txt" -Force -ErrorAction SilentlyContinue
    }
    Set-Mark Project "$($list.project)"; Set-Mark Update 'restarting'; Say "$n driver(s) new, settings and file transfer up to date. Restarting"; Remove-Item -LiteralPath "$new\drivers" -Recurse -Force -ErrorAction SilentlyContinue
    if ($Repair -or $FromPC) { Restart-Phone; exit 0 }; Write-VolumeCache $env:SystemDrive[0]; shutdown.exe /r /t 10 /c 'Poco F6 update: the phone restarts once'; exit 0
} catch { Say "STOPPED: $($_.Exception.Message)"; Set-Mark Update "stopped: $($_.Exception.Message)"
    if ($broken) {      # a restart now would end in fastboot. Windows still runs from memory, so go on trying to write it, as long as it takes
        Write-Host "`n  The phone's storage did not take the start image. Please leave the phone on and on its charger, it keeps trying.`n  If it has to be restarted all the same, it stops in fastboot: then use 'Repair the phone' on the PC." -ForegroundColor Red
        while ($broken) { Start-Sleep 30; $r = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\update_boot.ps1" -Image "$new\boot.img" -Sha256 $sum -Repair); if (-not $LASTEXITCODE) { $broken = $false; Set-Mark Boot $list.boot.version DWord; Set-Mark BootSum $sum; Say 'the start image is in its place now' } }
    }
    if ($Repair) { Set-SetupCommand $false; Write-Host "`n  The repair stopped. Please take a photo of this. Windows starts in two minutes, without the drivers.`n  Start the repair again from the PC afterwards." -ForegroundColor Red; Start-Sleep 120 }
    if ($FromPC) { Write-Host "`n  The update stopped. Please take a photo of this. The phone restarts normally in one minute." -ForegroundColor Red; Start-Sleep 60; Restart-Phone }
    exit 1 }
