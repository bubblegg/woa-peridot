# Poco F6: makes room for Windows. EITHER WAY ALL APPS, PHOTOS AND FILES OF ANDROID ARE DELETED, and so is a Windows that is on the phone already.
#   partition.ps1 -Backup <folder of backup.ps1> -WindowsGB 200      Android stays (empty, like new), Windows gets 200 GB
#   partition.ps1 -Backup <folder of backup.ps1> -RemoveAndroid      Windows gets everything, Android does not start any more until you undo it
#   [-Adb <adb.exe>] [-Fastboot <fastboot.exe>] [-Python <python.exe>]     -Yes   no question (the installer window has asked already)
#   -Check   only checks everything, changes nothing          -Undo   removes Windows, only Android is left (empty: afterwards choose "Format data" in the recovery)
# All other partitions stay exactly where they are. The table is written in four pieces of 4 KB; each is read back, and if one is wrong, the old table is restored.
# If the phone goes off or loses the cable between two pieces, running this again puts the old table back first.
param([Parameter(Mandatory)][string]$Backup, [string]$Adb = 'adb.exe', [string]$Fastboot = 'fastboot.exe', [string]$Python = 'python', [int]$WindowsGB, [switch]$RemoveAndroid, [switch]$Yes, [switch]$Check, [switch]$Undo)
$ErrorActionPreference = 'Stop'; $Backup = (Resolve-Path $Backup).Path; $new = "$Backup\new_table"
function Invoke-Phone([string]$c) { "$((& $Adb shell $c) -join "`n")".Trim() }
function Stop-Here([string]$m) { Write-Host "STOP: $m" -ForegroundColor Red; exit 1 }
. "$PSScriptRoot\recovery.ps1"; $m = Test-Recovery $Adb; if ($m) { Stop-Here $m }
# Windows needs the firmware of slot a (boot_a, modem_a). A phone that fell to slot b is set back. The backup counts as proof only while the firmware of slot b is still the one in it (no system update since)
. "$PSScriptRoot\..\setup\slot.ps1"
if ((Invoke-Phone 'getprop ro.boot.slot_suffix') -eq '_b') {
    if ($Check) { Stop-Here 'the phone runs from slot b. Without -Check it is set back to slot a, if slot a worked before' }
    function Test-Same([string]$n) { (Test-Path "$Backup\$n.img") -and ((Invoke-Phone "dd if=/dev/block/by-name/$n bs=1048576 2>/dev/null | sha256sum") -split '\s+')[0] -eq (Get-FileHash "$Backup\$n.img").Hash }
    $mine = (Test-Same 'xbl_b') -and (Test-Same 'boot_b'); $null = & $Adb reboot bootloader; if (-not (Wait-Fastboot $Fastboot)) { Stop-Here 'the phone did not come to fastboot' }
    $m = Set-SlotA $Fastboot $(if ($mine) { $Backup } else { '' }); if ($m) { Stop-Here $m }
    # the recovery starts with the kernel in boot_a, and after a Windows from before the start image of Windows is there
    if ($mine) { $r = Invoke-SlotTool $Fastboot "flash boot_a `"$Backup\boot_a.img`""; if ($r -notmatch 'Finished') { Stop-Here "fastboot: $r" } }
    'starting the recovery from slot a ...'; $null = Invoke-SlotTool $Fastboot 'reboot recovery'; $sw = [Diagnostics.Stopwatch]::StartNew()
    while ((Invoke-SlotTool $Adb 'get-state') -notmatch 'recovery') { if ($sw.Elapsed.TotalSeconds -gt 120) { Stop-Here 'the phone is in slot a now, but no recovery with access for the PC started there. Write your recovery to the phone again (fastboot flash recovery_a <file>), start it, and press the button again' }; Start-Sleep 2 }
    Start-Sleep 5; $m = Test-Recovery $Adb; if ($m) { Stop-Here $m }
}
if ((Invoke-Phone 'getprop ro.boot.slot_suffix') -ne '_a') { Stop-Here 'the recovery does not run from slot a' }
$charge = Invoke-Phone 'cat /sys/class/power_supply/battery/capacity'; if ($charge -match '^\d+$' -and [int]$charge -lt 40) { Stop-Here "battery at $charge %, please charge it to at least 40 % first" }

