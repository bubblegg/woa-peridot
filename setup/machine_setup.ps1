# Poco F6: the Windows settings this phone needs and no driver package can bring. Run as administrator (or SYSTEM); may be run again at any time.
#   machine_setup.ps1            sets what is missing        -Check   changes nothing, only says what is right and what is not
#   -Sensors <folder>            the sensor hub's files, taken from the owner's own Android (folders odm, vendor, sys and mnt)
# Ends with 0 when everything is right, otherwise with the number of wrong points.
param([switch]$Check, [string]$Sensors = "$PSScriptRoot\sensor_files")
$ErrorActionPreference = 'Stop'; $script:bad = 0
function Say([bool]$ok, [string]$what, [string]$more = '') { if (-not $ok) { $script:bad++ }; "$(if ($ok) { 'ok     ' } else { 'WRONG  ' }) $what$(if ($more) { ": $more" })" }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { 'Please run this as administrator.'; exit 99 }

# One value in the registry
function Set-Value([string]$key, [string]$name, [int]$value, [string]$what) {
    $now = (Get-ItemProperty $key -Name $name -ErrorAction SilentlyContinue).$name
    if ($now -ne $value -and -not $Check) { if (-not (Test-Path $key)) { New-Item $key -Force | Out-Null }; Set-ItemProperty $key $name $value -Type DWord; $now = (Get-ItemProperty $key -Name $name).$name }
    Say ($now -eq $value) $what $(if ($null -eq $now) { 'not set' } else { "$now" })
}
# One power setting, plugged in and on battery, in every power plan of this Windows (another plan may be chosen later)
function Set-Power([string]$group, [string]$setting, [int]$value, [string]$what) {
    $plans = @([regex]::Matches((powercfg.exe /list) -join "`n", '[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}') | ForEach-Object Value | Select-Object -Unique)
    $wrong = foreach ($p in $plans) {
        $read = { @(powercfg.exe /qh $p $group $setting | Select-String '0x([0-9a-f]{8})\s*$' | Select-Object -Last 2 | ForEach-Object { [Convert]::ToInt64($_.Matches[0].Groups[1].Value, 16) }) }   # the last two numbers are the values in use, in any language
        $v = @(& $read)
        if (($v.Count -ne 2 -or $v[0] -ne $value -or $v[1] -ne $value) -and -not $Check) { powercfg.exe /setacvalueindex $p $group $setting $value; powercfg.exe /setdcvalueindex $p $group $setting $value; $script:power = $true; $v = @(& $read) }
        if ($v.Count -ne 2 -or $v[0] -ne $value -or $v[1] -ne $value) { "$p has $($v -join '/')" }
    }
    Say ($plans.Count -gt 0 -and -not $wrong) $what "$value in $($plans.Count) plan(s)$(if ($wrong) { ', but ' + ($wrong -join ', ') })"
}

# 1. Every interrupt stays on its processor core. Windows moves interrupts while they are switched on; when one is waiting at that moment, Qualcomm's hypervisor (signed, it cannot be
#    corrected) crashes and the phone restarts without a word. The first setting is for the start of Windows, the second for afterwards.
Set-Value 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Kernel' InterruptSteeringFlags 1 'interrupts stay in place while Windows starts'
Set-Power 48672f38-7a9a-4bb2-8bf8-3d85be19de4e 2bfc24f9-5ea2-4801-8213-3dbae01aa39d 4 'interrupts stay in place afterwards'

# 2. The big cores may go down to their lowest speed. Windows' own value (45 %) keeps cores and memory fast even when nothing happens
Set-Power 54533251-82be-4824-96c1-47b60b740d00 893dee8e-2bef-41e0-89c6-b55d0929964d 5 'big cores may rest (percent)'
# Automatic brightness, now that the phone has its light sensor. Windows leaves it off in every power plan. Switched on ONCE: whoever switches it off later keeps it off
$auto = '7516b95f-f776-4464-8c53-06167f40cc99', 'fbd9aa66-9553-4097-ba44-ed6e9d65eab8'; $key = 'HKLM:\SOFTWARE\F6WoA'
if (-not $Check -and (Get-ItemProperty $key -Name AutoBrightness -ErrorAction SilentlyContinue).AutoBrightness -ne 1) {
    Set-Power $auto[0] $auto[1] 1 'automatic brightness switched on'
    if (-not (Test-Path $key)) { New-Item $key -Force | Out-Null }; Set-ItemProperty $key AutoBrightness 1 -Type DWord
}
if ($script:power) { powercfg.exe /setactive SCHEME_CURRENT }

