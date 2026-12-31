# Runs on the PC, as administrator: puts Windows and the kit on the phone.
#   install.ps1 -Iso <Windows 11 ARM64 iso> [-Edition 'Windows 11 Pro'] [-Fastboot <fastboot.exe>]
# The phone waits in fastboot (Volume Down while it starts). The script starts the kit's boot.img from the PC, without writing it, and tells you when to press Volume Up
# for "Mass Storage Mode". It then writes ONLY to the two partitions made by partition\partition.ps1, on a disk that it recognizes as the phone by several signs.
#   -Windows W: -Esp S:   for people who gave both partitions drive letters themselves: nothing is searched and nothing formatted
#   -Yes                  no question before formatting (the installer window has asked)
#   -OnlyKit              Windows is on the phone already: only put the kit and the start settings there again
param([string]$Iso, [string]$Edition = 'Windows 11 Pro', [string]$Fastboot = 'fastboot.exe', [ValidatePattern('^[A-Za-z]:$')][string]$Windows, [ValidatePattern('^[A-Za-z]:$')][string]$Esp, [switch]$OnlyKit, [switch]$Yes, [int]$WaitMinutes = 20)
$ErrorActionPreference = 'Stop'; $kit = Split-Path $PSScriptRoot; $log = Join-Path $kit 'install.log'
function Say([string]$s) { "$(Get-Date -Format HH:mm:ss) $s" | Tee-Object -FilePath $log -Append }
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
function Get-Letter($part) {
    $part = Get-Partition -DiskNumber $part.DiskNumber -PartitionNumber $part.PartitionNumber
    if ($part.DriveLetter -and [int]$part.DriveLetter) { return "$($part.DriveLetter):" }
    $l = [char[]](80..90) | Where-Object { -not (Test-Path "$($_):\") } | Select-Object -First 1; $part | Add-PartitionAccessPath -AccessPath "$($l):\"; "$($l):"
}
function Invoke-Step([string]$what, [scriptblock]$do) { & $do | Out-Null; if ($LASTEXITCODE) { throw "$what failed ($LASTEXITCODE)" } }
$image = $null; $phone = $null; $hive = $false
try {
    if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'please start PowerShell as administrator' }
    if (-not $OnlyKit -and (-not $Iso -or -not (Test-Path $Iso))) { throw 'give the Windows 11 ARM64 image with -Iso' }
    if ([bool]$Windows -ne [bool]$Esp) { throw '-Windows and -Esp belong together' }
    # the kit must be complete: a missing file shows up as a crash on the phone much later
    $sums = [IO.File]::ReadAllText("$PSScriptRoot\checksums.json") | ConvertFrom-Json; $bad = @($sums.PSObject.Properties | Where-Object { -not (Test-Path (Join-Path $kit $_.Name)) -or (Get-FileHash (Join-Path $kit $_.Name)).Hash -ne $_.Value })
    if ($bad.Count) { throw "the kit is damaged, build it again: $($bad[0].Name)" }; Say "kit complete: $(@($sums.PSObject.Properties).Count) files"

    if ($Windows) { $w = $Windows; $e = $Esp; if ($w -eq $env:SystemDrive -or $e -eq $env:SystemDrive) { throw 'that is this PC, not the phone' } }
    else {
        $sw = [Diagnostics.Stopwatch]::StartNew(); $sent = -100; $phone = Find-Phone; if (-not $phone) { Say 'Waiting for the phone in fastboot (hold Volume Down while it starts) ...' }
        while (-not $phone) {
            if ($sw.Elapsed.TotalMinutes -gt $WaitMinutes) { throw 'the phone did not show its storage' }; Start-Sleep 1
            if ($sw.Elapsed.TotalSeconds - $sent -gt 25 -and (Invoke-Fastboot 'devices') -match 'fastboot') {
                if ((Invoke-Fastboot 'getvar product') -notmatch 'product:\s*peridot') { throw 'the phone in fastboot is not a Poco F6 (peridot)' }
                $r = Invoke-Fastboot "boot `"$kit\boot.img`""; $sent = $sw.Elapsed.TotalSeconds; if ($r -match 'FAILED') { throw "fastboot: $r" }
                Say 'NOW: keep pressing Volume Up on the phone until a menu appears, then choose "Mass Storage Mode"'
            }
            $phone = Find-Phone
        }
        Start-Sleep 3; Say "phone found: disk $($phone.Disk) '$($phone.Name)', Windows partition $([math]::Round($phone.Win.Size / 1GB)) GB"
        if (-not $OnlyKit) {
            $w = Get-Letter $phone.Win; $x = @(Get-ChildItem "$w\" -Force -ErrorAction SilentlyContinue | Where-Object Name -notin '$RECYCLE.BIN', 'System Volume Information')
            if ($x.Count -and -not $Yes -and (Read-Host "The Windows partition of the phone is NOT empty ($(($x | Select-Object -First 4).Name -join ', ')). Type ERASE to delete everything on it") -cne 'ERASE') { throw 'stopped, nothing was changed' }
            Get-Partition -DiskNumber $phone.Disk -PartitionNumber $phone.Win.PartitionNumber | Format-Volume -FileSystem NTFS -AllocationUnitSize 4096 -NewFileSystemLabel 'Windows' -Confirm:$false | Out-Null
            Say 'Windows partition formatted'
        }
        $w = Get-Letter $phone.Win; $e = Get-Letter $phone.Esp
        # partition.ps1 formatted the start partition in the recovery (not here, so that it does not depend on the PC)
        if ((Get-Volume -DriveLetter $e[0]).FileSystemType -ne 'FAT32') { throw 'the start partition is not formatted. Run partition\partition.ps1 first' }
        if (-not $OnlyKit -and (Test-Path "$e\EFI")) { Remove-Item "$e\EFI" -Recurse -Force }
    }

    if (-not $OnlyKit) {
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

    # The kit goes to C:\f6woa, readable only for the system and administrators: it holds keys and addresses of this phone
    New-Item -ItemType Directory -Force "$w\f6woa" | Out-Null; Invoke-Step 'permissions' { icacls.exe "$w\f6woa" /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' /Q }
    foreach ($d in 'drivers', 'setup') { robocopy.exe "$kit\$d" "$w\f6woa\$d" /MIR /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "copying $d failed" } }; $global:LASTEXITCODE = 0
    # Answers for the first start: language, keyboard and time zone as on this PC
    $x = [IO.File]::ReadAllText("$PSScriptRoot\unattend.xml"); $keys = @(Get-WinUserLanguageList | ForEach-Object { $_.InputMethodTips } | Where-Object { $_ -match '^[0-9A-Fa-f]{4}:[0-9A-Fa-f]{8}$' } | Select-Object -Unique -First 3); if (-not $keys) { $keys = @('0409:00000409') }
    $x = $x.Replace('@TIMEZONE@', [Security.SecurityElement]::Escape((Get-TimeZone).Id)).Replace('@KEYBOARDS@', ($keys -join ';')).Replace('@FORMATS@', (Get-Culture).Name); if ($x -match '@[A-Z]+@') { throw 'answer file' }
    [void][xml]$x; New-Item -ItemType Directory -Force "$w\Windows\Panther" | Out-Null; [IO.File]::WriteAllText("$w\Windows\Panther\unattend.xml", $x, (New-Object Text.UTF8Encoding $false))
    # Before the very first start: interrupts must stay on their core, otherwise the phone can reset without a word (reason: machine_setup.ps1, point 1)
    Invoke-Step 'opening the settings of the new Windows' { reg.exe load HKLM\F6_SYS "$w\Windows\System32\config\SYSTEM" }; $hive = $true
    Invoke-Step 'interrupt setting' { reg.exe add 'HKLM\F6_SYS\ControlSet001\Control\Session Manager\Kernel' /v InterruptSteeringFlags /t REG_DWORD /d 1 /f }
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); Invoke-Step 'closing the settings of the new Windows' { reg.exe unload HKLM\F6_SYS }; $hive = $false; Say 'kit and settings are on the phone'

    Invoke-Step 'start files' { bcdboot.exe "$w\Windows" /s $e /f UEFI }; $bcd = "$e\EFI\Microsoft\Boot\BCD"
    foreach ($o in 'testsigning on', 'nointegritychecks on', 'recoveryenabled no', 'bootstatuspolicy ignoreallfailures') { $k = $o.Split(' '); Invoke-Step "start setting $o" { bcdedit.exe /store $bcd /set '{default}' $k[0] $k[1] } }
    foreach ($f in "$e\EFI\Boot\bootaa64.efi", "$e\EFI\Microsoft\Boot\bootmgfw.efi", "$w\Windows\System32\winload.efi", "$w\f6woa\setup\phone_setup.ps1") { if (-not (Test-Path $f)) { throw "$f is missing" } }
    foreach ($q in $w, $e) { Write-VolumeCache $q[0] }
    if ($phone) { foreach ($q in $phone.Esp, $phone.Win) { $q = Get-Partition -DiskNumber $phone.Disk -PartitionNumber $q.PartitionNumber; foreach ($a in @($q.AccessPaths | Where-Object { $_ -match '^[A-Z]:\\$' })) { $q | Remove-PartitionAccessPath -AccessPath $a } } }
    Say 'ALL STEPS DONE. On the phone: hold Power for about 10 seconds until it restarts, and hold Volume Down to get into fastboot.'
    Say 'Next step: setup\make_permanent.ps1. Then the phone starts Windows by itself and sets itself up; it restarts several times.'
} catch { Say "STOPPED: $($_.Exception.Message) (line $($_.InvocationInfo.ScriptLineNumber))"; $failed = $true }
finally { if ($hive) { [GC]::Collect(); [GC]::WaitForPendingFinalizers(); reg.exe unload HKLM\F6_SYS | Out-Null; if ($LASTEXITCODE) { Say 'The settings of the phone''s Windows are still open here. Restart the PC before you unplug the phone.' } }; if ($image) { Dismount-DiskImage -ImagePath $image.ImagePath | Out-Null } }
if ($failed) { exit 1 }
