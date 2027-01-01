# Runs on the phone, in a window: shows what the setup (phone_setup.ps1) or, with -Update, the update (update.ps1) is doing. Changes nothing; closing it does not stop anything.
param([switch]$Update)
$log = Join-Path (Split-Path $PSScriptRoot) $(if ($Update) { 'update.log' } else { 'setup.log' }); $Host.UI.RawUI.WindowTitle = $(if ($Update) { 'Poco F6 update' } else { 'Poco F6 setup' })
$names = @{ 1 = 'power driver'; 2 = 'drivers'; 3 = 'graphics and video'; 4 = 'check' }
if ($Update) { Write-Host "`n  Poco F6: checking the phone after the update. This takes about two minutes.`n" -ForegroundColor Cyan }
else { Write-Host "`n  Poco F6: setting up. This takes about 10 minutes." -ForegroundColor Cyan; Write-Host "  The phone restarts by itself several times. Please leave it on and keep it charging.`n" -ForegroundColor Cyan }
Get-Content $log -Wait -Encoding UTF8 | ForEach-Object {
    $t = $_ -replace '^\S+ ', ''
    if ($t -match '^stage (\d)(, try|:)') { Write-Host "`n  Step $($Matches[1]) of 4: $($names[[int]$Matches[1]])" -ForegroundColor Yellow }
    elseif ($t -match 'FAILED|MISSING|WRONG|STOPPED') { Write-Host "  $t" -ForegroundColor Red }
    elseif ($t -match ': ok|^\s+ok|EVERYTHING RIGHT') { Write-Host "  $t" -ForegroundColor Green }
    elseif ($t -notmatch '\.\.\.$') { Write-Host "  $t" }
    if ($t -match '^STOPPED') { Write-Host "`n  It gave up. The reason is in $log" -ForegroundColor Red; Read-Host '  Press Enter to close'; exit }
    if ($t -eq 'finished') { Write-Host "`n  DONE. You can use the phone now.$(if (-not $Update) { ' Please set a password for the account.' })" -ForegroundColor Cyan; Read-Host '  Press Enter to close'; exit }
}
