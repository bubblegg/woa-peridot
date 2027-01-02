# Is there a newer version of this project on GitHub? The installer window asks that every time it opens, and with the buttons of the tab "Update".
#   version.ps1 -Check   only asks: saves GitHub's CHANGES.md as work\newest.md and says what is newer      -Get   brings the files that changed into this folder
# The folder work (your parts, certificate and kits) and a backup are never touched. The files before are kept in work\version_before.
#   -List <file>   where GitHub's CHANGES.md goes instead of work\newest.md      -From <folder>, -Project <folder>   for tests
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
# Every file has a fingerprint in GitHub's list. Only files with another fingerprint than here are fetched and replaced, all others are not touched
$x = "$work\version_new"; if (Test-Path $x) { Remove-Item -LiteralPath $x -Recurse -Force }; New-Item -ItemType Directory $x | Out-Null; $src = "$x\project"; New-Item -ItemType Directory $src | Out-Null
$sha = [Security.Cryptography.SHA1]::Create()
function Get-Print([string]$file) { $b = [IO.File]::ReadAllBytes($file); $h = [Text.Encoding]::ASCII.GetBytes("blob $($b.Length)`0"); $a = New-Object byte[] ($h.Length + $b.Length); $h.CopyTo($a, 0); $b.CopyTo($a, $h.Length); [BitConverter]::ToString($sha.ComputeHash($a)).Replace('-', '').ToLower() }
function Get-Names([string]$folder) { $n = (Get-Item -LiteralPath $folder).FullName.TrimEnd('\').Length + 1; Get-ChildItem -LiteralPath $folder -Recurse -File -Force | ForEach-Object { $_.FullName.Substring($n).Replace('\', '/') } | Where-Object { $_ -notmatch '^(work|backup|\.git)/|(^|/)__pycache__/' } }
$there = @{}; $whole = $From; $web = @{ UseBasicParsing = $true; TimeoutSec = 60; Headers = @{ 'User-Agent' = 'installer' } }
if (-not $From) {
    try {
        $commit = (Invoke-WebRequest @web "https://api.github.com/repos/$name/commits/main").Content | ConvertFrom-Json; $tree = (Invoke-WebRequest @web "https://api.github.com/repos/$name/git/trees/$($commit.commit.tree.sha)?recursive=1").Content | ConvertFrom-Json
        if ($tree.truncated) { throw 'the list is cut off' }; foreach ($f in $tree.tree) { if ($f.type -eq 'blob') { $there[$f.path] = $f.sha } }
    } catch { 'GitHub gives no list of the files right now, so everything is fetched once (about 4 MB) ...'; $there = @{}; Invoke-WebRequest @web "https://github.com/$name/archive/refs/heads/main.zip" -OutFile "$x\main.zip"; Add-Type -AssemblyName System.IO.Compression.FileSystem; [IO.Compression.ZipFile]::ExtractToDirectory("$x\main.zip", "$x\z"); $whole = @(Get-ChildItem "$x\z" -Directory)[0].FullName }
}
if ($whole) { foreach ($f in Get-Names $whole) { $there[$f] = Get-Print "$whole\$f" } }
foreach ($f in 'CHANGES.md', 'Install.cmd', 'installer/window.ps1', 'build/kit.py', 'setup/update.ps1') { if (-not $there[$f]) { "STOP: GitHub's list is not complete ($f is missing). Nothing was changed."; exit 1 } }
foreach ($f in $there.Keys) { if ($f -match '(^|/)\.\.(/|$)|[:\\]' -or $f -match '^(work|backup|\.git)/') { "STOP: GitHub's list has a place that does not belong to this project ($f). Nothing was changed."; exit 1 } }
$need = @($there.Keys | Where-Object { -not (Test-Path -LiteralPath "$Project\$_" -PathType Leaf) -or (Get-Print "$Project\$_") -ne $there[$_] } | Sort-Object)
# files of the project's own folders that the new version does not have any more. Whatever else lies here stays
$dirs = @($there.Keys | Where-Object { $_ -match '/' } | ForEach-Object { $_.Split('/')[0] } | Select-Object -Unique); $gone = @($dirs | Where-Object { Test-Path "$Project\$_" } | ForEach-Object { $d = $_; Get-Names "$Project\$d" | ForEach-Object { "$d/$_" } } | Where-Object { -not $there[$_] })
"$($need.Count) of $($there.Count) files are new or changed$(if ($gone) { ", $($gone.Count) are not needed any more" })"
foreach ($f in $need) {
    $to = "$src\$f"; New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null; if ($need.Count -le 40) { "  $f" }
    if ($whole) { Copy-Item -LiteralPath "$whole\$f" $to } else { $url = "https://raw.githubusercontent.com/$name/$($commit.sha)/$((@($f.Split('/') | ForEach-Object { [Uri]::EscapeDataString($_) })) -join '/')"; try { Invoke-WebRequest @web $url -OutFile $to } catch { Start-Sleep 2; try { Invoke-WebRequest @web $url -OutFile $to } catch { "STOP: $f could not be fetched ($($_.Exception.Message)). Nothing was changed, please try again."; exit 1 } } }
    if ((Get-Print $to) -ne $there[$f]) { "STOP: $f did not arrive complete. Nothing was changed, please try again."; exit 1 }
}
if (-not (Test-Path "$src\CHANGES.md") -or (Get-Version "$src\CHANGES.md") -lt $new) { 'STOP: GitHub gave an older version than its list says. Please try again in a few minutes. Nothing was changed.'; exit 1 }
# the files before go to work\version_before. The list of versions comes last: broken off in the middle, the next try goes on
$old = "$work\version_before"; if (Test-Path $old) { Remove-Item -LiteralPath $old -Recurse -Force }; New-Item -ItemType Directory $old | Out-Null; $done = @(); $need = @($need | Where-Object { $_ -ne 'CHANGES.md' }) + 'CHANGES.md'
try {
    foreach ($f in $need + $gone) { if (Test-Path -LiteralPath "$Project\$f") { New-Item -ItemType Directory -Force (Split-Path "$old\$f") | Out-Null; Copy-Item -LiteralPath "$Project\$f" "$old\$f" } }
    foreach ($f in $gone) { $done += $f; Remove-Item -LiteralPath "$Project\$f" -Force }
    foreach ($f in $need) { $done += $f; New-Item -ItemType Directory -Force (Split-Path "$Project\$f") | Out-Null; Copy-Item -LiteralPath "$src\$f" "$Project\$f" -Force }
} catch { "STOP: $($_.Exception.Message) Putting the version before back ..."; foreach ($f in $done) { try { if (Test-Path -LiteralPath "$old\$f") { Copy-Item -LiteralPath "$old\$f" "$Project\$f" -Force } elseif (Test-Path -LiteralPath "$Project\$f") { Remove-Item -LiteralPath "$Project\$f" -Force } } catch { if ((Test-Path -LiteralPath "$old\$f") -and (Get-Print "$old\$f") -ne (Get-Print "$Project\$f")) { "$f could not be put back, it is still in $old" } } }; exit 1 }
foreach ($f in $gone) { $d = Split-Path "$Project\$f"; while ($d.Length -gt $Project.Length -and (Test-Path -LiteralPath $d) -and -not (Get-ChildItem -LiteralPath $d -Force)) { Remove-Item -LiteralPath $d -Force; $d = Split-Path $d } }
Remove-Item -LiteralPath $x -Recurse -Force; if (@($need + $gone) -match '^(installer/|Install\.cmd$)') { 'NEW WINDOW' }; 'NEW VERSION READY'; exit 0
