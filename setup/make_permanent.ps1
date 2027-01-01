# Runs on the PC: writes the kit's boot.img into the phone, so that Windows starts by itself, also after every restart of the first setup.
# (To try it without writing anything: fastboot boot boot.img, again after every restart.)
#   make_permanent.ps1 -Backup <folder of partition\backup.ps1> [-Adb <adb.exe>] [-Fastboot <fastboot.exe>]
# The phone must be in fastboot or in the recovery. Android's start image is replaced; it is in your backup (boot_a.img).
# Why through the recovery: the bootloader gives up on a start image after 7 starts unless its slot is marked as successful. Android sets that mark, Windows does not,
# and "fastboot flash" removes it. The recovery can write the image and set the mark. It uses the kernel in boot_a, so afterwards it does not start any more:
# to get it back, write boot_a.img of the backup (fastboot flash boot_a boot_a.img), start the recovery, and run this script again when you are done.
param([Parameter(Mandatory)][string]$Backup, [string]$Adb = 'adb.exe', [string]$Fastboot = 'fastboot.exe')
$ErrorActionPreference = 'Stop'; $img = "$(Split-Path $PSScriptRoot)\boot.img"
function Get-Out([string]$exe, [string]$a) { (cmd.exe /c "`"$exe`" $a 2>&1") -join "`n" }
# the recovery drops the USB connection for a moment while it starts, so every question is asked again before it counts
function Get-Phone([string]$a, [string]$want, [int]$tries = 8) { for ($i = 0; $i -lt $tries; $i++) { $r = Get-Out $Adb $a; if ($r -match $want) { break }; Start-Sleep 2 }; $r }
function Stop-Here([string]$m) { Write-Host "STOP: $m" -ForegroundColor Red; exit 1 }
. "$PSScriptRoot\slot.ps1"
$sums = [IO.File]::ReadAllText("$PSScriptRoot\checksums.json") | ConvertFrom-Json; $h = (Get-FileHash $img).Hash.ToLower(); if ($h -ne $sums.'boot.img') { Stop-Here 'boot.img is not the one of this kit' }
$len = (Get-Item $img).Length; if ($len % 4096) { Stop-Here 'boot.img has an unexpected size' }; if (-not (Test-Path "$Backup\boot_a.img")) { Stop-Here 'boot_a.img is missing in the backup: that is your way back' }
# a recovery that runs from slot b: the slot is changed in fastboot
if ((Get-Out $Adb 'get-state') -match 'recovery' -and (Get-Phone 'shell getprop ro.boot.slot_suffix' '_[ab]') -match '_b') { $null = Get-Out $Adb 'reboot bootloader'; if (-not (Wait-Fastboot $Fastboot)) { Stop-Here 'the phone did not come to fastboot' } }
if ((Get-Out $Fastboot 'devices') -match 'fastboot') {
    if ((Get-Out $Fastboot 'getvar product') -notmatch 'product:\s*peridot') { Stop-Here 'this is not a Poco F6 (peridot)' }
    $m = Set-SlotA $Fastboot $Backup; if ($m) { Stop-Here $m }
    # the recovery starts with Android's kernel in boot_a. After an earlier run the kit's image is there, so put Android's back for this one start
    $r = Get-Out $Fastboot "flash boot_a `"$Backup\boot_a.img`""; if ($r -notmatch 'Finished') { Stop-Here "fastboot: $r" }
    'starting the recovery ...'; $null = Get-Out $Fastboot 'reboot recovery'; $sw = [Diagnostics.Stopwatch]::StartNew()
    while ((Get-Out $Adb 'get-state') -notmatch 'recovery') { if ($sw.Elapsed.TotalSeconds -gt 120) { Stop-Here 'the recovery did not start. Does boot_a still hold Android''s start image?' }; Start-Sleep 2 }; Start-Sleep 5
}
if ((Get-Phone 'shell getprop ro.product.device' 'peridot') -notmatch 'peridot') { Stop-Here 'no Poco F6 in the recovery found' }
if ((Get-Phone 'shell getprop ro.boot.slot_suffix' '_[ab]') -notmatch '_a') { Stop-Here 'the recovery runs from slot b' }
# without bootctl the slot could not be marked afterwards: better find out before anything is written
if ((Get-Phone 'shell "[ $(id -u) = 0 ] && command -v bootctl dd sha256sum && echo tools=ok"' 'tools=ok' 3) -notmatch 'tools=ok') { Stop-Here 'this recovery gives no root access or lacks bootctl. Use another one, such as OrangeFox or TWRP. Nothing was written' }
foreach ($try in 1..4) {
    $null = Get-Out $Adb "push `"$img`" /tmp/boot.img"
    $r = Get-Out $Adb "shell `"b=/dev/block/by-name/boot_a; dd if=/tmp/boot.img of=`$b bs=4096 conv=notrunc,fsync; sync; echo 3 > /proc/sys/vm/drop_caches; dd if=`$b bs=4096 count=$($len / 4096) | sha256sum`""
    if ($r -match $h) { break }; Start-Sleep 2
}
if ($r -notmatch $h) { Stop-Here "the image reads back wrong. Do not restart the phone; run this again. $r" }; 'written and read back: right'
$m = Get-Phone 'shell "bootctl mark-boot-successful; bootctl is-slot-marked-successful 0; echo rc=$?"' 'rc=' 5; if ($m -notmatch 'rc=0') { Stop-Here "the slot could not be marked as successful: $m" }; 'slot a marked as successful'
$null = Get-Out $Adb 'reboot'; 'DONE. The phone starts Windows now, and from now on by itself. Fastboot: hold Volume Down while it starts.'
