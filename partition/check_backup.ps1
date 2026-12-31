# Looks whether a backup made earlier with backup.ps1 is complete and undamaged. Only reads.
#   check_backup.ps1 -Backup <folder>
param([Parameter(Mandatory)][string]$Backup)
$ErrorActionPreference = 'Stop'; if (-not (Test-Path $Backup -PathType Container)) { "STOP: $Backup does not exist"; exit 1 }
$need = 'boot_a', 'boot_b', 'vendor_boot_a', 'recovery_a', 'persist', 'modemst1', 'modemst2', 'fsg', 'fsc', 'super', 'modem_a', 'dsp_a', 'bluetooth_a', 'gpt_sda_first1M', 'gpt_sda_last1M'
$miss = @($need | Where-Object { -not (Test-Path "$Backup\$_.img") }); if ($miss) { "STOP: this is not a complete backup, missing: $(($miss | ForEach-Object { "$_.img" }) -join ', ')"; exit 1 }
$b = [IO.File]::OpenRead("$Backup\gpt_sda_first1M.img"); $x = New-Object byte[] 12288; [void]$b.Read($x, 0, 12288); $b.Close(); $names = for ($o = 8192; $o -lt 12288; $o += 128) { [Text.Encoding]::Unicode.GetString($x, $o + 56, 72).Trim([char]0) }
if ($names -contains 'win' -or $names -notcontains 'userdata') { 'STOP: this backup was made after the phone was divided for Windows. The one from before is needed'; exit 1 }
$list = @{}; foreach ($c in Get-ChildItem $Backup -Filter 'checksums*.csv') { foreach ($r in Import-Csv $c.FullName) { if ($r.SHA256) { $list[$r.Name] = $r.SHA256 } } }
if (-not $list.Count) { 'No list of checksums in this folder: the files are there, but could not be compared.' }
else {
    "comparing $($list.Count) files, this takes about a minute ..."; $bad = @(foreach ($n in $list.Keys) { if (-not (Test-Path "$Backup\$n.img")) { "$n.img missing" } elseif ((Get-FileHash -LiteralPath "$Backup\$n.img").Hash -ne $list[$n]) { "$n.img damaged" } })
    if ($bad) { "STOP: $($bad -join ', ')"; exit 1 }; 'all files are undamaged'
}
'BACKUP OK. It must be the one of this very phone.'
