# Any recovery will do that gives the PC root access over adb and has these tools (OrangeFox and TWRP builds usually do, Xiaomi's own recovery does not).
# Returns an empty text when the recovery is fine, otherwise what is wrong. Changes nothing on the phone's storage. Used by backup.ps1 and partition.ps1.
function Test-Recovery([string]$Adb) {
    $s = (cmd.exe /c "`"$Adb`" get-state 2>&1") -join ' '
    if ($s -match 'unauthorized') { return 'the recovery wants you to allow this PC first (look at the phone)' }
    if ($s -notmatch 'recovery') { return 'the phone is not in a recovery that gives the PC access. Xiaomi''s own recovery does not; you need a custom one for peridot, such as OrangeFox or TWRP' }
    if ("$(& $Adb shell id -u)".Trim() -ne '0') { $null = cmd.exe /c "`"$Adb`" root 2>&1"; Start-Sleep 4 }      # some recoveries (LineageOS) give root only when asked
    if ("$(& $Adb shell id -u)".Trim() -ne '0') { return 'this recovery gives the PC no root access. In LineageOS'' recovery switch on Advanced > Enable ADB; if that does not help, use OrangeFox or TWRP' }
    if ("$(& $Adb shell getprop ro.product.device)".Trim() -ne 'peridot') { return 'this is not a Poco F6 (peridot), or the recovery is made for another phone' }
    $r = "$(& $Adb shell 'for c in dd sha256sum blockdev readlink basename cut wc umount bootctl; do command -v $c >/dev/null 2>&1 || echo missing:$c; done; dd if=/dev/zero of=/tmp/f6t bs=4096 count=2 conv=notrunc,fsync 2>/dev/null || echo missing:dd-fsync; rm -f /tmp/f6t; [ -e /dev/block/by-name/boot_a ] || echo missing:partition-names')"
    $m = [regex]::Matches($r, 'missing:([\w-]+)') | ForEach-Object { $_.Groups[1].Value }; if ($m) { return "this recovery lacks: $($m -join ', '). Use another one, such as OrangeFox or TWRP" }; ''
}
