# Runs on the phone as administrator: "Files over USB" (apps\f6files). With a cable to a PC the phone appears in the PC's Explorer, like Android with "File transfer", after a "Yes" on the phone.
#   file_transfer.ps1            install it: works after the next restart
#   file_transfer.ps1 -Remove    remove it: the phone only charges on a PC then
#   file_transfer.ps1 -Check     only look
param([switch]$Remove, [switch]$Check)
$ErrorActionPreference = 'Stop'; $dir = "$env:ProgramFiles\F6Files"; $exe = "$dir\f6files.exe"; $run = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run'; $usb = 'HKLM:\SYSTEM\CurrentControlSet\Control\USBFN'
if ($Check) {
    $i = @((Get-ItemProperty "$usb\Configurations\$((Get-ItemProperty $usb -ErrorAction SilentlyContinue).CurrentConfiguration)" -ErrorAction SilentlyContinue).InterfaceList)
    $ok = (Test-Path $exe) -and (Get-ItemProperty $run -ErrorAction SilentlyContinue).F6Files -and $i -contains 'MTP'; "$(if ($ok) { 'ok     ' } else { 'WRONG  ' }) files over USB"; exit [int](-not $ok) }
if ($Remove) { Remove-ItemProperty $run -Name F6Files -ErrorAction SilentlyContinue; Get-Process f6files -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 1; if (Test-Path $exe) { Remove-Item -LiteralPath $exe -Force }; if (Test-Path $usb) { Remove-ItemProperty $usb -Name CurrentConfiguration -ErrorAction SilentlyContinue }; 'removed, complete after a restart'; exit 0 }

New-Item -ItemType Directory -Force $dir | Out-Null; Get-Process f6files -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep -Milliseconds 500; Copy-Item "$PSScriptRoot\f6files.exe" $exe -Force
Set-ItemProperty $run -Name F6Files -Value "`"$exe`"" -Type String
# What the PC sees. Windows' own driver genericusbfn.sys knows the name MTP and lets every signed-in user open it. Meaning of the values: learn.microsoft.com, "USB registry settings for a function controller driver"
function Set-Value([string]$key, [hashtable]$v) { New-Item -Path $key -Force:(-not (Test-Path $key)) -ErrorAction SilentlyContinue | Out-Null; foreach ($n in $v.Keys) { $t = if ($v[$n] -is [byte[]]) { 'Binary' } elseif ($v[$n] -is [int]) { 'DWord' } elseif ($v[$n] -is [string[]]) { 'MultiString' } else { 'String' }; New-ItemProperty -Path $key -Name $n -Value $v[$n] -PropertyType $t -Force | Out-Null } }
# interface of the class "still image / MTP" with three ways: data to the PC (0x82), data from the PC (0x02), news to the PC (0x83, 64 bytes, not to be changed)
[byte[]]$mtp = 0x09, 0x04, 0, 0, 3, 0x06, 0x01, 0x01, 0,  0x07, 0x05, 0x82, 0x02, 0x00, 0x02, 0,  0x07, 0x05, 0x02, 0x02, 0x00, 0x02, 0,  0x07, 0x05, 0x83, 0x03, 0x40, 0x80, 6
[byte[]]$ms = @(0x28, 0, 0, 0, 0, 1, 4, 0, 1, 0, 0, 0, 0, 0, 0, 0,  0, 1) + [Text.Encoding]::ASCII.GetBytes("MTP`0`0`0`0`0") + @(0) * 14
Set-Value "$usb\Interfaces\MTP" @{ InterfaceDescriptor = $mtp; InterfaceGuid = '{7f1d9a52-3c0e-4d6b-9e27-f6f11e500001}' }
Set-Value "$usb\Configurations\F6Files" @{ InterfaceList = [string[]]@('MTP'); bmAttributes = 0x80; bMaxPower = 250; MSOSCompatIdDescriptor = $ms }
# 1209:0004 is one of the numbers that pid.codes keeps for tests; to be replaced by one of our own
Set-Value $usb @{ idVendor = 0x1209; idProduct = 4; bcdDevice = 0x100; ManufacturerString = 'Xiaomi'; ProductString = 'Poco F6'; CurrentConfiguration = 'F6Files' }
'files over USB: installed, works after the next restart'