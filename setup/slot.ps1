# Brings a phone back to slot a. Used by partition.ps1, install.ps1 and make_permanent.ps1:  . slot.ps1; $m = Set-SlotA <fastboot.exe> <backup folder>   empty text = the phone is in slot a
# The bootloader gives up on a slot after 7 starts that nobody marked as good, and changes to the other one. Windows lives with slot a, so the phone then does not start any more.
# Both slots can hold different versions of the phone's firmware. Changing to a slot that never ran on this phone could start firmware that is too old for it, so there must be a proof that
# slot a did run: the bootloader used up its 7 starts, or it was the active and good one when the backup was made.
function Invoke-SlotTool([string]$exe, [string]$a) { (cmd.exe /c "`"$exe`" $a 2>&1") -join "`n" }

# the slot that was active and marked as good when the backup was made, from the phone's partition table: byte 54 of an entry holds active (4) and good (64)
function Get-BackupSlot([string]$Backup) {
    if (-not $Backup) { return '' }; $r = ''
    foreach ($f in Get-ChildItem "$Backup\gpt_sd*_first1M.img" -ErrorAction SilentlyContinue) {
        $s = [IO.File]::OpenRead($f.FullName); $g = New-Object byte[] 24576; [void]$s.Read($g, 0, 24576); $s.Close(); if ([Text.Encoding]::ASCII.GetString($g, 4096, 8) -ne 'EFI PART') { continue }
        for ($o = 8192; $o + 128 -le 24576; $o += 128) { $n = [Text.Encoding]::Unicode.GetString($g, $o + 56, 72).Trim([char]0); if ($n -match '^boot_([ab])$' -and ($g[$o + 54] -band 68) -eq 68) { $r += $Matches[1] } }
    }; if ($r.Length -eq 1) { $r } else { '' }
}

function Wait-Fastboot([string]$Fastboot, [int]$Seconds = 60) { $w = [Diagnostics.Stopwatch]::StartNew(); while ($w.Elapsed.TotalSeconds -lt $Seconds) { if ((Invoke-SlotTool $Fastboot 'devices') -match '\sfastboot') { return $true }; Start-Sleep 1 }; $false }

# The phone must be in fastboot. What it does is shown with Write-Host, so that the result stays alone
function Set-SlotA([string]$Fastboot, [string]$Backup) {
    $now = Invoke-SlotTool $Fastboot 'getvar current-slot'; if ($now -match 'current-slot:\s*_?a\b') { return '' }; if ($now -notmatch 'current-slot:\s*_?b\b') { return "the phone does not say which slot it uses: $now" }
    $used = (Invoke-SlotTool $Fastboot 'getvar slot-retry-count:a') -match 'slot-retry-count:a:\s*0\b' -and (Invoke-SlotTool $Fastboot 'getvar slot-successful:a') -match 'slot-successful:a:\s*no'
    if (-not $used -and (Get-BackupSlot $Backup) -ne 'a') { return 'this phone''s own system runs from slot b, and nothing shows that slot a ever worked on it. Install a system update in Android once: it changes the phone to slot a' }
    Write-Host "the phone fell to slot b$(if ($used) { ', because slot a had no starts left' }). Setting it back to slot a ..."
    $r = Invoke-SlotTool $Fastboot 'set_active a'; if ($r -match 'FAILED|error' -or $r -notmatch 'OKAY|Finished') { return "the phone did not take slot a: $r" }
    # only a restart brings the firmware of slot a
    $null = Invoke-SlotTool $Fastboot 'reboot bootloader'; Start-Sleep 4; if (-not (Wait-Fastboot $Fastboot)) { return 'the phone did not come back to fastboot after the change to slot a. Hold Volume Down while it starts, then press the button again' }
    if ((Invoke-SlotTool $Fastboot 'getvar current-slot') -notmatch 'current-slot:\s*_?a\b') { return 'the phone is still in slot b after the change' }
    Write-Host 'the phone is in slot a'; ''
}
