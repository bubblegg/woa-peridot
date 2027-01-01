# Builds the start image of the Poco F6 (UEFI) from the public Mu-Silicium source and our parts. Called by build\kit.py; on its own:
#   powershell -ExecutionPolicy Bypass -File uefi\build_uefi.ps1 -Out boot.img -Python <python.exe>
# What is added to Mu-Silicium, and why:
#   f6drivers\F6AdspDxe      starts the audio, sensor and Wi-Fi processors, gives them their way to the memory, divides the shared cache, switches the 32 kHz clock on
#   f6drivers\F6GicDxe       hands the interrupt controller over awake (needed for the sleep states of the cores)
#   f6drivers\F6ScreenDxe    tells the graphics driver about the running screen
#   f6drivers\PlatformSecLib       finds out which of the three screens the phone has (the boot loader names it to us), see F6Panel.h
#   f6drivers\AcpiTableUpdateLib   puts the address of the chip data block and the kind of screen into the main table
#   panel\*.xml              descriptions of the three screens for the graphics driver
#   make_ssdt.py             our own ACPI tables (all devices of this phone), sleep states, memory routing, timers
#   memory_map.patch         memory areas that belong to other processors and must not be given to Windows
#   left out: the SD card setup (the F6 has no slot, and it puts 2.96 V on the touch chip) and Common\SSDT.aml (hook of a driver-signing tool). Added: FACS, without which hibernation crashes
# All changes to the Mu-Silicium folder are taken back at the end, also after an error.
param([Parameter(Mandatory)][string]$Out, [string]$Python = 'python', [string]$Sdk, [string]$Llvm, [string]$Mu, [string]$Venv, [string]$Git)
$ErrorActionPreference = 'Stop'; $repo = Split-Path $PSScriptRoot; $work = "$repo\work"; $Out = [IO.Path]::GetFullPath([IO.Path]::Combine((Get-Location).Path, $Out))
if (-not $Sdk) { $Sdk = "$work\sdk" }; if (-not $Llvm) { $Llvm = "$work\llvm" }; if (-not $Mu) { $Mu = $(if ($env:WOA_MU) { $env:WOA_MU } else { "$work\mu" }) }
if (-not $Venv) { $Venv = $(if ($env:WOA_VENV) { $env:WOA_VENV } else { "$work\venv" }) }; if (-not $Git) { $Git = $(if ($env:WOA_GIT) { $env:WOA_GIT } else { "$work\git\cmd" }) }
$COMMIT = '96d84defd36bc14748b9d5655cdb9aa9ac7e8035'; $log = "$work\uefi_build.log"; $v = '10.0.28000.0'
function Stop-Build([string]$m) { throw "boot image: $m" }
foreach ($p in "$Mu\build_uefi.py", "$Git\git.exe", "$Llvm\bin\clang.exe", "$Sdk\microsoft.windows.sdk.cpp\c\Include\$v", "$Sdk\microsoft.windows.sdk.buildtools\bin\$v\x64\rc.exe") { if (-not (Test-Path $p)) { Stop-Build "$p is missing (build\get.py)" } }
if ("$(& "$Git\git.exe" -c safe.directory=* -C $Mu rev-parse HEAD)".Trim() -ne $COMMIT) { Stop-Build "$Mu is not the version this was made with ($COMMIT)" }

# Python environment of its own, with exactly the packages Mu-Silicium asks for
if (-not (Test-Path "$Venv\Scripts\python.exe")) {
    & $Python -m venv $Venv; if ($LASTEXITCODE) { Stop-Build 'no Python environment' }
    & "$Venv\Scripts\python.exe" -m pip install --quiet --disable-pip-version-check -r "$Mu\pip-requirements.txt" | Out-Null; if ($LASTEXITCODE) { Stop-Build 'installing the Python packages failed' }
}
Copy-Item "$PSScriptRoot\sitecustomize.py" "$Venv\Lib\site-packages\sitecustomize.py" -Force

