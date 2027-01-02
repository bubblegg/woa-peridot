# Reading partitions of a phone in the recovery. Nothing here writes to the phone. Used by backup.ps1 and save_partitions.ps1, after Test-Recovery:
#   . phone_parts.ps1; $l = Get-PhoneParts <adb.exe>; Copy-Part <adb.exe> <folder> <name> <what dd reads> <size>
function Get-PhoneParts([string]$Adb) {
    # settle the small file systems so that they do not change between copy and check
    & $Adb shell 'sync; for m in /persist /mnt/vendor/persist /metadata; do umount $m 2>/dev/null; done; sync' | Out-Null
    & $Adb shell 'for p in /dev/block/by-name/*; do r=$(readlink -f $p); echo "$(basename $p) $r $(blockdev --getsize64 $r)"; done' |
        ForEach-Object { $f = $_.Trim() -split '\s+'; if ($f.Count -eq 3) { [pscustomobject]@{ Name = $f[0]; Dev = $f[1]; Size = [long]$f[2] } } }
}
# Copies and compares with the phone by SHA-256, at most twice. Large ones say how far they are
function Copy-Part([string]$Adb, [string]$Out, [string]$name, [string]$ddArgs, [long]$size) {
    $f = "$Out\$name.img"; $len = 0; $h = ''
    foreach ($try in 1, 2) {
        if ($size -gt 200MB) { Write-Host "copying $name, $([math]::Round($size / 1GB, 1)) GB ..." }
        $j = Start-Process cmd.exe -ArgumentList "/c `"`"$Adb`" exec-out `"dd $ddArgs 2>/dev/null`" > `"$f`"`"" -WindowStyle Hidden -PassThru; $null = $j.Handle; $last = 0
        while (-not $j.WaitForExit($(if ($size -gt 200MB) { 1000 } else { 20 }))) { if ($size -gt 200MB -and (Test-Path -LiteralPath $f)) { $pc = [int][math]::Floor([IO.FileInfo]::new($f).Length * 10 / $size) * 10; if ($pc -gt $last -and $pc -lt 100) { $last = $pc; Write-Host "  $pc %" } } }
        $len = if (Test-Path -LiteralPath $f) { (Get-Item -LiteralPath $f).Length } else { 0 }; if ($len -ne $size) { continue }
        if ($size -gt 200MB) { Write-Host '  comparing it with the phone ...' }
        $p = ("$(& $Adb shell "dd $ddArgs 2>/dev/null | sha256sum")" -split '\s+')[0]; $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $f).Hash.ToLower()
        if ($p -eq $h) { return [pscustomobject]@{ Name = $name; Size = $len; SHA256 = $h; Result = 'same' } }
    }
    [pscustomobject]@{ Name = $name; Size = $len; SHA256 = $h; Result = 'DIFFERENT' }
}
# The partition tables: first and last MiB of each storage unit (sda, sdb, ...)
function Copy-Tables([string]$Adb, [string]$Out, $luns) {
    foreach ($l in $luns) {
        $mb = [math]::Floor($l.Size / 1MB); Copy-Part $Adb $Out "gpt_$($l.Name)_first1M" "if=$($l.Dev) bs=1048576 count=1" 1MB
        Copy-Part $Adb $Out "gpt_$($l.Name)_last1M" "if=$($l.Dev) bs=1048576 skip=$($mb - 1)" ($l.Size - ($mb - 1) * 1MB)
    }
}