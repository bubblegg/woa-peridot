@echo off
rem Opens the installer window
if exist "%~dp0installer\window.ps1" goto go
echo.
echo   Please unpack the whole ZIP file first: right-click it, "Extract All".
echo   Then open Install.cmd in the folder that you got.
echo.
pause
exit /b 1
:go
start "" powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -WindowStyle Hidden -File "%~dp0installer\window.ps1" %*
