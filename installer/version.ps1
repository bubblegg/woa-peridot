# Is there a newer version of this project on GitHub? The installer window asks that every time it opens, and with the buttons of the tab "Update".
#   version.ps1 -Check   only asks: saves GitHub's CHANGES.md as work\newest.md and says what is newer      -Get   fetches it into this folder
# The folder work (your parts, certificate and kits) and a backup are never touched. The version before is kept in work\version_before.
#   -List <file>   where GitHub's CHANGES.md goes instead of work\newest.md      -From <zip or folder>, -Project <folder>   for tests
param([switch]$Check, [switch]$Get, [string]$List, [string]$From, [string]$Project = (Split-Path $PSScriptRoot))
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'; [Net.ServicePointManager]::SecurityProtocol = 'Tls12'; $name = 'bubblegg/woa-peridot'; $work = "$Project\work"; New-Item -ItemType Directory -Force $work | Out-Null; if (-not $List) { $List = "$work\newest.md" }
function Get-Version([string]$file) { $m = if (Test-Path $file) { [regex]::Match([IO.File]::ReadAllText($file), '(?m)^## (\d+(?:\.\d+)+)') }; if ($m.Success) { [version]$m.Groups[1].Value } }
$here = Get-Version "$Project\CHANGES.md"; "this folder: version $here"
if (-not $From) {
    try { $r = Invoke-WebRequest -UseBasicParsing "https://raw.githubusercontent.com/$name/main/CHANGES.md" -TimeoutSec 20 -Headers @{ 'Cache-Control' = 'no-cache' }; [IO.File]::WriteAllBytes($List, $r.RawContentStream.ToArray()) }
    catch { if ([int]$_.Exception.Response.StatusCode -eq 404) { "STOP: There is no newer version on GitHub: the project there is still from before this tab and has no list of versions yet." } else { "STOP: GitHub cannot be reached, is the PC online? ($($_.Exception.Message))" }; exit 1 }
} else { if (Test-Path $From -PathType Container) { Copy-Item "$From\CHANGES.md" $List -Force } }
$new = Get-Version $List; if (-not $new) { 'STOP: GitHub''s list of versions cannot be read.'; exit 1 }; "GitHub: version $new"
if ($new -le $here) { 'You have the newest version.'; exit 0 }
''; "New since yours:"; foreach ($l in [IO.File]::ReadAllLines($List)) { if ($l -match '^## (\d+(?:\.\d+)+)') { $on = [version]$Matches[1] -gt $here }; if ($on) { $l } }
if (-not $Get) { exit 0 }

if (Test-Path "$Project\.git") {      # a clone: git knows best, and it refuses by itself when something was changed here
    $git = @("$work\git\cmd\git.exe", 'git.exe' | Where-Object { Get-Command $_ -ErrorAction SilentlyContinue })[0]; if (-not $git) { 'STOP: this folder is a git clone, but git was not found. Please pull yourself.'; exit 1 }
    cmd.exe /c "`"$git`" -C `"$Project`" pull --ff-only 2>&1"; if ($LASTEXITCODE) { 'STOP: git could not bring the new version, the reason is above. Nothing was lost.'; exit 1 }; 'NEW VERSION READY'; exit 0
}
$x = "$work\version_new"; if (Test-Path $x) { Remove-Item -LiteralPath $x -Recurse -Force }; New-Item -ItemType Directory $x | Out-Null
if ($From) { Copy-Item -LiteralPath $From "$x\project" -Recurse } else { 'downloading ...'; Invoke-WebRequest -UseBasicParsing "https://github.com/$name/archive/refs/heads/main.zip" -OutFile "$x\main.zip"; Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::ExtractToDirectory("$x\main.zip", "$x\z"); Move-Item @(Get-ChildItem "$x\z" -Directory)[0].FullName "$x\project" }
$src = "$x\project"; foreach ($f in 'CHANGES.md', 'Install.cmd', 'installer\window.ps1', 'build\kit.py', 'setup\update.ps1') { if (-not (Test-Path "$src\$f")) { "STOP: the download is not complete ($f is missing). Nothing was changed."; exit 1 } }
if ((Get-Version "$src\CHANGES.md") -lt $new) { 'STOP: GitHub gave an older version than its list says. Please try again in a few minutes. Nothing was changed.'; exit 1 }
# only the project's own folders and the files beside them; whatever else lies here stays
$dirs = @(Get-ChildItem $src -Directory -Force | Where-Object { $_.Name -notin 'work', 'backup', '.git' } | ForEach-Object Name); $old = "$work\version_before"; if (Test-Path $old) { Remove-Item -LiteralPath $old -Recurse -Force }; New-Item -ItemType Directory $old | Out-Null
function Copy-Tree([string]$a, [string]$b) { robocopy.exe $a $b /MIR /R:2 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "copying $(Split-Path $a -Leaf) failed" } }
foreach ($d in $dirs) { if (Test-Path "$Project\$d") { Copy-Tree "$Project\$d" "$old\$d" } }; Get-ChildItem $Project -File -Force | Where-Object { Test-Path "$src\$($_.Name)" } | Copy-Item -Destination $old
try { foreach ($d in $dirs) { Copy-Tree "$src\$d" "$Project\$d" }; Get-ChildItem $src -File -Force | Copy-Item -Destination $Project -Force }
catch { "STOP: $($_.Exception.Message). Putting the version before back ..."; foreach ($d in Get-ChildItem $old -Directory -Force) { Copy-Tree $d.FullName "$Project\$($d.Name)" }; Get-ChildItem $old -File -Force | Copy-Item -Destination $Project -Force; exit 1 }
Remove-Item -LiteralPath $x -Recurse -Force; 'NEW VERSION READY'; exit 0
