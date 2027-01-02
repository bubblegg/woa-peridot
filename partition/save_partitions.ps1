# Poco F6 (peridot): saves chosen partitions, or all of them, to the PC. For the tab "Tools" of the installer window, or by hand. Only reads from the phone; each copy is compared with it by SHA-256.
# The phone must be in a recovery with root access over adb. Works also when Windows is on the phone. Your apps and files (userdata) and the Windows partition (win) are left out.
#   save_partitions.ps1 -List <file.json>             which partitions there are, with their sizes
#   save_partitions.ps1 -Out <new folder> -Only boot_a,persist     only these. "gpt" stands for the partition tables
#   save_partitions.ps1 -Out <new folder> -All        all of them and the partition tables, about 11 GB: the same as backup.ps1 makes
# Keep the files private: persist, modemst1, modemst2, fsg and fsc hold this phone's own calibration and radio data.
param([string]$Out, [string]$Only, [switch]$All, [string]$List, [string]$Adb = 'adb.exe')
$ErrorActionPreference = 'Stop'; function Stop-Here([string]$m) { "STOP: $m"; exit 1 }
if (-not $List -and (-not $Out -or [bool]$Only -eq [bool]$All)) { Stop-Here 'say where to (-Out), and either -Only <names> or -All' }
if ($Out) { $Out = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out)); if ((Test-Path -LiteralPath $Out) -and @(Get-ChildItem -LiteralPath $Out -Force).Count) { Stop-Here "$Out is not empty. Nothing is overwritten, choose a new folder" } }
. "$PSScriptRoot\recovery.ps1"; . "$PSScriptRoot\phone_parts.ps1"; $m = Test-Recovery $Adb; if ($m) { Stop-Here $m }
$l = @(Get-PhoneParts $Adb); $luns = @($l | Where-Object Name -match '^sd[a-z]$'); $divided = $l.Name -contains 'win'
$parts = @($l | Where-Object { $_.Name -match '^[\w.-]+$' -and $_.Name -notmatch '^(sd[a-z]|userdata|win)$' -and $_.Dev -notmatch '/(dm-|mapper/)' } | Sort-Object Size)      # dm-* (system, vendor, ...) are inside super
if ($parts.Count -lt 100 -or $luns.Count -lt 6) { Stop-Here "the phone shows only $($parts.Count) partitions on $($luns.Count) storage units, that cannot be all. Start the recovery again" }
if ($List) { [IO.File]::WriteAllText($List, (@{ divided = $divided; parts = @(@{ Name = 'gpt'; Size = $luns.Count * 2MB }) + @($parts | ForEach-Object { @{ Name = $_.Name; Size = $_.Size } }) } | ConvertTo-Json -Depth 3)); "the phone has $($parts.Count) partitions that can be saved"; if (-not $Out) { exit 0 } }

$tables = [bool]$All
if ($Only) { $want = @($Only -split '[,\s]+' | Where-Object { $_ } | Select-Object -Unique); $miss = @($want | Where-Object { $_ -ne 'gpt' -and $_ -notin $parts.Name }); if ($miss) { Stop-Here "the phone has no partition $($miss -join ', ')" }; $tables = $want -contains 'gpt'; $parts = @($parts | Where-Object Name -in $want) }
$need = [long]($parts | Measure-Object Size -Sum).Sum + $(if ($tables) { $luns.Count * 2MB } else { 0 }); $free = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($Out)).AvailableFreeSpace
if ($free -lt $need + 1GB) { Stop-Here "only $([math]::Round($free / 1GB, 1)) GB are free there, $([math]::Round($need / 1GB + 1, 1)) GB are needed" }
New-Item -ItemType Directory -Force $Out | Out-Null; "saving $($parts.Count) partitions$(if ($tables) { ' and the partition tables' }), $([math]::Round($need / 1MB)) MB, to $Out"
$res = @(); if ($tables) { $res += @(Copy-Tables $Adb $Out $luns) }; $n = 0
foreach ($p in $parts) {
    $n++; if (-not $All -or $n % 20 -eq 0) { "$n of $($parts.Count): $($p.Name), $(if ($p.Size -ge 1MB) { "$([math]::Round($p.Size / 1MB, 1)) MB" } else { "$([math]::Round($p.Size / 1KB)) KB" })" }
    $r = Copy-Part $Adb $Out $p.Name "if=$($p.Dev) bs=1048576" $p.Size; $res += $r
    if ($r.Result -ne 'same' -and "$(cmd.exe /c "`"$Adb`" get-state 2>&1")" -notmatch 'recovery') { break }
}
# a file that is not the same as on the phone is worth nothing, and must not look like a good one
$bad = @($res | Where-Object Result -ne 'same'); foreach ($x in $bad) { Remove-Item -LiteralPath "$Out\$($x.Name).img" -Force -ErrorAction SilentlyContinue }
$good = @($res | Where-Object Result -eq 'same'); $good | Export-Csv "$Out\$(if ($bad) { 'unfinished' } elseif ($All) { 'checksums_all' } else { 'checksums' }).csv" -NoTypeInformation -Encoding utf8
if ($bad) { Stop-Here "$($bad[0].Name) could not be saved: the connection broke off, or the copy was not the same as on the phone. Saved and right so far: $($good.Count), in $Out. Try another cable or port and save again" }
if ($All) { $l | Export-Csv "$Out\partition_list_all.csv" -NoTypeInformation -Encoding utf8 }
"SAVED: $($good.Count) files, all the same as on the phone, in $Out"
if ($All -and $divided) { 'NOTE: this phone is divided for Windows already. For installing, the backup from before that is still the one to use.' } elseif ($All) { 'BACKUP COMPLETE. Copy the folder to a second place.' }