if (-not $Undo -and [bool]$WindowsGB -eq [bool]$RemoveAndroid) { Stop-Here 'say either -WindowsGB <size> (Android stays) or -RemoveAndroid' }
function Push-Table([string]$new) { $null = Invoke-Phone 'rm -rf /tmp/gpt_new; mkdir -p /tmp/gpt_new'; foreach ($f in @(Get-ChildItem $new -File | ForEach-Object FullName) + "$PSScriptRoot\write_gpt.sh") { $null = & $Adb push $f /tmp/gpt_new/; if ($LASTEXITCODE) { Stop-Here "copying $f to the phone failed" } } }
function Get-Table { [regex]::Match((Invoke-Phone 'sh /tmp/gpt_new/write_gpt.sh look'), 'TABLE: (\w+)').Groups[1].Value }      # new, old, mixed or other
if (-not $Undo) {
    # a complete backup of THIS phone is the way back
    foreach ($n in 'boot_a', 'boot_b', 'vendor_boot_a', 'recovery_a', 'persist', 'modemst1', 'modemst2', 'fsg', 'fsc', 'super', 'modem_a', 'dsp_a', 'bluetooth_a', 'gpt_sda_first1M', 'gpt_sda_last1M') { if (-not (Test-Path "$Backup\$n.img")) { Stop-Here "$n.img is missing in the backup. Run backup.ps1 first" } }
    . "$PSScriptRoot\backup_size.ps1"; $short = @(Get-ShortFiles $Backup); if ($short) { Stop-Here "the backup is not complete: $(($short | ForEach-Object { Format-Short $_ }) -join ', '). Run complete_backup.ps1 first" }
    $there = ((Invoke-Phone 'sync; dd if=/dev/block/by-name/boot_a bs=1048576 2>/dev/null | sha256sum') -split '\s+')[0]
    if ($there -ne (Get-FileHash "$Backup\boot_a.img").Hash.ToLower()) { Stop-Here 'boot_a on the phone is not the one of the backup. Is this the backup of this phone, and is it up to date?' }
    # divided for Windows already? Then the plan made at that time leads back to the original table first
    $again = $false; if (Test-Path "$new\plan.txt") {
        Push-Table $new; $t = Get-Table; $again = $t -eq 'new'
        if ($t -eq 'mixed') {
            if ($Check) { Stop-Here 'the last writing of the table was broken off. Without -Check the old table is put back first' }
            $r = Invoke-Phone 'sh /tmp/gpt_new/write_gpt.sh settle'; if ($r -notmatch 'RESTORED') { Stop-Here "the last writing of the table was broken off, and the old table could not be put back. Leave the phone in the recovery and run this again. $r" }; 'the last writing of the table was broken off: the old table is back in its place'
        }
    }
    $next = "$Backup\new_table.next"; if (Test-Path $next) { Remove-Item -LiteralPath $next -Recurse -Force }
    $a = @('-I', "$PSScriptRoot\make_gpt.py", $Backup, $next); if ($WindowsGB) { $a += $WindowsGB }; & $Python $a; if ($LASTEXITCODE) { Stop-Here 'the new table could not be made' }
    if ($again) { "There is a Windows partition on this phone already. $(if ($Check) { 'It would be' } else { 'It will be' }) deleted with everything in it." }
    else { Push-Table $next; $r = Invoke-Phone 'sh /tmp/gpt_new/write_gpt.sh check'; $r; if ($r -notmatch 'OK: live table = backup') { Stop-Here 'the table on the phone is not the one of the backup' } }
    if ($Check) { 'Everything is ready. Nothing was changed.'; exit 0 }
    Write-Host "`nThe next step deletes ALL apps, photos and files on this phone$(if ($again) { ', and its Windows' }). They are NOT in the backup." -ForegroundColor Yellow
    if (-not $Yes -and (Read-Host 'Type ERASE to go on') -cne 'ERASE') { Stop-Here 'nothing was changed' }
    if ($again) { $r = Invoke-Phone 'sh /tmp/gpt_new/write_gpt.sh restore'; if ($r -notmatch 'RESTORED') { Stop-Here "the old Windows partition could not be removed. Leave the phone in the recovery and run this again. $r" }; 'old Windows partition removed' }
    if (Test-Path $new) { Remove-Item -LiteralPath $new -Recurse -Force }; Move-Item -LiteralPath $next $new; Push-Table $new
    $r = Invoke-Phone 'sh /tmp/gpt_new/write_gpt.sh write'; $r; if ($r -notmatch 'WRITTEN') { Stop-Here 'not written. Leave the phone in the recovery and run this again' }
    $null = & $Adb reboot bootloader; 'DONE. The phone goes to fastboot now. Next step: setup\install.ps1 of your kit.'
    if ($WindowsGB) { 'Android needs one more thing before its first start: start the recovery again and choose "Format data".' }; exit 0
}
if (-not (Test-Path "$new\plan.txt")) { Stop-Here 'this backup knows of no Windows on the phone: nothing to remove' }
Push-Table $new; $t = Get-Table; if ($t -notin 'new', 'mixed') { Stop-Here 'the phone is not divided for Windows (or not with this backup): nothing to remove' }
if (-not $Yes -and (Read-Host 'This deletes Windows and everything on it. Type REMOVE to go on') -cne 'REMOVE') { Stop-Here 'nothing was changed' }
$r = Invoke-Phone "sh /tmp/gpt_new/write_gpt.sh $(if ($t -eq 'new') { 'restore' } else { 'settle' })"; $r; if ($r -notmatch 'RESTORED') { Stop-Here 'not restored. Leave the phone in the recovery and run this again' }
'WINDOWS REMOVED. One more thing before Android starts: choose "Format data" in the recovery.'
'If Android''s start image was replaced, write it back too: fastboot flash boot_a boot_a.img (from the backup).'
