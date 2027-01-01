# Runs on the phone as administrator: "Files over USB" (apps\f6files). With a cable to a PC the phone appears in the PC's Explorer, like Android with "File transfer", after a "Yes" on the phone.
#   file_transfer.ps1            install it: works after the next restart
#   file_transfer.ps1 -Remove    remove it: the phone only charges on a PC then
#   file_transfer.ps1 -Check     only look
param([switch]$Remove, [switch]$Check)
$ErrorActionPreference = 'Stop'; $dir = "$env:ProgramFiles\F6Files"; $exe = "$dir\f6files.exe"; $run = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run'; $usb = 'HKLM:\SYSTEM\CurrentControlSet\Control\USBFN'
if ($Check) {
    $i = @((Get-ItemProperty "$usb\Configurations\$((Get-ItemProperty $usb -ErrorAction SilentlyContinue).CurrentConfiguration)" -ErrorAction SilentlyContinue).InterfaceList)
    $ok = (Test-Path $exe) -and (Get-ItemProperty $run -ErrorAction SilentlyContinue).F6Files -and $i -contains 'MTP' -and (Test-Path "$usb\Default"); "$(if ($ok) { 'ok     ' } else { 'WRONG  ' }) files over USB"; exit [int](-not $ok) }
# The running program is never stopped here: in the middle of a transfer that locks the phone's USB controller up until the next restart. Windows lets a running program be renamed, and deletes it at the restart
Add-Type -Namespace F6 -Name Disk -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern bool MoveFileEx(string a, string b, uint f);'
function Step-Aside { if (-not (Test-Path $exe)) { return }; $old = "$dir\f6files_$([DateTime]::Now.Ticks).old"; Move-Item -LiteralPath $exe $old; if (-not [F6.Disk]::MoveFileEx($old, [NullString]::Value, 4)) { "the old program stays as $old" } }
if ($Remove) { Remove-ItemProperty $run -Name F6Files -ErrorAction SilentlyContinue; Step-Aside; if (Test-Path $usb) { Remove-ItemProperty $usb -Name CurrentConfiguration -ErrorAction SilentlyContinue }; 'removed, complete after a restart'; exit 0 }

New-Item -ItemType Directory -Force $dir | Out-Null; if (-not (Test-Path $exe) -or (Get-FileHash $exe).Hash -ne (Get-FileHash "$PSScriptRoot\f6files.exe").Hash) { Step-Aside; Copy-Item "$PSScriptRoot\f6files.exe" $exe }
Set-ItemProperty $run -Name F6Files -Value "`"$exe`"" -Type String
# What the PC sees. Windows' own driver genericusbfn.sys knows the name MTP and lets every signed-in user open it. Meaning of the values: learn.microsoft.com, "USB registry settings for a function controller driver"
function Set-Value([string]$key, [hashtable]$v) { New-Item -Path $key -Force:(-not (Test-Path $key)) -ErrorAction SilentlyContinue | Out-Null; foreach ($n in $v.Keys) { $t = if ($v[$n] -is [byte[]]) { 'Binary' } elseif ($v[$n] -is [int]) { 'DWord' } elseif ($v[$n] -is [string[]]) { 'MultiString' } else { 'String' }; New-ItemProperty -Path $key -Name $n -Value $v[$n] -PropertyType $t -Force | Out-Null } }
# interface of the class "still image / MTP" with three ways: data to the PC (0x82), data from the PC (0x02), news to the PC (0x83, 64 bytes, not to be changed)
[byte[]]$mtp = 0x09, 0x04, 0, 0, 3, 0x06, 0x01, 0x01, 0,  0x07, 0x05, 0x82, 0x02, 0x00, 0x02, 0,  0x07, 0x05, 0x02, 0x02, 0x00, 0x02, 0,  0x07, 0x05, 0x83, 0x03, 0x40, 0x80, 6
[byte[]]$ms = @(0x28, 0, 0, 0, 0, 1, 4, 0, 1, 0, 0, 0, 0, 0, 0, 0,  0, 1) + [Text.Encoding]::ASCII.GetBytes("MTP`0`0`0`0`0") + @(0) * 14
Set-Value "$usb\Interfaces\MTP" @{ InterfaceDescriptor = $mtp; InterfaceGuid = '{7f1d9a52-3c0e-4d6b-9e27-f6f11e500001}' }
Set-Value "$usb\Configurations\F6Files" @{ InterfaceList = [string[]]@('MTP'); bmAttributes = 0x80; bMaxPower = 250; MSOSCompatIdDescriptor = $ms }
# A phone that offers more than this over USB, MTP among it, keeps its own description
$now = Get-ItemProperty $usb -ErrorAction SilentlyContinue; if ($now.CurrentConfiguration -and $now.CurrentConfiguration -ne 'F6Files' -and @((Get-ItemProperty "$usb\Configurations\$($now.CurrentConfiguration)" -ErrorAction SilentlyContinue).InterfaceList) -contains 'MTP') { "files over USB: installed, part of '$($now.CurrentConfiguration)'"; exit 0 }
# 1209:0004 is one of the numbers that pid.codes keeps for tests; to be replaced by one of our own
# The serial number tells two phones on one PC apart. It is made up from this Windows' own number and says nothing about the phone
$id = [Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::ASCII.GetBytes("F6Files$((Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Cryptography').MachineGuid)")); $serial = 'F6' + [BitConverter]::ToString($id, 0, 5).Replace('-', '')
$say = @{ idVendor = 0x1209; idProduct = 4; bcdDevice = 0x100; ManufacturerString = 'Xiaomi'; ProductString = 'Poco F6'; SerialNumberString = $serial }
# Windows' USB driver takes whatever is not set from "Default". A new Windows has no such key. Without these settings and a serial number the driver made no device at all, and the PC saw nothing (1 Jan 2027; which one of them it needs was not tried one by one)
Set-Value "$usb\Default" $say; Set-Value "$usb\Configurations\Default" @{ InterfaceList = [string[]]@('MTP'); bmAttributes = 0x80; bMaxPower = 250; MSOSCompatIdDescriptor = $ms }
Set-Value $usb ($say + @{ CurrentConfiguration = 'F6Files' })
'files over USB: installed, works after the next restart'