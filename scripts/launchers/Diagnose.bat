@echo off
rem ================================================================
rem Nexus Android Emulator v3.4 - one-click diagnostics
rem ================================================================
rem Checks files, the exe, PowerShell and Windows Defender, then
rem writes everything to logs\diagnose.txt and opens it in Notepad.
rem Plain goto-flow + per-line redirection: no grouped () blocks.
setlocal EnableDelayedExpansion
title Nexus Android Emulator - Diagnose
set "HERE=%~dp0"
set "LOG=%HERE%logs\diagnose.txt"
if not exist "%HERE%logs" mkdir "%HERE%logs"
set "NEX=%HERE%nexus.exe"
set "GUI=%HERE%NexusAndroid.exe"

> "%LOG%" echo ==============================================================
>>"%LOG%" echo  Nexus Android Emulator v3.4 - Diagnose
>>"%LOG%" echo  %DATE% %TIME%
>>"%LOG%" echo ==============================================================
>>"%LOG%" echo.
>>"%LOG%" echo --- [1] Files ------------------------------------------------
if exist "%GUI%" >>"%LOG%" echo   NexusAndroid.exe : OK
if not exist "%GUI%" >>"%LOG%" echo   NexusAndroid.exe : MISSING  - quarantined by antivirus?
if exist "%NEX%" >>"%LOG%" echo   nexus.exe        : OK
if not exist "%NEX%" >>"%LOG%" echo   nexus.exe        : MISSING
if exist "%HERE%images" >>"%LOG%" echo   images folder    : OK
if not exist "%HERE%images" >>"%LOG%" echo   images folder    : missing
>>"%LOG%" echo.
>>"%LOG%" echo --- [2] Version probe ----------------------------------------
>>"%LOG%" echo  running: NexusAndroid.exe --version
>>"%LOG%" 2>&1 "%GUI%" --version
>>"%LOG%" echo   exit code: !ERRORLEVEL!
>>"%LOG%" echo.
>>"%LOG%" echo --- [3] PowerShell -------------------------------------------
>>"%LOG%" 2>&1 powershell -NoProfile -Command "Write-Output ('ps-ok ' + $PSVersionTable.PSVersion)"
>>"%LOG%" echo.
>>"%LOG%" echo --- [4] Windows Defender -------------------------------------
>>"%LOG%" 2>&1 powershell -NoProfile -Command "Get-MpComputerStatus | Select-Object RealTimeProtectionEnabled,AntivirusEnabled | Format-List"
>>"%LOG%" echo --- [5] Recent Defender detections ---------------------------
>>"%LOG%" 2>&1 powershell -NoProfile -Command "Get-MpThreatDetection | Select-Object -First 5 InitialDetectionTime,Resources | Format-List"
>>"%LOG%" echo.
>>"%LOG%" echo --- [6] Hyper-V environment ----------------------------------
>>"%LOG%" 2>&1 "%NEX%" hyperv status
>>"%LOG%" echo.
>>"%LOG%" echo --- done ------------------------------------------------------

type "%LOG%"
echo.
echo Da ghi vao: %LOG%
start "" notepad "%LOG%"
pause
