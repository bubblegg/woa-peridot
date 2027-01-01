# Runs on the phone, by itself: sets the new Windows up in stages, with a restart after each one. Log: C:\f6woa\setup.log
#   stage 1   while Windows prepares itself (unattend.xml, "specialize"): trust the kit's certificate, settings, power driver
#   stage 2   after the first sign-in: everything except graphics and video        stage 3   graphics and video        stage 4   check, done
# Why in stages: the other drivers need the power driver running from the start of Windows, and the graphics driver needs all of them.
#   -Specialize   stage 1        -Register   makes the task that does the other stages (first sign-in)        (nothing)   the task itself
# A stage that ends in a crash is tried once more after the restart. Then the setup stops and says so in the log, so that the phone never restarts for ever.
param([switch]$Specialize, [switch]$Register)
$ErrorActionPreference = 'Continue'; $kit = Split-Path $PSScriptRoot; $log = "$kit\setup.log"; $key = 'HKLM:\SOFTWARE\F6WoA'; $task = 'F6WoASetup'; $window = 'F6WoAProgress'
function Say([string]$s) { "$(Get-Date -Format 's') $s" | Out-File $log -Append -Encoding utf8 }
function Get-State([string]$n) { [int](Get-ItemProperty $key -Name $n -ErrorAction SilentlyContinue).$n }
function Set-State([string]$n, [int]$v) { if (-not (Test-Path $key)) { New-Item $key -Force | Out-Null }; Set-ItemProperty $key $n $v -Type DWord }
function Install-Stage([int]$n) {
    $own = (New-Object Security.Cryptography.X509Certificates.X509Certificate2 "$PSScriptRoot\f6_test.cer").Thumbprint
    foreach ($p in ([IO.File]::ReadAllText("$PSScriptRoot\packages.json") | ConvertFrom-Json).packages | Where-Object stage -eq $n) {
        $i = @(Get-ChildItem "$kit\drivers\$($p.name)" -Filter *.inf); if ($i.Count -ne 1) { Say "driver $($p.name): MISSING in the kit"; continue }
        # Windows would ask on the screen about a signature it does not trust, and wait for an answer for ever. So look first
        $g = Get-AuthenticodeSignature @(Get-ChildItem "$kit\drivers\$($p.name)" -Filter *.cat)[0].FullName
        if ($g.SignerCertificate.Thumbprint -eq $own -and $g.Status -ne 'Valid') { Say "driver $($p.name): FAILED: Windows does not trust its signature (certificate from $($g.SignerCertificate.NotBefore.ToString('yyyy-MM-dd')), clock of the phone $(Get-Date -Format 'yyyy-MM-dd'))"; continue }
        Say "driver $($p.name) ..."; $o = pnputil.exe /add-driver $i[0].FullName /install; $c = $LASTEXITCODE      # 0 done, 259 nothing to install it on (yet), 3010 done after a restart
        Say "driver $($p.name): $(if ($c -in 0, 259, 3010) { 'ok' } else { "FAILED: $(($o | Where-Object { $_ -match '\S' }) -join ' ')" }) ($c)"; Write-VolumeCache $env:SystemDrive[0]
    } }

if ($Specialize) {
    Say 'stage 1: certificate, settings, power driver'
    foreach ($s in 'Root', 'TrustedPublisher') { certutil.exe -addstore -f $s "$PSScriptRoot\f6_test.cer" | Out-Null; Say "certificate in ${s}: $(if ($LASTEXITCODE) { "FAILED $LASTEXITCODE" } else { 'ok' })" }
    foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\machine_setup.ps1") { Say "  $l" }
    Install-Stage 1; Set-State Stage 2; Write-VolumeCache $env:SystemDrive[0]; exit 0
}
if ($Register) {
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$PSCommandPath`""
    Register-ScheduledTask $task -Action $a -Trigger (New-ScheduledTaskTrigger -AtStartup) -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 1)) -Force | Out-Null
    # a window that shows what happens, for whoever is signed in
    $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\progress.ps1`""
    Register-ScheduledTask $window -Action $a -Trigger (New-ScheduledTaskTrigger -AtLogOn) -Principal (New-ScheduledTaskPrincipal -GroupId 'S-1-5-32-544' -RunLevel Highest) -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries) -Force | Out-Null
    Start-ScheduledTask $task; Start-ScheduledTask $window; exit 0
}

$stage = Get-State Stage; if ($stage -lt 2) { $stage = 2; Set-State Stage 2 }
$try = (Get-State Tries) + 1; Set-State Tries $try; Say "stage ${stage}, try $try"
if ($try -gt 2) { Say "STOPPED: stage $stage did not come to its end twice. See docs\INSTALL.md, 'If something goes wrong'"; Unregister-ScheduledTask $task, $window -Confirm:$false; exit 1 }
Start-Sleep 30      # let Windows finish its own start first
for ($i = 0; $i -lt 60 -and (Get-Process TiWorker, TrustedInstaller -ErrorAction SilentlyContinue); $i++) { Start-Sleep 10 }      # never restart into the middle of a Windows update
if ($stage -le 3) {
    Install-Stage $stage
    if ($stage -eq 2) { foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\machine_setup.ps1") { Say "  $l" } }      # again: now for the account made since, too
    if ($stage -eq 3) { foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\file_transfer.ps1") { Say "  $l" } }      # last, so that its question does not come up in the middle of the setup
    Set-State Stage ($stage + 1); Set-State Tries 0; Say "stage $stage done, restarting"; Write-VolumeCache $env:SystemDrive[0]; shutdown.exe /r /t 5 /c 'Poco F6 setup: next step after this restart'; exit 0
}
Start-Sleep 60      # Wi-Fi, sound and sensors come up after the sign-in
foreach ($l in powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\check.ps1") { Say "  $l" }
$p = [IO.File]::ReadAllText("$PSScriptRoot\packages.json") | ConvertFrom-Json; Set-ItemProperty $key Project "$($p.project)" -Type String; Set-State Boot $p.boot.version      # the PC's "Update" tab asks for both
Say 'finished'; Set-State Tries 0; Unregister-ScheduledTask $task, $window -Confirm:$false; Write-VolumeCache $env:SystemDrive[0]
