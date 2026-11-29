@echo off
rem ================================================================
rem Nexus Android Emulator v3.4 - one-click antivirus fix
rem ================================================================
rem 1. asks for UAC (self-elevates)
rem 2. adds Windows Defender exclusions for this folder + our exes
rem    + vmwp.exe (Hyper-V's worker, sometimes flagged too)
rem 3. shows recent detections so you can restore deleted files
rem 4. offers to open the GUI right away
rem Plain goto-flow: no parenthesized blocks.
setlocal
title Nexus Android Emulator - Fix Defender
set "HERE=%~dp0"

rem --- 1. self-elevate ---------------------------------------------
net session >nul 2>&1
if errorlevel 1 goto :elevate
goto :elevated

:elevate
echo Can quyen Admin - se hoi UAC, bam YES.
powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
exit /b

:elevated
echo [1/3] Them Defender exclusion cho thu muc: %HERE%
powershell -NoProfile -Command "Add-MpPreference -ExclusionPath '%HERE:~0,-1%'" 2>nul
powershell -NoProfile -Command "Add-MpPreference -ExclusionProcess 'NexusAndroid.exe'" 2>nul
powershell -NoProfile -Command "Add-MpPreference -ExclusionProcess 'nexus.exe'" 2>nul
powershell -NoProfile -Command "Add-MpPreference -ExclusionProcess 'vmwp.exe'" 2>nul
if exist "%HERE%.unblocked" del "%HERE%.unblocked" >nul 2>&1

echo [2/3] Cac phat hien gan day cua Defender:
powershell -NoProfile -Command "Get-MpThreatDetection | Select-Object -First 5 InitialDetectionTime,Resources | Format-List" 2>nul

echo [3/3] Xong.
echo.
echo Neu file exe da bi XOA: Windows Security - Virus and threat protection
echo   - Protection history - chon muc Nexus - Allow / Restore.
echo Neu exe da bi XOA vinh vien: tai lai ban zip, giai nen vao thu muc
echo   NAY (da duoc exclusion), roi chay Fix-Defender.bat 1 lan nua.
echo.
choice /C YN /M "Mo giao dien Nexus bay gio [Y/N]"
if errorlevel 2 exit /b 0
if not exist "%HERE%NexusAndroid.exe" goto :stillmissing
set "NEXUS_PORTABLE=1"
start "" "%HERE%NexusAndroid.exe" --gui
exit /b 0

:stillmissing
echo [LOI] Van thieu NexusAndroid.exe - xem huong o tren.
pause
exit /b 1
