# Runs on the phone: brings newer drivers and settings onto a phone that has this Windows already. Programs, files and accounts stay. Log: C:\f6woa\update.log
#   (nothing)   from a folder Downloads\F6_update_..., where the PC put it as install.ps1 together with package.zip (started by UPDATE.cmd, as administrator): unpacks it and goes on with
#   -Install    compares, installs what is newer, restarts the phone once
#   -After      the task after that restart: checks the phone and says so to the PC
#   -Look       with -Install: only says what it would do
# The running drivers are never stopped: each new one is only registered for its device and runs from the next start on. Swapping the graphics driver while it runs can hang the phone,
# and most others only work together with each other's right version. Nothing is ever replaced by something older.
param([switch]$Install, [switch]$After, [switch]$Look)
$ErrorActionPreference = 'Stop'; $home1 = "$env:SystemDrive\f6woa"; $log = "$home1\update.log"; $key = 'HKLM:\SOFTWARE\F6WoA'; $task = 'F6WoAUpdate'; $window = 'F6WoAUpdateWindow'
function Say([string]$s) { Write-Host "  $s"; if (Test-Path $home1) { "$(Get-Date -Format 's') $s" | Out-File $log -Append -Encoding utf8 } }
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
    Set-Mark Update $(if ($n) { "done, $n point(s) wrong" } else { 'done' }); Say 'finished'; Unregister-ScheduledTask $task, $window -Confirm:$false -ErrorAction SilentlyContinue; Write-VolumeCache $env:SystemDrive[0]; exit 0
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
        powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$home1\new\setup\update.ps1" -Install $(if ($Look) { '-Look' }); $ok = -not $LASTEXITCODE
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
  static IntPtr Buf(int size, int cb) { IntPtr p = Marshal.AllocHGlobal(size); for (int i = 0; i < size; i++) Marshal.WriteByte(p, i, 0); Marshal.WriteInt32(p, cb); return p; }
  static string E(string w) { return w + " failed " + Marshal.GetLastWin32Error().ToString("X8"); }
  // "ok", "other" (this INF is not for this device) or what went wrong
  public static string Run(string id, string inf) {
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
try {
    $new = Split-Path $PSScriptRoot; if (-not $Look) { Remove-Item $log -Force -ErrorAction SilentlyContinue }; Set-Mark Update 'installing'
    $sums = [IO.File]::ReadAllText("$PSScriptRoot\checksums.json") | ConvertFrom-Json; $bad = @($sums.PSObject.Properties | Where-Object { -not (Test-Path "$new\$($_.Name)") -or (Get-FileHash "$new\$($_.Name)").Hash -ne $_.Value }); if ($bad.Count) { throw "the update is damaged: $($bad[0].Name)" }
    $list = [IO.File]::ReadAllText("$PSScriptRoot\packages.json") | ConvertFrom-Json; Say "update to version $($list.project)"
    if (Get-ScheduledTask F6WoASetup -ErrorAction SilentlyContinue) { throw 'the first setup of this phone is not finished yet' }
    if ([int](Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion').CurrentBuild -lt 26300) { throw 'this Windows is too old, version 26H2 is needed' }
    Add-Type -AssemblyName System.Windows.Forms; $p = [Windows.Forms.SystemInformation]::PowerStatus; if ($p.BatteryLifePercent -lt 0.3 -and $p.PowerLineStatus -ne 'Online') { throw 'please charge the phone to at least 30 % first' }

    $cer = New-Object Security.Cryptography.X509Certificates.X509Certificate2 "$PSScriptRoot\f6_test.cer"
    foreach ($s in 'Root', 'TrustedPublisher') { if (-not (Test-Path "Cert:\LocalMachine\$s\$($cer.Thumbprint)")) { if (-not $Look) { certutil.exe -addstore -f $s "$PSScriptRoot\f6_test.cer" | Out-Null; if ($LASTEXITCODE) { throw "Windows does not take the certificate ($s)" } }; Say "certificate of this kit added: $s" } }

    # what the phone has now, by the name of the catalog: the version that devices use. A newer one that only lies in Windows' driver store (an update that stopped) does not count;
    # packages that no device names (settings for other drivers, the file filter) count by what is in the store
    $used = @{}; foreach ($c in Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class') { foreach ($d in Get-ChildItem $c.PSPath -ErrorAction SilentlyContinue) { $p = $d.GetValue('InfPath'); if ($p -match '^oem\d+\.inf$') { $used[$p.ToLower()] = $true } } }
    $have = @{}; $store = @{}; foreach ($f in Get-ChildItem "$env:SystemRoot\INF" -Filter 'oem*.inf') { $t = Read-Inf $f.FullName; $v = Get-InfVersion $t; $c = Get-InfCatalog $t; if (-not $v -or -not $c) { continue }; foreach ($h in @($store) + $(if ($used[$f.Name.ToLower()]) { $have })) { if ($null -ne $h -and (-not $h[$c] -or [version]$v -gt [version]$h[$c])) { $h[$c] = $v } } }
    foreach ($c in @($store.Keys)) { if (-not $have[$c]) { $have[$c] = $store[$c] } }
    $devices = @(Get-CimInstance Win32_PnPEntity -Filter 'Present = TRUE' | ForEach-Object { [pscustomobject]@{ Id = $_.DeviceID; Hw = @($_.HardwareID) + @($_.CompatibleID) | Where-Object { $_ } | ForEach-Object { $_.ToUpper() } } }); $last = @(); $n = 0
    foreach ($q in $list.packages) {
        $i = @(Get-ChildItem "$new\drivers\$($q.name)" -Filter *.inf -ErrorAction SilentlyContinue); if (-not $i) { continue }; if ($i.Count -ne 1) { throw "$($q.name): more than one INF" }
        $t = Read-Inf $i[0].FullName; $v = Get-InfVersion $t; $c = Get-InfCatalog $t; if ($have[$c] -and [version]$have[$c] -ge [version]$v) { Say "driver $($q.name): $($have[$c]) is there already"; continue }
        $g = Get-AuthenticodeSignature @(Get-ChildItem "$new\drivers\$($q.name)" -Filter *.cat)[0].FullName; if ($g.Status -ne 'Valid' -and -not $Look) { throw "driver $($q.name): Windows does not trust its signature ($($g.Status))" }
        $n++; $from = if ($have[$c]) { $have[$c] } else { 'new' }
        # settings for another driver, and the file filter, belong to no device of their own: Windows has to install them itself. That comes last, right before the restart
        if ($t -match '(?im)^\s*Class\s*=\s*"?Extension' -or $t -match '(?im)^\[DefaultInstall') { $last += , @($q.name, $i[0].FullName, $from, $v); continue }
        $ids = @([regex]::Matches($t, '(?im)^[^;\r\n=]+=\s*[^,;\r\n]+,\s*"?([A-Z0-9_]+\\[^\s,;"]+)') | ForEach-Object { $_.Groups[1].Value.ToUpper() } | Select-Object -Unique); $to = @($devices | Where-Object { @($_.Hw | Where-Object { $_ -in $ids }).Count })
        if ($Look) { Say "driver $($q.name): $from -> $v, for $($to.Id -join ', ')"; continue }
        $o = pnputil.exe /add-driver $i[0].FullName; $oem = [regex]::Match(($o -join "`n"), 'oem\d+\.inf').Value; if (-not $oem) { throw "driver $($q.name): Windows did not take it. $(($o | Where-Object { $_ -match '\S' }) -join ' ')" }
        $done = 0; foreach ($d in $to) { $r = [NextStart]::Run($d.Id, "$env:SystemRoot\INF\$oem"); if ($r -eq 'ok') { $done++ } elseif ($r -ne 'other') { throw "driver $($q.name): $r" } }
        Say "driver $($q.name): $from -> $v, $(if ($done) { 'ok, runs after the restart' } else { 'ok, its device is not there at the moment' })"; Write-VolumeCache $env:SystemDrive[0]
    }

    $old = try { ([IO.File]::ReadAllText("$home1\setup\checksums.json") | ConvertFrom-Json).'boot.img' } catch { '' }; if (-not $old) { $old = (Get-ItemProperty $key -ErrorAction SilentlyContinue).BootSum }
    if ($Look) { foreach ($x in $last) { Say "driver $($x[0]): $($x[2]) -> $($x[3]), last" }; Say "start image: $(if (Test-Path "$new\boot.img") { 'newer' } else { 'stays' })"; exit 0 }
    if (Test-Path "$new\drivers") { foreach ($d in Get-ChildItem "$new\drivers" -Directory) { robocopy.exe $d.FullName "$home1\drivers\$($d.Name)" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "copying $($d.Name) failed" } } }
    robocopy.exe "$new\setup" "$home1\setup" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw 'copying the setup failed' }; $s = "$home1\setup"
    foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\machine_setup.ps1") { Say "  $l" }
    foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\file_transfer.ps1") { Say "  $l" }; if ($LASTEXITCODE) { throw 'the file transfer program could not be replaced' }

    # the start image: only when this version brings a newer one, and only over the one of the kit before
    if (Test-Path "$new\boot.img") {
        $sum = $sums.'boot.img'; if (-not $old) { Say 'start image: not known which one the phone has, it stays. Write the new one with the installer (docs\INSTALL.md, Updates)' }
        else {
            $r = @(powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$s\update_boot.ps1" -Image "$new\boot.img" -Sha256 $sum -Was $old); $e = $LASTEXITCODE; foreach ($l in $r) { Say "  start image: $l" }
            if ($e -eq 0) { Set-Mark Boot $list.boot.version DWord; Set-Mark BootSum $sum } elseif ($e -ne 3) { throw 'the start image was not written' }
        }
    } elseif ($old) { Set-Mark BootSum $old }

    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$s\update.ps1`" -After"; $c = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 20)
    Register-ScheduledTask $task -Action $a -Trigger (New-ScheduledTaskTrigger -AtStartup) -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) -Settings $c -Force | Out-Null
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$s\progress.ps1`" -Update"
    Register-ScheduledTask $window -Action $a -Trigger (New-ScheduledTaskTrigger -AtLogOn) -Principal (New-ScheduledTaskPrincipal -GroupId 'S-1-5-32-544' -RunLevel Highest) -Settings $c -Force | Out-Null
    foreach ($x in $last) { $o = pnputil.exe /add-driver $x[1] /install; $e = $LASTEXITCODE; if ($e -notin 0, 259, 3010) { throw "driver $($x[0]): $(($o | Where-Object { $_ -match '\S' }) -join ' ') ($e)" }; Say "driver $($x[0]): $($x[2]) -> $($x[3]), ok" }
    Set-Mark Project "$($list.project)"; Set-Mark Update 'restarting'; Say "$n driver(s) new, settings and file transfer up to date. Restarting"; Remove-Item -LiteralPath "$new\drivers" -Recurse -Force -ErrorAction SilentlyContinue
    Write-VolumeCache $env:SystemDrive[0]; shutdown.exe /r /t 10 /c 'Poco F6 update: the phone restarts once'; exit 0
} catch { Say "STOPPED: $($_.Exception.Message)"; Set-Mark Update "stopped: $($_.Exception.Message)"; exit 1 }