$env:PATH = "$Venv\Scripts;$Git;$Llvm\bin;$env:PATH"; $env:CLANG_BIN = "$Llvm\bin\"; $env:CLANGPDB_DLL = "$Llvm\bin"; $env:PYTHONUTF8 = '1'; $env:GIT_TERMINAL_PROMPT = '0'
$kit = "$Sdk\microsoft.windows.sdk.cpp\c"; $bin = "$Sdk\microsoft.windows.sdk.buildtools\bin"      # for sitecustomize.py
$sdkv = @{ WINDOWSSDKDIR = "$kit\"; UNIVERSALCRTSDKDIR = "$kit\"; EXTENSIONSDKDIR = "$kit\Extension SDKs"; UCRTVERSION = $v; WINDOWSSDKVERSION = "$v\"; WINDOWSSDKLIBVERSION = "$v\"; WINDOWSSDKBINPATH = "$bin\"; WINDOWSSDKVERBINPATH = "$bin\$v\" }
foreach ($k in $sdkv.Keys) { Set-Item "env:F6_SDK_$k" $sdkv[$k] }

$cfg = [IO.File]::ReadAllText("$Mu\Resources\Configs\peridot.toml")      # without these two fields the phone's bootloader hangs
if ($cfg -notmatch 'os_version\s*=\s*"\d+' -or $cfg -notmatch 'os_patch_level\s*=\s*"\d{4}-\d\d') { Stop-Build 'os_version / os_patch_level missing in peridot.toml' }
$acpi = "$Mu\Silicium-ACPI\Platforms\Xiaomi\peridot"; $pkg = "$Mu\Platforms\Xiaomi\peridotPkg"; $libs = 'AcpiTableUpdateLib', 'PlatformSecLib'; $own = 'F6AdspDxe', 'F6GicDxe', 'F6ScreenDxe'
$files = @{ inf = "$acpi\AcpiTables.inf"; dsc = "$pkg\peridot.dsc"; dxe = "$pkg\Include\DXE.inc"; pil = "$Mu\Binaries\peridot\RawFiles\uefipil.cfg"; bm = "$Mu\Silicon\Qualcomm\QcomPkg\Library\PlatformBootManagerLib\PlatformBootManager.c"
             map = "$pkg\Library\MemoryMapLib\MemoryMapLib.c" }
$keep = @{}; foreach ($k in $files.Keys) { $keep[$k] = [IO.File]::ReadAllBytes($files[$k]) }
$utf = { param($k) [Text.Encoding]::UTF8.GetString($keep[$k]) }; $lat = [Text.Encoding]::GetEncoding(28591)
if ((Test-Path "$pkg\Drivers") -or @($libs | Where-Object { Test-Path "$pkg\Library\$_" }).Count -or (& $utf 'inf') -match 'F6TYPEC') { Stop-Build "$Mu still holds changes of an interrupted build. Run: git -C `"$Mu`" checkout . and delete $pkg\Drivers and, in $pkg\Library, $($libs -join ' and ')" }
function Set-Once([string]$text, [regex]$rx, [string]$new, [string]$what) { if ($rx.Matches($text).Count -ne 1) { Stop-Build "$what not found" }; $rx.Replace($text, $new) }

try {
    if ((& $utf 'map') -notmatch 'WLAN_MSA') { & "$Git\git.exe" -c safe.directory=* -c core.autocrlf=false -C $Mu apply --ignore-whitespace "$PSScriptRoot\memory_map.patch"; if ($LASTEXITCODE) { Stop-Build 'memory_map.patch does not fit' } }
    $b = Set-Once (& $utf 'bm') '(?s)  EFI_STATUS Status;\r?\n  EFI_EVENT  InitEvent;\r?\n\r?\n  // Create SD Card Init Event.*?CloseEvent  \(InitEvent\);\r?\n\r?\n' '' 'SD card setup'
    [IO.File]::WriteAllText($files.bm, (Set-Once $b '(?s)STATIC\r?\nVOID\r?\nDummyNotify \(.*?\r?\n\}\r?\n\r?\n' '' 'DummyNotify'))
    foreach ($o in $own) { New-Item -ItemType Directory "$pkg\Drivers\$o" -Force | Out-Null; Copy-Item "$PSScriptRoot\f6drivers\$o\*" "$pkg\Drivers\$o" }
    [IO.File]::AppendAllText("$pkg\Drivers\F6AdspDxe\F6AdspDxe.inf", "`n`n[BuildOptions]`n  *_*_*_CC_FLAGS = -DF6_WPSS -DF6_BT -DF6_SOUND -DF6_LLCC -DF6_SENS`n")
    foreach ($o in $libs) { Copy-Item "$PSScriptRoot\f6drivers\$o" "$pkg\Library\$o" -Recurse }
    $a = "  ConfigurationMapLib|peridotPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf`n"; $c = (& $utf 'dsc').Replace("`r`n", "`n"); if (-not $c.Contains($a)) { Stop-Build 'place for our libraries not found' }
    [IO.File]::WriteAllText($files.dsc, $c.Replace($a, $a + (($libs | ForEach-Object { "  $_|peridotPkg/Library/$_/$_.inf`n" }) -join '')).TrimEnd() + "`n" + (($own | ForEach-Object { "  peridotPkg/Drivers/$_/$_.inf`n" }) -join ''))
    [IO.File]::WriteAllText($files.dxe, (& $utf 'dxe').TrimEnd() + "`n" + (($own | ForEach-Object { "  INF peridotPkg/Drivers/$_/$_.inf`n" }) -join ''))

    # Which firmware the loader may start, from where and into which memory (areas of the phone's own device tree). By name (modem_a): the partition type given there is that of C: too
    $c = Set-Once ([Text.Encoding]::ASCII.GetString($keep.pil)) '(?s)(\r?\n\[FULL_WPSS\]\r?\n(?:(?!\r?\n\[).)*?\nImagePath = )\\image\\wpss(?=\r?\n)' '${1}\image\qca6750\wpss' 'folder of FULL_WPSS'
    $c = Set-Once $c '(?s)(\r?\n\[RETAIL\]\r?\n(?:(?!\r?\n\[).)*?(\r?\n)FULL_ADSP2_DTB)(?=\r?\n)' '${1}${2}FULL_WPSS' 'list of allowed images'
    foreach ($s in @('FULL_ADSP_DTB', '0xA1900000', '0x80000'), @('FULL_ADSP', '0x9D400000', '0x4500000'), @('FULL_WPSS', '0x9BB00000', '0x1900000')) {
        $c = Set-Once $c "(?s)(\r?\n\[$($s[0])\]\r?\n(?:(?!\r?\n\[).)*?\n)PartiGuid = [^\r\n]+" '${1}PartiLabel = modem_a' $s[0]
        $c = Set-Once $c "(?s)(\r?\n\[$($s[0])\]\r?\n(?:(?!\r?\n\[).)*?\nResvMemoryStart = )\S+(\r?\nResvMemorySize = )\S+" "`${1}$($s[1])`${2}$($s[2])" "memory area of $($s[0])"
    }
    [IO.File]::WriteAllBytes($files.pil, [Text.Encoding]::ASCII.GetBytes($c))

    & $Python -I "$PSScriptRoot\make_ssdt.py" "$acpi\DSDT.aml" "$acpi\F6TYPEC.aml" --gpu --panels "$PSScriptRoot\panel" --bt --glink --cluster "$acpi\F6DSDT.aml" --idle "$acpi\F6GTDT.aml" "$Mu\Silicium-ACPI\Silicon\Qualcomm\Palawan\GTDT.aml" | Out-Null
    if ($LASTEXITCODE) { Stop-Build 'the ACPI tables could not be made' }
    $c = [Text.Encoding]::ASCII.GetString($keep.inf).Replace("`r`n", "`n")
    foreach ($x in @("  ASL|DSDT.aml`n", "  ASL|F6DSDT.aml`n  ASL|F6TYPEC.aml`n  ASL|F6IORT.aml`n  ASL|Kailua/FACS.aml`n"), @("  ASL|Common/SSDT.aml`n", ''), @("  ASL|Palawan/GTDT.aml`n", "  ASL|F6GTDT.aml`n")) { if (-not $c.Contains($x[0])) { Stop-Build "list of tables: $($x[0].Trim()) not found" }; $c = $c.Replace($x[0], $x[1]) }
    [IO.File]::WriteAllText($files.inf, $c)

    Push-Location $Mu; try { cmd.exe /c "python `"$PSScriptRoot\run_build.py`" -d peridot -r RELEASE > `"$log`" 2>&1"; $x = $LASTEXITCODE } finally { Pop-Location }
} finally {
    foreach ($k in $files.Keys) { [IO.File]::WriteAllBytes($files[$k], $keep[$k]) }
    foreach ($d in @($libs | ForEach-Object { "$pkg\Library\$_" }) + "$pkg\Drivers") { if (Test-Path $d) { [IO.Directory]::Delete($d, $true) } }; foreach ($o in 'F6TYPEC', 'F6GTDT', 'F6DSDT', 'F6IORT') { [IO.File]::Delete("$acpi\$o.aml") }
}
if ($x) { Get-Content $log -Tail 25; Stop-Build "the build ended with $x, see $log" }

# The finished firmware volume must hold every part of ours; an image without one of them can crash or damage nothing visible for days
$b = "$Mu\Build\peridotPkg\RELEASE_CLANGPDB"; $fv = $lat.GetString([IO.File]::ReadAllBytes("$b\FV\FVMAIN.Fv")); $z = "$([char]0)"; $id = { param($g) $lat.GetString(([guid]$g).ToByteArray()) }
$bds = $lat.GetString([IO.File]::ReadAllBytes((Get-ChildItem "$b\AARCH64" -Recurse -Filter BdsDxe.efi | Sort-Object LastWriteTime | Select-Object -Last 1).FullName))
$g = $fv.IndexOf("GTDT$([char]156)$z$z$z"); $test = [ordered]@{
    'our devices' = -not @('F6WA0003', 'F6WA0004', 'F6WA0008', 'F6WA000E', 'F6WA000F', 'F6WA0010', 'QCOM0A84', 'QCOM0A0D', 'QCOM06DC', 'QCOM06DF', 'QCOM06E1', 'QCOM0AE2', 'QCOM0A0C', 'QCOM0C16', 'QCOM0A6B', 'QCOM0C09', 'QCOM068F', 'QCOM8635' | Where-Object { -not $fv.Contains("$_$z") }).Count
    'table for hibernation' = $fv.Contains("FACS@$z$z$z"); 'no signing hook' = -not $fv.Contains('SSDE')
    'sleep states' = [regex]::Matches($fv, 'Kryo(Silver[0-2]|Gold[0-3]|Prime0)\.C[134]\x00').Count -eq 24 -and [regex]::Matches($fv, 'L3Cluster\.D4\x00').Count -eq 1 -and [regex]::Matches($fv, 'ACPI0010\x00').Count -eq 1
    'timers' = $g -ge 0 -and @(0..3 | Where-Object { [int]$fv[$g + 0x34 + 8 * $_] -eq 4 }).Count -eq 4; 'one main table' = [regex]::Matches($fv, 'DSDT[\x00-\xFF]{4}\x02[\x00-\xFF]QCOMM ').Count -eq 1
    'start of the processors' = $fv.Contains((& $id '2D5E0C41-7B3A-4C6D-9E18-F6A0C3E1D824')) -and $fv.Contains('\image\qca6750\wpss') -and $fv -match 'FULL_ADSP2_DTB\r?\nFULL_WPSS\r?\n'
    'interrupt controller' = $fv.Contains((& $id '8C1B7E52-3F96-4D0A-B2C4-F6A0C3E1D825')); 'screen' = $fv.Contains((& $id '5B0E9D34-61C7-4F2A-8E75-F6A0C3E1D826')) -and $fv.Contains("MDP_REGS$z") -and $fv.Contains('BLCP')
    'all three screens' = -not @('n16t 36 0f 0b', 'n16t 42 02 0a', 'n16t 42 0a 0c' | Where-Object { -not $fv.Contains("<PanelDescription>$_ Single DSI") }).Count -and $fv.Contains("$([char]8)PNLT$([char]14)$([char]255)$z") -and @(Get-ChildItem "$b\AARCH64" -Recurse -Filter Sec.efi | Sort-Object LastWriteTime | Select-Object -Last 1 | Where-Object { $lat.GetString([IO.File]::ReadAllBytes($_.FullName)).Contains('msm_drm.dsi_display0=') }).Count -eq 1
    'memory routing' = $fv.Contains('F6IORT  '); 'chip data' = $fv.Contains("$([char]8)SOSI$([char]14)") -and $bds.Contains((& $id 'F4E5C7D0-D239-47CB-AACD-7F66EF763238')); 'no SD card setup' = -not $bds.Contains((& $id 'b7972c36-8a4c-4a56-8b02-1159b52d4bfb')) }
$bad = @($test.Keys | Where-Object { -not $test[$_] }); foreach ($k in $test.Keys) { "$(if ($test[$k]) { 'ok   ' } else { 'BAD  ' }) $k" }; if ($bad.Count) { Stop-Build "parts missing in the result: $($bad -join ', ')" }
Copy-Item "$Mu\Mu-peridot.img" $Out -Force; "$Out $((Get-Item $Out).Length) bytes"
