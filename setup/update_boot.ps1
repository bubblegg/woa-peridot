# Runs on the phone, in Windows, as administrator: writes a newer boot.img into boot_a (only after make_permanent.ps1 was done once) and reads it back.
#   update_boot.ps1 -Image <boot.img> -Sha256 <checksum shown when it was built>        -Check   only looks, writes nothing
#   -Was <checksum>   write only if boot_a holds this image now (the one of the kit before): somebody who starts Android by himself keeps Android's. Ends with 3 if not
#   -Repair   write also over another or a damaged start image of this project, but never over Android's (that one is many times larger)
# The rest of the partition stays as it is, and so does the slot's mark "successful". If the new image reads back wrong, it is written again, three times in all; if that does not help,
# what was there before is put back, so that a restart is never into a half-written image. Ends with 1 if nothing changed, with 4 if boot_a is damaged now.
param([Parameter(Mandatory)][string]$Image, [Parameter(Mandatory)][string]$Sha256, [string]$Was, [switch]$Repair, [switch]$Check)
$ErrorActionPreference = 'Stop'; $SIZE = 100663296; $img = [IO.File]::ReadAllBytes($Image)
if ((Get-FileHash $Image).Hash -ne $Sha256) { 'STOP: this is not the image with that checksum'; exit 1 }
if ($img.Length % 4096 -or $img.Length -gt 50MB -or [Text.Encoding]::ASCII.GetString($img, 0, 8) -ne 'ANDROID!') { 'STOP: this is not a boot image'; exit 1 }
# the storage unit that holds boot_a, found by the name in its partition table
$hit = foreach ($d in Get-Disk | Where-Object { $_.LogicalSectorSize -eq 4096 -and $_.BusType -ne 'USB' }) {
    $f = [IO.File]::Open("\\.\PhysicalDrive$($d.Number)", 'Open', 'Read', 'ReadWrite'); try { $g = New-Object byte[] 24576; [void]$f.Read($g, 0, 24576) } finally { $f.Close() }
    if ([Text.Encoding]::ASCII.GetString($g, 4096, 8) -ne 'EFI PART') { continue }
    for ($o = 8192; $o + 128 -le 24576; $o += 128) { if ([Text.Encoding]::Unicode.GetString($g, $o + 56, 72).Trim([char]0) -eq 'boot_a') { $a = [BitConverter]::ToInt64($g, $o + 32) * 4096; [pscustomobject]@{ Disk = $d.Number; At = $a; Size = ([BitConverter]::ToInt64($g, $o + 40) + 1) * 4096 - $a } } }
}
if (@($hit).Count -ne 1 -or $hit.Size -ne $SIZE) { 'STOP: boot_a not found once with its known size'; exit 1 }
$f = [IO.File]::Open("\\.\PhysicalDrive$($hit.Disk)", 'Open', $(if ($Check) { 'Read' } else { 'ReadWrite' }), 'ReadWrite'); $b = New-Object byte[] $SIZE; $sha = [Security.Cryptography.SHA256]::Create()
function Read-Part { $f.Position = $hit.At; $n = 0; while ($n -lt $SIZE) { $k = $f.Read($b, $n, [math]::Min(4194304, $SIZE - $n)); if ($k -le 0) { throw 'read ended early' }; $n += $k } }
function Get-Sum([int]$from, [int]$count) { [BitConverter]::ToString($sha.ComputeHash($b, $from, $count)).Replace('-', '') }
try {
    Read-Part; if (-not $Repair -and [Text.Encoding]::ASCII.GetString($b, 0, 8) -ne 'ANDROID!') { 'STOP: boot_a does not hold a boot image'; exit 1 }
    if ((Get-Sum 0 $img.Length) -eq $Sha256) { 'This image is in boot_a already.'; exit 0 }; if ($Check) { "boot_a found on disk $($hit.Disk), it holds another image. Nothing was written."; exit 0 }
    if ($Repair -and [Text.Encoding]::ASCII.GetString($b, 0, 8) -eq 'ANDROID!' -and [BitConverter]::ToUInt32($b, 8) -gt 8MB) { 'boot_a holds Android''s start image. It is left as it is, nothing was written.'; exit 3 }
    if ($Was) {
        # how long the image in boot_a is, from its own head (version 4): kernel, ramdisk and signature, each in whole pages of 4096 bytes
        $n = 4096; foreach ($o in 8, 12, 1580) { $n += [int][math]::Ceiling([BitConverter]::ToUInt32($b, $o) / 4096) * 4096 }
        if ([BitConverter]::ToUInt32($b, 40) -ne 4 -or $n -gt $SIZE -or (Get-Sum 0 $n) -ne $Was) { 'boot_a holds another start image than the kit before. It is left as it is, nothing was written.'; exit 3 }
    }
    $old = New-Object byte[] $img.Length; [Array]::Copy($b, 0, $old, 0, $img.Length); $oldSum = Get-Sum 0 $img.Length; $rest = Get-Sum $img.Length ($SIZE - $img.Length)
    function Write-Part([byte[]]$what, [string]$sum) {      # $true: it is in the storage, and nothing behind it has changed
        foreach ($try in 1..3) {
            try { $f.Position = $hit.At; $f.Write($what, 0, $what.Length); $f.Flush($true); Read-Part; if ((Get-Sum 0 $what.Length) -eq $sum -and (Get-Sum $what.Length ($SIZE - $what.Length)) -eq $rest) { return $true }; $why = 'it reads back wrong' } catch { $why = $_.Exception.Message }
            Write-Host "attempt ${try}: $why"; Start-Sleep 1
        }; $false
    }
    if (Write-Part $img $Sha256) { 'WRITTEN and read back: right. It counts from the next restart on.' }
    elseif (Write-Part $old $oldSum) { 'STOP: the new start image could not be written. The one from before is back in its place, the phone starts as always'; exit 1 }
    else { 'STOP: the storage does not take the start image, and the one from before could not be put back. Do NOT restart the phone; run this again'; exit 4 }
} finally { $f.Close() }
