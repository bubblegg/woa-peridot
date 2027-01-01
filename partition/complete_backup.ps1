# Runs on the PC: finds files of a backup that are cut off (the copying was broken off, or the disk was full) and fetches only those from the phone again.
# Works also when the phone is divided for Windows already: that changes only the data partition and rawdump; every other partition is where it was.
#   complete_backup.ps1 -Backup <folder> [-Adb <adb.exe>] [-Fastboot <fastboot.exe>]     the phone may be in the recovery or in fastboot; it is only needed when something is missing
#   -Check     only looks, asks the phone nothing. Ends with 1 when something is missing
param([Parameter(Mandatory)][string]$Backup, [string]$Adb = 'adb.exe', [string]$Fastboot = 'fastboot.exe', [switch]$Check, [int]$WaitMinutes = 10)
$ErrorActionPreference = 'Stop'; . "$PSScriptRoot\backup_size.ps1"; $Backup = (Resolve-Path -LiteralPath $Backup).Path
function Stop-Here([string]$m) { "STOP: $m"; exit 1 }
function Get-Out([string]$exe, [string]$a) { (cmd.exe /c "`"$exe`" $a 2>&1") -join "`n" }
$short = @(Get-ShortFiles $Backup); if (-not $short) { 'backup: every file has its full size'; exit 0 }
foreach ($s in $short) { "backup: $(Format-Short $s)" }
if ($Check) { Stop-Here "the backup is not complete: $(Format-Short $short[0]). Tick `"Repair`": it fetches the missing part from the phone first" }
# this one is not Android's any more once Windows starts by itself
if ($short.Name -contains 'boot_a') { Stop-Here 'boot_a.img in the backup is not complete, and the phone may hold the start image of Windows there by now. Take boot_a.img from your own copy of the backup, or boot.img from the system that was on the phone' }
$need = ($short | Measure-Object Want -Maximum).Maximum; $free = (Get-PSDrive $Backup.Substring(0, 1)).Free + ($short | Measure-Object Have -Sum).Sum
if ($free -lt $need + 1GB) { Stop-Here "the disk of the backup has too little room: $([math]::Round($need / 1GB + 1, 1)) GB are needed" }

. "$PSScriptRoot\recovery.ps1"; . "$PSScriptRoot\..\setup\slot.ps1"; $sw = [Diagnostics.Stopwatch]::StartNew(); $said = $false
while ($true) {
    if ((Get-Out $Adb 'get-state') -match 'recovery') { break }
    if ((Get-Out $Fastboot 'devices') -match 'fastboot') {
        if ((Get-Out $Fastboot 'getvar product') -notmatch 'product:\s*peridot') { Stop-Here 'the phone in fastboot is not a Poco F6 (peridot)' }
        $m = Set-SlotA $Fastboot $Backup; if ($m) { Stop-Here $m }
        # the recovery starts with Android's kernel in boot_a. The start image of Windows is written again at the end of the repair
        $r = Get-Out $Fastboot "flash boot_a `"$Backup\boot_a.img`""; if ($r -notmatch 'Finished') { Stop-Here "fastboot: $r" }
        'starting the recovery ...'; $null = Get-Out $Fastboot 'reboot recovery'; $t = [Diagnostics.Stopwatch]::StartNew()
        while ((Get-Out $Adb 'get-state') -notmatch 'recovery') { if ($t.Elapsed.TotalSeconds -gt 120) { Stop-Here 'no recovery with access for the PC started. Write a recovery such as OrangeFox or TWRP to the phone (fastboot flash recovery_a <file>), start it, and try again' }; Start-Sleep 2 }; Start-Sleep 5; break
    }
    if (-not $said) { $said = $true; Write-Host 'NOW: A part of your backup is missing and is fetched from the phone. Bring the phone to fastboot (hold Volume Down while it starts) or to the recovery.' }
    if ($sw.Elapsed.TotalMinutes -gt $WaitMinutes) { Stop-Here 'no phone in fastboot or in the recovery' }; Start-Sleep 2
}
$m = Test-Recovery $Adb; if ($m) { Stop-Here $m }
function Invoke-Phone([string]$c) { "$((& $Adb shell $c) -join "`n")".Trim() }
# is it the phone of this backup? Its calibration is on no other one
$p = (Invoke-Phone 'dd if=/dev/block/by-name/fsg bs=1048576 2>/dev/null | sha256sum') -split '\s+'; if ($p[0] -ne (Get-FileHash -LiteralPath "$Backup\fsg.img").Hash) { Stop-Here 'this is not the phone that the backup was made of' }

foreach ($s in $short) {
    $at = (Invoke-Phone "r=`$(readlink -f /dev/block/by-name/$($s.Name)); echo `$(blockdev --getsize64 `$r) `$(cat /sys/class/block/`$(basename `$r)/start)") -split '\s+'      # start: in units of 512 bytes, whatever the storage has
    if ($at.Count -ne 2 -or [long]$at[0] -ne $s.Want -or [long]$at[1] * 512 -ne $s.From) { Stop-Here "$($s.Name) is not where it was when the backup was made" }
    $f = "$Backup\$($s.Name).img"; $new = "$f.new"; $ok = $false; $o = [IO.File]::Open($f, 'OpenOrCreate', 'Write'); $o.SetLength(1); $o.Close()      # it is useless, and both do not always fit on the disk. One byte stays, so that it still counts as missing
    foreach ($try in 1, 2) {
        "fetching $($s.Name) from the phone, $([math]::Round($s.Want / 1GB, 1)) GB ..."
        $j = Start-Process cmd.exe -ArgumentList "/c `"`"$Adb`" exec-out `"dd if=/dev/block/by-name/$($s.Name) bs=1048576 2>/dev/null`" > `"$new`"`"" -WindowStyle Hidden -PassThru; $null = $j.Handle; $last = 0
        while (-not $j.HasExited) { Start-Sleep 1; $n = if (Test-Path -LiteralPath $new) { [IO.FileInfo]::new($new).Length } else { 0 }; $pc = [int][math]::Floor($n * 10 / $s.Want) * 10; if ($pc -gt $last -and $pc -lt 100) { $last = $pc; "  $pc %" } }
        if ((Test-Path -LiteralPath $new) -and (Get-Item -LiteralPath $new).Length -eq $s.Want) {
            '  comparing it with the phone ...'; $p = (Invoke-Phone "dd if=/dev/block/by-name/$($s.Name) bs=1048576 2>/dev/null | sha256sum") -split '\s+'
            if ($p[0] -eq (Get-FileHash -LiteralPath $new).Hash) { $ok = $true; break }
        }
    }
    if (-not $ok) { Remove-Item -LiteralPath $new -Force -ErrorAction SilentlyContinue; Stop-Here "$($s.Name) could not be fetched: the connection broke off or the disk is full. Try another cable or port" }; Move-Item -LiteralPath $new $f -Force; "  $($s.Name) is complete"
}
# the list of checksums is written at the end of a backup; one that was broken off has none
if (-not (Get-ChildItem -LiteralPath $Backup -Filter 'checksums*.csv')) {
    'writing the list of checksums ...'; Get-ChildItem -LiteralPath $Backup -Filter '*.img' | ForEach-Object { [pscustomobject]@{ Name = $_.BaseName; Size = $_.Length; SHA256 = (Get-FileHash -LiteralPath $_.FullName).Hash.ToLower(); Result = 'same' } } | Export-Csv "$Backup\checksums_all.csv" -NoTypeInformation -Encoding utf8
} else {
    foreach ($c in Get-ChildItem -LiteralPath $Backup -Filter 'checksums*.csv') { $l = @(Import-Csv $c.FullName); foreach ($r in $l) { if ($r.Name -in $short.Name) { $r.Size = (Get-Item -LiteralPath "$Backup\$($r.Name).img").Length; $r.SHA256 = (Get-FileHash -LiteralPath "$Backup\$($r.Name).img").Hash.ToLower(); $r.Result = 'same' } }; $l | Export-Csv $c.FullName -NoTypeInformation -Encoding utf8 }
}
'BACKUP COMPLETE'
