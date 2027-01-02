# Runs on the phone (as administrator): is everything of the kit in place and working? Changes nothing. Ends with the number of problems.
#   check.cmd does the same by double-click and leaves the window open.
$ErrorActionPreference = 'Continue'; $script:bad = 0; $kit = Split-Path $PSScriptRoot
function Say([bool]$ok, [string]$what, [string]$more = '') { if (-not $ok) { $script:bad++ }; "$(if ($ok) { 'ok     ' } else { 'WRONG  ' }) $what$(if ($more) { ": $more" })" }
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { 'Please run this as administrator.'; exit 99 }

$k = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'; "Windows $($k.DisplayVersion), build $($k.CurrentBuild).$($k.UBR)"
# 1. driver packages: the version of this kit, or a newer one
#    What counts is the version a device uses; packages that no device names (settings, the file filter) count by what is in Windows' driver store
$want = ([IO.File]::ReadAllText("$PSScriptRoot\packages.json") | ConvertFrom-Json).packages; $have = @{}; $store = @{}
$used = @{}; foreach ($c in Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class') { foreach ($d in Get-ChildItem $c.PSPath -ErrorAction SilentlyContinue) { $p = $d.GetValue('InfPath'); if ($p -match '^oem\d+\.inf$') { $used[$p.ToLower()] = $true } } }
foreach ($f in Get-ChildItem "$env:SystemRoot\INF" -Filter 'oem*.inf') {
    $t = [IO.File]::ReadAllText($f.FullName); $v = [regex]::Match($t, '(?im)^\s*DriverVer\s*=\s*[\d/]+\s*,\s*([\d.]+)').Groups[1].Value; $c = [regex]::Match($t, '(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*"?([\w.\-]+)').Groups[1].Value.ToLower()
    if (-not $v -or -not $c) { continue }; foreach ($h in @($store) + $(if ($used[$f.Name.ToLower()]) { $have })) { if ($null -ne $h -and (-not $h[$c] -or [version]$v -gt [version]$h[$c])) { $h[$c] = $v } } }
foreach ($c in @($store.Keys)) { if (-not $have[$c]) { $have[$c] = $store[$c] } }
$miss = foreach ($p in $want) {
    $i = @(Get-ChildItem "$kit\drivers\$($p.name)" -Filter *.inf -ErrorAction SilentlyContinue)[0]; if (-not $i) { continue }
    $c = [regex]::Match([IO.File]::ReadAllText($i.FullName), '(?im)^\s*CatalogFile(?:\.\w+)?\s*=\s*"?([\w.\-]+)').Groups[1].Value.ToLower()
    if (-not $have[$c]) { "$($p.name) missing" } elseif ([version]$have[$c] -lt [version]$p.version) { "$($p.name) $($have[$c]) instead of $($p.version)" } }
Say (-not $miss) 'driver packages' $(if ($miss) { $miss -join ', ' } else { "$($want.Count) packages" })
Say (-not $have['qcglink7280.cat']) 'no foreign connection driver' $(if ($have['qcglink7280.cat']) { 'Qualcomm''s qcglink7280 is installed. Remove it (pnputil /delete-driver): the phone resets if Windows ever chooses it' })
# 2. devices
$d = @(Get-PnpDevice -PresentOnly | Where-Object { $_.Status -ne 'OK' }); Say (-not $d.Count) 'devices without fault' $(($d | ForEach-Object { "$($_.FriendlyName) $($_.InstanceId) $($_.Problem)" }) -join '; ')
foreach ($x in @('graphics', 'ACPI\QCOM8635\0'), @('USB-C, charging, battery', 'ACPI\F6WA0007\0'), @('touch screen', 'ACPI\F6WA0002\0'), @('buttons', 'ACPI\F6WA0003\0'), @('power driver', 'ACPI\F6WA0004\0'), @('speakers', 'ACPI\F6WA000E\0'), @('sensors', 'ACPI\F6WA0010\0'), @('Bluetooth', 'ACPI\QCOM0A6B\0')) {
    $s = (Get-PnpDevice -InstanceId $x[1] -ErrorAction SilentlyContinue).Status; Say ($s -eq 'OK') $x[0] $(if (-not $s) { 'not there: is this the kit''s boot.img?' } elseif ($s -ne 'OK') { $s }) }
$s = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.Status -eq 'OK' -and $_.InstanceId -match '^VHF\\.*\{(F6A1000[2345]-5343-4E53-8635-000000000001)\}' }).Count; Say ($s -eq 4) 'gyroscope, compass, orientation, light' $(if ($s -ne 4) { "$s of 4: is the sensor driver 1.0.0.16 or newer?" })
$s = (Get-CimInstance Win32_Service -Filter "Name='f6light'").PathName; $f = if ($s) { Get-Item "$(Split-Path $s.Trim('"'))\light.bin" -ErrorAction SilentlyContinue }; $e = if (-not $s) { 'the helper f6light is not installed' } elseif (-not $f -or -not $f.Length) { 'the backup had no numbers for the light sensor' } elseif ((Get-Service f6light).Status -ne 'Running') { 'the helper f6light does not run' } else { '' }; Say (-not $e) 'automatic brightness' $e
$u = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM0497\*\Device Parameters' -ErrorAction SilentlyContinue; Say (@($u | Where-Object RoleSwitchMode -eq 3).Count -gt 0) 'USB cable to a PC' $(if (-not $u) { 'controller not found' } elseif ($u.RoleSwitchMode -ne 3) { 'its setting is missing, install drivers\f6urs' })
$n = @(Get-NetAdapter -Physical -ErrorAction SilentlyContinue | Where-Object { $_.PhysicalMediaType -match '802\.11' -or $_.InterfaceDescription -match 'Wi-?Fi|WLAN|WCN' }); $g = @($n | Where-Object Status -in 'Up', 'Disconnected' | Sort-Object { $_.Status -ne 'Up' }); Say ($g.Count -gt 0) 'Wi-Fi' $(if ($g) { "$($g[0].Status) $($g[0].LinkSpeed)" } else { 'no working adapter' })
Say ([bool](fltmc.exe filters | Select-String f6sector)) 'file filter for old programs'
$l = powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\file_transfer.ps1" -Check; if ($LASTEXITCODE) { $script:bad++ }; $l
# 3. settings
foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\machine_setup.ps1" -Check) { if ($l -match '^WRONG') { $script:bad++ }; if ($l -match '^(ok|WRONG)') { $l } }
$c = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-WER-SystemErrorReporting'; Id = 1001; StartTime = (Get-Date).AddDays(-3) } -ErrorAction SilentlyContinue); "        blue screens in the last three days: $($c.Count)"
"$(if ($script:bad) { "$($script:bad) point(s) wrong" } else { 'EVERYTHING RIGHT' })"; exit $script:bad
