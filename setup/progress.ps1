# Runs on the phone, in a window: shows what the setup (phone_setup.ps1) is doing. Changes nothing; closing it does not stop the setup.
$log = Join-Path (Split-Path $PSScriptRoot) 'setup.log'; $Host.UI.RawUI.WindowTitle = 'Poco F6 setup'
$names = @{ 1 = 'power driver'; 2 = 'drivers'; 3 = 'graphics and video'; 4 = 'check' }
Write-Host "`n  Poco F6: setting up. This takes about 10 minutes." -ForegroundColor Cyan
Write-Host "  The phone restarts by itself several times. Please leave it on and keep it charging.`n" -ForegroundColor Cyan
Get-Content $log -Wait -Encoding UTF8 | ForEach-Object {
    $t = $_ -replace '^\S+ ', ''
    if ($t -match '^stage (\d)(, try|:)') { Write-Host "`n  Step $($Matches[1]) of 4: $($names[[int]$Matches[1]])" -ForegroundColor Yellow }
    elseif ($t -match 'FAILED|MISSING|WRONG|STOPPED') { Write-Host "  $t" -ForegroundColor Red }
    elseif ($t -match ': ok|^\s+ok|EVERYTHING RIGHT') { Write-Host "  $t" -ForegroundColor Green }
    elseif ($t -notmatch '\.\.\.$') { Write-Host "  $t" }
    if ($t -match '^STOPPED') { Write-Host "`n  The setup gave up. The reason is in $log" -ForegroundColor Red; Read-Host '  Press Enter to close'; exit }
    if ($t -eq 'finished') { Write-Host "`n  DONE. You can use the phone now. Please set a password for the account." -ForegroundColor Cyan; Read-Host '  Press Enter to close'; exit }
}
