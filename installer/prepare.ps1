# Fetches the small tools the installer itself needs into work\ of this folder and checks what the PC still lacks. Nothing is installed into Windows.
#   prepare.ps1              platform-tools (adb, fastboot) from Google, Python from its NuGet package; then looks for Microsoft's compiler
#   prepare.ps1 -Compiler    as administrator: starts Microsoft's own installer for the free compiler ("Build Tools"), with only the parts needed here (about 3 GB)
#   prepare.ps1 -PhoneTools  only adb and fastboot, for the tab "Tools"
param([switch]$Compiler, [switch]$PhoneTools)
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'; [Net.ServicePointManager]::SecurityProtocol = 'Tls12'
$work = "$(Split-Path $PSScriptRoot)\work"; New-Item -ItemType Directory -Force "$work\dl" | Out-Null
$tools = @(
    @{ Name = 'platform-tools 37.0.4'; To = 'platform-tools'; Inside = 'platform-tools'; Test = 'adb.exe'; Size = 8186951; Sha = '03970b47fa3fa4115287c1ed1a47226bbee4d7af467abf42b31ddcdbac02722a'; Url = 'https://dl.google.com/android/repository/platform-tools_r37.0.4-win.zip' }
    @{ Name = 'Python 3.12.10'; To = 'python'; Inside = 'tools'; Test = 'python.exe'; Size = 14515433; Sha = '0eb85c2dfccccf1b17352de4c397f69194035b7d37149eacc16f1147d93de3b8'; Url = 'https://api.nuget.org/v3-flatcontainer/python/3.12.10/python.3.12.10.nupkg' })
if ($Compiler) {
    $f = "$work\dl\vs_BuildTools.exe"; Invoke-WebRequest -UseBasicParsing 'https://aka.ms/vs/stable/vs_buildtools.exe' -OutFile $f
    $g = Get-AuthenticodeSignature $f; if ($g.Status -ne 'Valid' -or $g.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') { 'STOP: this file is not signed by Microsoft'; exit 1 }
    'Microsoft''s installer is running, this takes a while ...'; $a = @('--passive', '--wait', '--norestart'); foreach ($c in 'VC.Tools.x86.x64', 'VC.Tools.ARM64', 'VC.Tools.ARM64EC', 'VC.Runtimes.ARM64.Spectre', 'VC.Runtimes.ARM64EC.Spectre') { $a += '--add', "Microsoft.VisualStudio.Component.$c" }
    $p = Start-Process $f -ArgumentList $a -Wait -PassThru; if ($p.ExitCode -notin 0, 3010) { "STOP: Microsoft's installer ended with $($p.ExitCode)"; exit 1 }; if ($p.ExitCode -eq 3010) { 'Please restart the PC once, then go on.' }; 'compiler: installed'; exit 0
}
if ($PhoneTools) { $tools = @($tools[0]) }; foreach ($t in $tools) {
    $to = "$work\$($t.To)"; $mark = "$to\.f6_done"; if ((Test-Path $mark) -and [IO.File]::ReadAllText($mark) -eq $t.Sha -and (Test-Path "$to\$($t.Test)")) { "$($t.Name): ready"; continue }
    $f = "$work\dl\$(Split-Path $t.Url -Leaf).zip"
    if (-not (Test-Path $f) -or (Get-FileHash $f).Hash -ne $t.Sha) { "$($t.Name): downloading $([math]::Round($t.Size / 1MB)) MB from $(([uri]$t.Url).Host)"; for ($i = 1; ; $i++) { try { Invoke-WebRequest -UseBasicParsing $t.Url -OutFile $f; break } catch { if ($i -ge 3) { "STOP: $($t.Name) could not be downloaded, is the PC online? ($($_.Exception.Message))"; exit 1 }; "  did not work, trying again ($($_.Exception.Message))"; Start-Sleep (3 * $i) } }; if ((Get-FileHash $f).Hash -ne $t.Sha) { Remove-Item $f; "STOP: $($t.Name) is not the expected file, nothing was kept"; exit 1 } }
    $x = "$to.new"; foreach ($d in $x, $to) { if (Test-Path $d) { Remove-Item -LiteralPath $d -Recurse -Force } }; Expand-Archive $f $x; Move-Item "$x\$($t.Inside)" $to; Remove-Item -LiteralPath $x -Recurse -Force; [IO.File]::WriteAllText($mark, $t.Sha); "$($t.Name): ready"
}
if ($PhoneTools) { exit 0 }
$o = & "$work\python\python.exe" -I -c "import sys; sys.dont_write_bytecode = True; sys.path.insert(0, sys.argv[1]); import toolchain; print('\n'.join(m for m in toolchain.check() if 'Visual Studio' in m))" "$(Split-Path $PSScriptRoot)\build"; if ($LASTEXITCODE) { 'STOP: the compiler check failed'; exit 1 }
$o = @($o | Where-Object { $_ }); if ($o) { $o | ForEach-Object { "missing: $_" }; 'NEED COMPILER'; exit 1 }; 'Microsoft''s compiler: found'
# Room that is still needed: 4 GB for building, up to 14 GB for the parts that are not there yet (by their share of the download), 12 GB for the backup if it is still to be made on this drive
$repo = Split-Path $PSScriptRoot; $disk = (Split-Path $work -Qualifier).TrimEnd(':'); $l = [IO.File]::ReadAllText("$repo\build\inputs.json") | ConvertFrom-Json; $open = @($l | Where-Object { $m = "$work\$($_.to -replace '/', '\')\.f6_done"; -not (Test-Path $m) -or [IO.File]::ReadAllText($m) -ne $(if ($_.sha256) { $_.sha256 } else { $_.commit }) })
$s = try { [IO.File]::ReadAllText("$work\installer.json") | ConvertFrom-Json } catch { $null }; $b = if ($s.Checked) { $s.Checked } elseif ($s.Done -contains 'backup') { $s.Backup }; $saved = $b -and (Test-Path "$b\super.img"); $there = -not $s.Backup -or $s.Backup -like "${disk}:*"
$want = 4 + 14 * ($open | Measure-Object size -Sum).Sum / ($l | Measure-Object size -Sum).Sum + $(if (-not $saved -and $there) { 12 } else { 0 }); $want = [math]::Ceiling($want)
$g = [math]::Floor((Get-PSDrive $disk).Free / 1GB); if ($g -lt $want) { "STOP: only $g GB are free on drive ${disk}:, about $want GB are needed"; exit 1 }; "free space: $g GB, needed: about $want GB"
