# Which files of a backup are cut off or missing? The partition tables at the start of every backup say how large each one has to be.
# Needed because the largest file (super.img) is copied last: a copying that was broken off leaves all others whole, and no list of checksums. Used by check_backup.ps1 and complete_backup.ps1.
$NEEDED = 'boot_a', 'boot_b', 'vendor_boot_a', 'recovery_a', 'persist', 'modemst1', 'modemst2', 'fsg', 'fsc', 'super', 'modem_a', 'dsp_a', 'bluetooth_a', 'gpt_sda_first1M', 'gpt_sda_last1M'
function Get-ShortFiles([string]$Backup) {
    foreach ($t in Get-ChildItem -LiteralPath $Backup -Filter 'gpt_*_first1M.img') {
        $b = [IO.File]::ReadAllBytes($t.FullName); if ($b.Length -lt 28672 -or [Text.Encoding]::ASCII.GetString($b, 4096, 8) -ne 'EFI PART') { throw "$($t.Name) in the backup is damaged" }
        $first = [BitConverter]::ToInt64($b, 4096 + 72) * 4096; $n = [BitConverter]::ToInt32($b, 4096 + 80); $z = [BitConverter]::ToInt32($b, 4096 + 84)
        for ($i = 0; $i -lt $n; $i++) {
            $at = $first + $i * $z; if ($at + $z -gt $b.Length) { break }
            $name = [Text.Encoding]::Unicode.GetString($b, $at + 56, 72).Trim([char]0); if (-not $name -or $name -eq 'userdata') { continue }
            $from = [BitConverter]::ToInt64($b, $at + 32) * 4096; $want = ([BitConverter]::ToInt64($b, $at + 40) + 1) * 4096 - $from; $f = "$Backup\$name.img"
            $have = if (Test-Path -LiteralPath $f) { (Get-Item -LiteralPath $f).Length } elseif ($name -in $NEEDED) { 0 } else { continue }
            if ($have -ne $want) { [pscustomobject]@{ Name = $name; Have = [long]$have; Want = [long]$want; From = [long]$from } }
        }
    }
}
function Format-Short($s) { $u, $w = if ($s.Want -ge 1GB) { 1GB, 'GB' } else { 1MB, 'MB' }; if ($s.Have) { "$($s.Name).img has only $([math]::Round($s.Have / $u, 1)) of $([math]::Round($s.Want / $u, 1)) $w" } else { "$($s.Name).img is missing" } }