# 3. The touch keyboard comes up when a text field is tapped, also on the desktop and with a keyboard attached. For everybody signed in now and for every account made later
$names = @{ TouchKeyboardTapInvoke = 2; EnableDesktopModeAutoInvoke = 1; TipbandDesiredVisibility = 1 }
$loaded = $false; $people = @(Get-ChildItem Registry::HKEY_USERS | Where-Object { $_.PSChildName -match '^S-1-5-21-[\d-]+$' } | ForEach-Object { "Registry::HKEY_USERS\$($_.PSChildName)" })
try {
    reg.exe load HKU\F6Default "$env:SystemDrive\Users\Default\NTUSER.DAT" | Out-Null; $loaded = -not $LASTEXITCODE
    if ($loaded) { $people += 'Registry::HKEY_USERS\F6Default' } else { Say $false 'touch keyboard for new accounts' 'the template for new accounts could not be opened' }
    $wrong = foreach ($u in $people) { foreach ($n in $names.Keys) {
        $k = "$u\Software\Microsoft\TabletTip\1.7"
        if ((Get-ItemProperty $k -Name $n -ErrorAction SilentlyContinue).$n -ne $names[$n] -and -not $Check) { if (-not (Test-Path $k)) { New-Item $k -Force | Out-Null }; Set-ItemProperty $k $n $names[$n] -Type DWord }
        if ((Get-ItemProperty $k -Name $n -ErrorAction SilentlyContinue).$n -ne $names[$n]) { $n } } }
    Say (-not $wrong) 'touch keyboard comes up by itself' "$($people.Count) account(s) including the template$(if ($wrong) { ', missing ' + (($wrong | Select-Object -Unique) -join ', ') })"
} finally { if ($loaded) { [GC]::Collect(); [GC]::WaitForPendingFinalizers(); reg.exe unload HKU\F6Default | Out-Null } }

# 4. The sensor hub asks for its settings under Android's paths, driver f6rpc hands them out from this folder. Calibration (mnt) is this phone's own and is never replaced.
#    A folder gets its name only when it is copied completely; settings that are missing in one that is there already are added.
#    The settings get Android's date (1 January 2009, UTC): the hub compares it with its own notes and would otherwise read everything in anew
$root = "$env:ProgramData\f6sns"; $sets = 'odm', 'vendor', 'sys'
if (-not $Check -and (Test-Path $Sensors)) {
    New-Item -ItemType Directory -Force $root | Out-Null
    foreach ($d in Get-ChildItem $Sensors -Directory | Where-Object Name -in ($sets + 'mnt')) {
        $to = "$root\$($d.Name)"; $n = "$to.new"; if (Test-Path $n) { Remove-Item -LiteralPath $n -Recurse -Force }
        if (-not (Test-Path $to)) { Copy-Item $d.FullName $n -Recurse; Rename-Item -LiteralPath $n $d.Name; continue }
        if ($d.Name -in $sets) { foreach ($f in Get-ChildItem $d.FullName -Recurse -File) { $g = $to + $f.FullName.Substring($d.FullName.Length); if (-not (Test-Path -LiteralPath $g)) { New-Item -ItemType Directory -Force (Split-Path $g) | Out-Null; Copy-Item -LiteralPath $f.FullName $g } } }
    }
    $when = [DateTime]::new(2009, 1, 1, 0, 0, 0, [DateTimeKind]::Utc); foreach ($s in $sets) { if (Test-Path "$root\$s") { Get-ChildItem "$root\$s" -Recurse -File | ForEach-Object { $_.LastWriteTimeUtc = $when } } }
    icacls.exe $root /inheritance:r /grant:r '*S-1-5-18:(OI)(CI)F' '*S-1-5-32-544:(OI)(CI)F' /q | Out-Null   # only the system and administrators: the driver writes here
}
$missing = @(($sets + 'mnt') | Where-Object { -not (Test-Path "$root\$_") -or -not (Get-ChildItem "$root\$_" -Recurse -File | Select-Object -First 1) })
Say (-not $missing) 'files for the motion sensor' $(if ($missing) { "missing: $($missing -join ', ')" } else { "$(@(Get-ChildItem $root -Recurse -File).Count) files" })

# 5. The connection to the other processors may use only the one lock the phone gives us, otherwise it resets. Comes with the driver package f6glink; checked here because it matters most
$g = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\qcGLINK\Parameters' -ErrorAction SilentlyContinue
if ($g) { Say ($g.HWMutexReg_PA -eq 0x01F43000 -and $g.HWMutexReg_Size -eq 4) 'lock for the connection to the other processors' $(if ($g.HWMutexReg_PA -ne 0x01F43000) { 'the wrong driver package is installed, install f6glink before restarting' }) } else { 'later   lock for the connection to the other processors: its driver is not installed yet' }
if (-not $Check) { Write-VolumeCache $env:SystemDrive[0] }
"$(if ($script:bad) { "$($script:bad) point(s) wrong" } else { 'everything right' })"; exit $script:bad
