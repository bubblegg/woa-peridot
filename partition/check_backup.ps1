# Looks whether a backup made earlier with backup.ps1 is complete and undamaged. Only reads.
#   check_backup.ps1 -Backup <folder>
param([Parameter(Mandatory)][string]$Backup)
$ErrorActionPreference = 'Stop'; if (-not (Test-Path $Backup -PathType Container)) { "STOP: $Backup does not exist"; exit 1 }
. "$PSScriptRoot\backup_size.ps1"
$miss = @($NEEDED | Where-Object { -not (Test-Path "$Backup\$_.img") }); if ($miss) { "STOP: this is not a complete backup, missing: $(($miss | ForEach-Object { "$_.img" }) -join ', ')"; exit 1 }
$b = [IO.File]::OpenRead("$Backup\gpt_sda_first1M.img"); $x = New-Object byte[] 12288; [void]$b.Read($x, 0, 12288); $b.Close(); $names = for ($o = 8192; $o -lt 12288; $o += 128) { [Text.Encoding]::Unicode.GetString($x, $o + 56, 72).Trim([char]0) }
if ($names -contains 'win' -or $names -notcontains 'userdata') { 'STOP: this backup was made after the phone was divided for Windows. The one from before is needed'; exit 1 }
$short = @(Get-ShortFiles $Backup); if ($short) { "STOP: this backup is not complete, the copying was broken off: $(($short | ForEach-Object { Format-Short $_ }) -join ', '). Bring the phone to the recovery and press `"Start the backup`": only the missing part is fetched"; exit 1 }; 'every file has its full size'
$list = @{}; foreach ($c in Get-ChildItem $Backup -Filter 'checksums*.csv') { foreach ($r in Import-Csv $c.FullName) { if ($r.SHA256) { $list[$r.Name] = $r.SHA256 } } }
if (-not $list.Count) { 'No list of checksums in this folder: the files are there, but could not be compared.' }
else {
    "comparing $($list.Count) files, this takes about a minute ..."; $bad = @(foreach ($n in $list.Keys) { if (-not (Test-Path "$Backup\$n.img")) { "$n.img missing" } elseif ((Get-FileHash -LiteralPath "$Backup\$n.img").Hash -ne $list[$n]) { "$n.img damaged" } })
    if ($bad) { "STOP: $($bad -join ', ')"; exit 1 }; 'all files are undamaged'
}
'BACKUP OK. It must be the one of this very phone.'
