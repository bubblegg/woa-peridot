# Poco F6 (peridot): copies every partition except userdata, plus the partition tables, to the PC.
# Only reads from the phone's partitions. Each copy is compared with the phone by SHA-256.
# The phone must be in a recovery with root access over adb (recovery.ps1 tests that). Keep the result private and safe: it holds this phone's own calibration and radio data, which nobody else can give you.
#   backup.ps1 -Out <folder> [-Adb <adb.exe>]     needs about 11 GB and 10 minutes
param([Parameter(Mandatory)][string]$Out, [string]$Adb = 'adb.exe', [string]$Skip = '^userdata$',
      [string]$Only = '.', [long]$MinMB = 0, [long]$MaxMB = 1048576, [string]$Tag = 'all', [switch]$NoGpt)   # split into parts that can run side by side
$Out = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out))
$have = @(Get-ChildItem $Out -Filter "checksums_$Tag.csv" -ErrorAction SilentlyContinue) + @(if ($Tag -eq 'all') { Get-ChildItem $Out -Filter 'checksums*.csv' -ErrorAction SilentlyContinue })
if ($have.Count -and -not @($have | ForEach-Object { Import-Csv $_.FullName } | Where-Object Result -eq 'DIFFERENT').Count) { 'STOP: there is a finished backup in this folder already, it is not overwritten. Use it ("I already have one" in the installer window) or choose another folder'; exit 2 }

. "$PSScriptRoot\recovery.ps1"; . "$PSScriptRoot\phone_parts.ps1"; $m = Test-Recovery $Adb; if ($m) { "STOP: $m"; exit 2 }
New-Item -ItemType Directory -Force $Out | Out-Null

$list = @(Get-PhoneParts $Adb)
$luns  = @($list | Where-Object { $_.Name -match '^sd[a-z]$' })
$parts = @($list | Where-Object { $_.Name -notmatch '^sd[a-z]$' -and $_.Name -notmatch $Skip -and $_.Dev -notmatch '/(dm-|mapper/)' } | Sort-Object Size)   # dm-* (system, vendor, ...) are inside super
if ($parts.Name -contains 'win' -and (Test-Path "$Out\gpt_sda_first1M.img")) { 'The phone is divided for Windows already. Looking for what is missing in the backup from before ...'; & "$PSScriptRoot\complete_backup.ps1" -Backup $Out -Adb $Adb; exit $LASTEXITCODE }
if ($parts.Name -contains 'win') { 'STOP: this phone is divided for Windows already. Use the backup you made before that ("I already have one" in the installer window)'; exit 2 }
$all = $parts.Count; $parts = @($parts | Where-Object { $_.Name -match $Only -and $_.Size -ge $MinMB * 1MB -and $_.Size -lt $MaxMB * 1MB })
$need = ($parts | Measure-Object Size -Sum).Sum
"[$Tag] partitions: $($parts.Count) of $all, total $([math]::Round($need / 1GB, 2)) GB, storage units: $($luns.Count)"
$free = (Get-PSDrive ($Out.Substring(0, 1))).Free
if ($all -lt 100 -or $luns.Count -lt 6) { 'STOP: partition list looks incomplete'; exit 2 }
if ($free -lt $need + 5GB) { "STOP: only $([math]::Round($free / 1GB, 1)) GB free"; exit 2 }

$res = @(); if (-not $NoGpt) { $res += @(Copy-Tables $Adb $Out $luns) }
foreach ($p in $parts) {
    $r = Copy-Part $Adb $Out $p.Name "if=$($p.Dev) bs=1048576" $p.Size; $res += $r
    if ($r.Result -ne 'same' -or $p.Size -gt 200MB) { "$($r.Result) $($p.Name) $([math]::Round($p.Size / 1MB)) MB" }
}
$list | Export-Csv "$Out\partition_list_$Tag.csv" -NoTypeInformation -Encoding utf8
$res | Export-Csv "$Out\checksums_$Tag.csv" -NoTypeInformation -Encoding utf8
$bad = @($res | Where-Object Result -ne 'same')
"[$Tag] copied $($res.Count) files; RESULT: $($bad.Count) different $(($bad.Name) -join ', ')"
if ($bad.Count) { 'STOP: do not go on with a backup that differs. Run this again.'; exit 1 }
if ($Tag -eq 'all' -and $Only -eq '.') { 'BACKUP COMPLETE. Copy the folder to a second place before you go on.' }
