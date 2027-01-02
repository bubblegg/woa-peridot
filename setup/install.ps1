# Runs on the PC, as administrator: puts Windows and the kit on the phone.
#   install.ps1 -Iso <Windows 11 ARM64 iso> [-Edition 'Windows 11 Pro'] [-Fastboot <fastboot.exe>]
# The phone waits in fastboot (Volume Down while it starts). The script starts the kit's boot.img from the PC, without writing it, and tells you when to press Volume Up
# for "Mass Storage Mode". It then writes ONLY to the two partitions made by partition\partition.ps1, on a disk that it recognizes as the phone by several signs.
#   -Windows W: -Esp S:   for people who gave both partitions drive letters themselves: nothing is searched and nothing formatted
#   -Yes                  no question before formatting (the installer window has asked)
#   -OnlyKit              Windows is on the phone already: only put the kit and the start settings there again
#   -Repair [-Adb <adb.exe>] [-Backup <folder>]   for a Windows that does not start any more, or to bring new drivers without it. The phone may be in fastboot or in the recovery. Programs, files and accounts stay.
#                         Switches the project's drivers off in the phone's Windows, renews its start files and puts the kit there; update.ps1 -Repair then does the rest on the phone
#   -Update [-Adb <adb.exe>] [-Backup <folder>]   a normal update for a phone that shows its storage (Mass Storage Mode), or is in fastboot or the recovery. Nothing is switched off, the start files stay:
#                         puts the kit there, and update.ps1 -FromPC installs what is newer at the next start of the phone
param([string]$Iso, [string]$Edition = 'Windows 11 Pro', [string]$Fastboot = 'fastboot.exe', [ValidatePattern('^[A-Za-z]:$')][string]$Windows, [ValidatePattern('^[A-Za-z]:$')][string]$Esp, [switch]$OnlyKit, [switch]$Repair, [switch]$Update, [string]$Adb, [string]$Backup, [switch]$Yes, [int]$WaitMinutes = 20)
$ErrorActionPreference = 'Stop'; $kit = Split-Path $PSScriptRoot; $log = Join-Path $kit 'install.log'; $inside = $Repair -or $Update; $stays = $OnlyKit -or $inside; $own = $false
. "$PSScriptRoot\slot.ps1"
function Say([string]$s) { $l = "$(Get-Date -Format HH:mm:ss) $s"; $l; foreach ($i in 1..10) { try { $l | Out-File $log -Append -ErrorAction Stop; break } catch { Start-Sleep -Milliseconds 100 } } }      # somebody else may have the log open (a virus scanner): never stop because of that
function Invoke-Fastboot([string]$a) { (cmd.exe /c "`"$Fastboot`" $a 2>&1") -join "`n" }
# The phone's storage: on USB, 4096-byte sectors, many partitions, exactly one start partition of 1 GB or 300 MB (made by partition.ps1), and as the last one the Windows partition
function Find-Phone {
    $r = foreach ($d in Get-Disk | Where-Object { $_.BusType -eq 'USB' -and $_.LogicalSectorSize -eq 4096 -and $_.PartitionStyle -eq 'GPT' }) {
        $p = @(Get-Partition -DiskNumber $d.Number -ErrorAction SilentlyContinue | Sort-Object Offset); if ($p.Count -lt 20) { continue }
        $e = @($p | Where-Object GptType -eq '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}'); $w = $p[-1]
        if ($e.Count -eq 1 -and $e[0].Size -in 1GB, 300MB -and $w.GptType -eq '{ebd0a0a2-b9e5-4433-87c0-68b6b72699c7}' -and $w.Offset -gt $e[0].Offset -and $w.Size -ge 63GB) { [pscustomobject]@{ Disk = $d.Number; Name = $d.FriendlyName; Esp = $e[0]; Win = $w } }
    }
    if (@($r).Count -gt 1) { throw 'two phones are connected, please unplug one' }; $r
}
# While Windows takes in the phone's storage, the numbers of the disk and of its partitions can still change, and partitions come and go for a moment. So nothing is looked up by a number
# from before: every time the phone is searched anew and must have the same two partitions, at the same place and of the same size
function Test-Same($a, $b) { $a -and $b -and $a.Esp.Offset -eq $b.Esp.Offset -and $a.Esp.Size -eq $b.Esp.Size -and $a.Win.Offset -eq $b.Win.Offset -and $a.Win.Size -eq $b.Win.Size }
function Get-Part([ValidateSet('Esp', 'Win')][string]$which, [int]$tries = 45) {
    for ($i = 0; $i -lt $tries; $i++) { $now = Find-Phone; if (Test-Same $now $phone) { return $now.$which }; if ($i % 5 -eq 4) { Update-HostStorageCache -ErrorAction SilentlyContinue }; Start-Sleep 1 }
    throw 'the PC lost the phone''s storage. Use another USB port or cable, straight at the PC, and try again'
}
function Wait-Settled {      # the same answer three times in a row
    $last = $null; $same = 0; for ($i = 0; $i -lt 60; $i++) { $now = Find-Phone; if (Test-Same $now $last) { $same++ } else { $same = 0 }; if ($same -ge 2) { return $now }; $last = $now; Start-Sleep 1 }
    throw 'the phone''s storage keeps coming and going. Use another USB port or cable, straight at the PC, and try again'
}
function Get-Letter([string]$which) {
    for ($try = 1; ; $try++) {
        $part = Get-Part $which; if ($part.DriveLetter -and [int]$part.DriveLetter) { return "$($part.DriveLetter):" }
        try { $l = [char[]](80..90) | Where-Object { -not (Test-Path "$($_):\") } | Select-Object -First 1; $part | Add-PartitionAccessPath -AccessPath "$($l):\" -ErrorAction Stop } catch { if ($try -ge 15) { throw } }; Start-Sleep 1
    }
}
function Invoke-Step([string]$what, [scriptblock]$do) { & $do | Out-Null; if ($LASTEXITCODE) { throw "$what failed ($LASTEXITCODE)" } }
# the settings (registry) of the phone's Windows, opened here under a name of their own
function Open-Hive([string]$name, [string]$file) { Invoke-Step "opening the settings of the phone's Windows ($file)" { reg.exe load "HKLM\$name" "$w\Windows\System32\config\$file" }; $script:hives += $name }
function Close-Hives { [GC]::Collect(); [GC]::WaitForPendingFinalizers(); foreach ($h in @($hives)) { reg.exe unload "HKLM\$h" | Out-Null; if ($LASTEXITCODE) { throw "the settings of the phone's Windows could not be closed ($h)" }; $script:hives = @($hives | Where-Object { $_ -ne $h }) } }
function Read-Inf([string]$p) { $t = [IO.File]::ReadAllText($p); if ($t.IndexOf([char]0) -ge 0) { $t = [IO.File]::ReadAllText($p, [Text.Encoding]::Unicode) }; $t }
function Get-InfCatalog([string]$t) { [regex]::Match($t, '(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*"?([\w.\-]+)').Groups[1].Value.ToLower() }
# Every driver of this project gets "do not start". Windows then starts as on its very first day, whatever is wrong with them. Which ones, and how they started before, goes into repair.txt first
function Disable-Drivers([string]$set) {
    $cats = @(Get-ChildItem "$kit\drivers" -Recurse -Filter *.inf | ForEach-Object { Get-InfCatalog (Read-Inf $_.FullName) }); $was = @{}; $off = @(); $note = "$w\f6woa\repair.txt"
    if (Test-Path $note) { foreach ($l in [IO.File]::ReadAllLines($note)) { if ($l -match '^(\S+) ([0-3])$') { $was[$Matches[1]] = [int]$Matches[2] } } }      # a repair that did not come to its end
    $root = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey("F6_SYS\ControlSet$set\Services", $true)
    try {
        foreach ($i in Get-ChildItem "$w\Windows\INF" -Filter 'oem*.inf') {
            $t = Read-Inf $i.FullName; if ((Get-InfCatalog $t) -notin $cats) { continue }; $bin = @([regex]::Matches($t, '(?im)^\s*ServiceBinary\s*=\s*\S*\\([^\\\s]+)') | ForEach-Object { $_.Groups[1].Value })
            foreach ($n in [regex]::Matches($t, '(?im)^\s*AddService\s*=\s*([^,\s]+)\s*,') | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique) {
                $k = $root.OpenSubKey($n); if (-not $k) { continue }; $file = ("$($k.GetValue('ImagePath'))" -split '\\')[-1]; $s = [int]$k.GetValue('Start'); $k.Close()
                if ($file -notin $bin) { continue }      # a part of Windows that only has the same name
                $off += $n; if ($s -ne 4) { $was[$n] = $s } elseif (-not $was.ContainsKey($n)) { $was[$n] = 3 }
            } }
        $off = @($off | Select-Object -Unique); [IO.File]::WriteAllLines($note, [string[]]@($off | ForEach-Object { "$_ $($was[$_])" })); Write-VolumeCache $w[0]
        foreach ($n in $off) { $k = $root.OpenSubKey($n, $true); $k.SetValue('Start', 4, 'DWord'); $k.Close() }
        # the rest is done by Windows itself: its setup runs this command before anybody can sign in, over the whole screen (the first installation starts the same way). update.ps1 takes it out again
        $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('F6_SYS\Setup', $true); $k.SetValue('CmdLine', 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\f6woa\new\setup\update.ps1 -Install -Repair'); $k.SetValue('SetupType', 2, 'DWord'); $k.Close()
    } finally { $root.Close() }
    if (-not $off.Count) { throw 'this Windows has none of the drivers' }; Say "$($off.Count) drivers of the phone switched off until the new ones are in"
}
# The repaired Windows starts from memory once, nothing is flashed, so the slot keeps its mark "successful". Without that mark (somebody flashed the start image by hand) the bootloader gives up
# after 7 starts, maybe in the middle of the repair: then the start image is written and marked through the recovery, as in the first installation
function Start-Repaired {
    $m = Set-SlotA $Fastboot $Backup 6>&1 | ForEach-Object { if ($_ -is [Management.Automation.InformationRecord]) { Say "$_" | Out-Host } else { $_ } }; if ($m) { throw $m }
    if ((Invoke-Fastboot 'getvar slot-successful:a') -match 'slot-successful:a:\s*no') {
        if ($own) { throw 'the start image of your own (KeepBoot) is not marked as good, the phone would give up on it after 7 starts. Write and mark it through the recovery; the repair then goes on by itself' }
        if (-not $Adb -or -not $Backup) { throw 'the start image in the phone is not marked as good, the phone would give up on it after 7 starts. Run setup\make_permanent.ps1 (installer: "Install Windows"); the repair then goes on by itself' }
        Say 'The start image in the phone is not marked as good, the phone would give up on it after 7 starts. Writing and marking it through the recovery ...'
        powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\make_permanent.ps1" -Backup $Backup -Adb $Adb -Fastboot $Fastboot | ForEach-Object { Say "  $_" }; if ($LASTEXITCODE) { throw 'the start image could not be written' }; return
    }
    $r = Invoke-Fastboot "boot `"$kit\boot.img`""; if ($r -match 'FAILED') { throw "fastboot: $r" }
}
# Windows' setup runs the update before anybody can sign in, and update.ps1 takes the command out again at once. A repair that has not come to its end stays a repair: the drivers are still off then
function Set-UpdateCommand {
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('F6_SYS\Setup', $true)
    try {
        if ([int]$k.GetValue('SetupType') -eq 2 -and "$($k.GetValue('CmdLine'))" -match 'update\.ps1 -Install -Repair') { Say 'a repair of this phone is not finished yet: it goes on with the new drivers'; return }
        $k.SetValue('CmdLine', 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\f6woa\new\setup\update.ps1 -Install -FromPC'); $k.SetValue('SetupType', 2, 'DWord')
    } finally { $k.Close() }
}
$image = $null; $phone = $null; $hives = @()
try {
    if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'please start PowerShell as administrator' }
    if (-not $stays -and (-not $Iso -or -not (Test-Path $Iso))) { throw 'give the Windows 11 ARM64 image with -Iso' }
    if ([bool]$Windows -ne [bool]$Esp) { throw '-Windows and -Esp belong together' }
    # the kit must be complete: a missing file shows up as a crash on the phone much later
    $sums = [IO.File]::ReadAllText("$PSScriptRoot\checksums.json") | ConvertFrom-Json; $bad = @($sums.PSObject.Properties | Where-Object { -not (Test-Path (Join-Path $kit $_.Name)) -or (Get-FileHash (Join-Path $kit $_.Name)).Hash -ne $_.Value })
    if ($bad.Count) { throw "the kit is damaged, build it again: $($bad[0].Name)" }; Say "kit complete: $(@($sums.PSObject.Properties).Count) files"

    if ($Windows) { $w = $Windows; $e = $Esp; if ($w -eq $env:SystemDrive -or $e -eq $env:SystemDrive) { throw 'that is this PC, not the phone' } }
    else {
        $sw = [Diagnostics.Stopwatch]::StartNew(); $sent = -100; $phone = Find-Phone; if (-not $phone) { Say "Waiting for the phone in fastboot (hold Volume Down while it starts)$(if ($inside) { ' or in the recovery' })$(if ($Update) { ', or in Mass Storage Mode' }) ..." }
        while (-not $phone) {
            if ($sw.Elapsed.TotalMinutes -gt $WaitMinutes) { throw 'the phone did not show its storage' }; Start-Sleep 1
            if ($Adb -and $sw.Elapsed.TotalSeconds - $sent -gt 25 -and (cmd.exe /c "`"$Adb`" devices 2>&1") -match '\srecovery\s*$') { Say 'the phone is in the recovery, going to fastboot'; cmd.exe /c "`"$Adb`" reboot bootloader 2>&1" | Out-Null; Start-Sleep 5 }
            if ($sw.Elapsed.TotalSeconds - $sent -gt 25 -and (Invoke-Fastboot 'devices') -match 'fastboot') {
                if ((Invoke-Fastboot 'getvar product') -notmatch 'product:\s*peridot') { throw 'the phone in fastboot is not a Poco F6 (peridot)' }
                $m = Set-SlotA $Fastboot $Backup 6>&1 | ForEach-Object { if ($_ -is [Management.Automation.InformationRecord]) { Say "$_" | Out-Host } else { $_ } }; if ($m) { throw $m }
                $r = Invoke-Fastboot "boot `"$kit\boot.img`""; $sent = $sw.Elapsed.TotalSeconds; if ($r -match 'FAILED') { throw "fastboot: $r" }
                Say 'NOW: keep pressing Volume Up on the phone until a menu appears, then choose "Mass Storage Mode"'
            }
            $phone = Find-Phone
        }
        $phone = Wait-Settled; Say "phone found: disk $($phone.Disk) '$($phone.Name)', Windows partition $([math]::Round($phone.Win.Size / 1GB)) GB"
        if (-not $stays) {
            $w = Get-Letter Win; $x = @(Get-ChildItem "$w\" -Force -ErrorAction SilentlyContinue | Where-Object Name -notin '$RECYCLE.BIN', 'System Volume Information')
            if ($x.Count -and -not $Yes -and (Read-Host "The Windows partition of the phone is NOT empty ($(($x | Select-Object -First 4).Name -join ', ')). Type ERASE to delete everything on it") -cne 'ERASE') { throw 'stopped, nothing was changed' }
            Get-Part Win | Format-Volume -FileSystem NTFS -AllocationUnitSize 4096 -NewFileSystemLabel 'Windows' -Confirm:$false | Out-Null
            Say 'Windows partition formatted'
        }
        $w = Get-Letter Win
        if ($Update) { for ($i = 0; $i -lt 30 -and -not (Test-Path "$w\Windows\System32\ntoskrnl.exe"); $i++) { Start-Sleep 1 } } else {
        $e = Get-Letter Esp
        # partition.ps1 formatted the start partition in the recovery (not here, so that it does not depend on the PC)
        # a drive with a letter is not always readable at once
        for ($i = 0; $i -lt 30 -and ((Get-Volume -DriveLetter $e[0] -ErrorAction SilentlyContinue).FileSystemType -ne 'FAT32' -or ($stays -and -not (Test-Path "$w\Windows\System32\ntoskrnl.exe"))); $i++) { Start-Sleep 1 }
        if ((Get-Volume -DriveLetter $e[0]).FileSystemType -ne 'FAT32') { throw 'the start partition is not formatted. Run partition\partition.ps1 first' }
        if (-not $stays -and (Test-Path "$e\EFI")) { Remove-Item "$e\EFI" -Recurse -Force }
        }
    }

    if (-not $stays) {
        $image = Mount-DiskImage -ImagePath (Resolve-Path $Iso).Path -Access ReadOnly -PassThru; Start-Sleep 1; $s = "$(($image | Get-Volume).DriveLetter):\sources"
        $wim = @("$s\install.wim", "$s\install.esd" | Where-Object { Test-Path $_ })[0]; if (-not $wim) { throw 'no install.wim in this image' }
        $i = @(Get-WindowsImage -ImagePath $wim | Where-Object ImageName -eq $Edition); if ($i.Count -ne 1) { throw "no '$Edition' in it. There are: $((Get-WindowsImage -ImagePath $wim).ImageName -join ', ')" }
        $d = Get-WindowsImage -ImagePath $wim -Index $i[0].ImageIndex; if ($d.Architecture -ne 12) { throw 'this is not a Windows for ARM64' }
        if ($d.Build -lt 26300) { throw "this is build $($d.Build); the graphics driver needs Windows 11 26H2 (26300) or newer" }
        Say "copying $Edition, build $($d.Build). This takes 10 to 30 minutes ..."
        Invoke-Step 'copying Windows (see C:\Windows\Logs\DISM\dism.log)' { dism.exe /English /Apply-Image "/ImageFile:$wim" "/Index:$($i[0].ImageIndex)" "/ApplyDir:$w\" /Verify }; Say 'Windows is on the phone'
    }
    $nt = "$w\Windows\System32\ntoskrnl.exe"; if (-not (Test-Path $nt)) { throw "$w has no Windows" }
    $b = New-Object byte[] 4096; $f = [IO.File]::OpenRead($nt); [void]$f.Read($b, 0, 4096); $f.Close(); if ([BitConverter]::ToUInt16($b, [BitConverter]::ToInt32($b, 60) + 4) -ne 0xAA64) { throw "$w is not a Windows for ARM64" }

    if ($inside) {
        Open-Hive F6_SOFT SOFTWARE; $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('F6_SOFT\F6WoA', $true); $stage = 0
        if ($k) { $stage = [int]$k.GetValue('Stage'); $own = [bool]$k.GetValue('KeepBoot'); if ($Update -and $stage -ge 4) { $k.SetValue('Update', 'waits for the start') }; $k.Close() }; Close-Hives      # the result of an update before this one must not count
        if ($stage -lt 4) { throw "the first setup of this Windows never came to its end, so there is nothing to $(if ($Update) { 'update' } else { 'repair' }). Do the step 'Copy Windows' again instead" }
    }
    # The kit goes to C:\f6woa, readable only for the system and administrators: it holds keys and addresses of this phone
    New-Item -ItemType Directory -Force "$w\f6woa" | Out-Null; Invoke-Step 'permissions' { icacls.exe "$w\f6woa" /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' /Q }
    if ($inside) {      # update.ps1 finds it where an update over USB is unpacked, too
        if ((Get-Volume -DriveLetter $w[0]).SizeRemaining -lt 4GB) { throw 'the phone has less than 4 GB free in Windows' }; Say 'copying the drivers to the phone ...'
        # a repair before this one did not come to its end: how far it was
        if ($Repair -and (Test-Path "$w\f6woa\repair_round.txt") -and (Test-Path "$w\f6woa\update.log")) { Say 'the repair before this one ended like this:'; Get-Content "$w\f6woa\update.log" -Tail 12 -Encoding UTF8 | ForEach-Object { Say "   $_" } }
        robocopy.exe $kit "$w\f6woa\new" /MIR /XF install.log /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw 'copying the kit failed' }; Remove-Item "$w\f6woa\repair_round.txt" -Force -ErrorAction SilentlyContinue
        # what Windows kept for waking up (hibernation, Fast Startup) does not fit any more: it has to start fresh
        if (Test-Path "$w\hiberfil.sys") {      # only Windows itself may delete it, so it has to be taken over first
            takeown.exe /F "$w\hiberfil.sys" /A | Out-Null; icacls.exe "$w\hiberfil.sys" /grant '*S-1-5-32-544:F' /Q | Out-Null; Remove-Item "$w\hiberfil.sys" -Force
        }
    } else {
        foreach ($d in 'drivers', 'setup') { robocopy.exe "$kit\$d" "$w\f6woa\$d" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "copying $d failed" } }
    }; $global:LASTEXITCODE = 0
    if (-not $inside) {
    # Answers for the first start: language, keyboard and time zone as on this PC
    $x = [IO.File]::ReadAllText("$PSScriptRoot\unattend.xml"); $keys = @(Get-WinUserLanguageList | ForEach-Object { $_.InputMethodTips } | Where-Object { $_ -match '^[0-9A-Fa-f]{4}:[0-9A-Fa-f]{8}$' } | Select-Object -Unique -First 3); if (-not $keys) { $keys = @('0409:00000409') }
    $x = $x.Replace('@TIMEZONE@', [Security.SecurityElement]::Escape((Get-TimeZone).Id)).Replace('@KEYBOARDS@', ($keys -join ';')).Replace('@FORMATS@', (Get-Culture).Name); if ($x -match '@[A-Z]+@') { throw 'answer file' }
    [void][xml]$x; New-Item -ItemType Directory -Force "$w\Windows\Panther" | Out-Null; [IO.File]::WriteAllText("$w\Windows\Panther\unattend.xml", $x, (New-Object Text.UTF8Encoding $false))
    }
    if ($Update) {
        Open-Hive F6_SYS SYSTEM; Set-UpdateCommand; Close-Hives; Write-VolumeCache $w[0]; Say 'the update is on the phone'
        if ($phone) { $q = Get-Part Win; foreach ($a in @($q.AccessPaths | Where-Object { $_ -match '^[A-Z]:\\$' })) { $q | Remove-PartitionAccessPath -AccessPath $a } }
        Say 'ALL STEPS DONE. Hold Power for about 10 seconds until the phone restarts, then let go. Windows installs the update before the sign-in and restarts once by itself.'; exit 0
    }
    # Before the very first start: interrupts must stay on their core, otherwise the phone can reset without a word (reason: machine_setup.ps1, point 1)
    Open-Hive F6_SYS SYSTEM; $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('F6_SYS\Select'); $set = '{0:000}' -f [int]$k.GetValue('Current'); $k.Close()
    Invoke-Step 'interrupt setting' { reg.exe add "HKLM\F6_SYS\ControlSet$set\Control\Session Manager\Kernel" /v InterruptSteeringFlags /t REG_DWORD /d 1 /f }; if ($Repair) { Disable-Drivers $set }
    Close-Hives; Say 'kit and settings are on the phone'

    $bcd = "$e\EFI\Microsoft\Boot\BCD"; if ($Repair) { Get-ChildItem "$e\EFI\Microsoft\Boot" -Filter 'BCD*' -File -Force -ErrorAction SilentlyContinue | Remove-Item -Force }      # the list of what to start may be the broken part
    Invoke-Step 'start files' { bcdboot.exe "$w\Windows" /s $e /f UEFI }
    foreach ($o in 'testsigning on', 'nointegritychecks on', 'recoveryenabled no', 'bootstatuspolicy ignoreallfailures') { $k = $o.Split(' '); Invoke-Step "start setting $o" { bcdedit.exe /store $bcd /set '{default}' $k[0] $k[1] } }
    foreach ($f in "$e\EFI\Boot\bootaa64.efi", "$e\EFI\Microsoft\Boot\bootmgfw.efi", "$w\Windows\System32\winload.efi", "$w\f6woa\setup\phone_setup.ps1") { if (-not (Test-Path $f)) { throw "$f is missing" } }
    foreach ($q in $w, $e) { Write-VolumeCache $q[0] }
    if ($phone) { foreach ($q in 'Esp', 'Win') { $q = Get-Part $q; foreach ($a in @($q.AccessPaths | Where-Object { $_ -match '^[A-Z]:\\$' })) { $q | Remove-PartitionAccessPath -AccessPath $a } } }
    if ($Repair) {
        Say 'NOW: hold Power for about 10 seconds until the phone restarts, and keep holding Volume Down until fastboot appears'; $sw = [Diagnostics.Stopwatch]::StartNew(); Start-Sleep 5
        while ($phone -and (Invoke-Fastboot 'devices') -notmatch 'fastboot') { if ($sw.Elapsed.TotalMinutes -gt 10) { Say 'ALL STEPS DONE. The phone did not come to fastboot. Start it as always, the repair goes on by itself in Windows.'; exit 0 }; Start-Sleep 1 }
        if ($phone) { Start-Repaired }
        Say 'ALL STEPS DONE. Windows starts on the phone now, puts the drivers in and restarts once or twice by itself. The phone shows each step.'; exit 0
    }
    Say 'ALL STEPS DONE. On the phone: hold Power for about 10 seconds until it restarts, and hold Volume Down to get into fastboot.'
    Say 'Next step: setup\make_permanent.ps1. Then the phone starts Windows by itself and sets itself up; it restarts several times.'
} catch { Say "STOPPED: $($_.Exception.Message) (line $($_.InvocationInfo.ScriptLineNumber))"; $failed = $true }
finally { if ($hives) { try { Close-Hives } catch { Say 'The settings of the phone''s Windows are still open here. Restart the PC before you unplug the phone.' } }; if ($image) { Dismount-DiskImage -ImagePath $image.ImagePath | Out-Null } }
if ($failed) { exit 1 }
