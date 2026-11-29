@echo off
rem ================================================================
rem Nexus Android Emulator v3.4 - GUI launcher (fast + detached)
rem ================================================================
rem v3.4 redesign - fixes "the bat looks dead / closing it kills the
rem GUI". Written as plain goto-flow (no parenthesized blocks) so it
rem parses identically on every cmd.exe and even weak clones:
rem   - the GUI runs DETACHED: closing this console never kills it
rem   - the one-time unblock touches ONLY the two exes (fast), then a
rem     marker file skips PowerShell forever
rem   - the GUI process is VERIFIED 5 s after launch; if it died (the
rem     classic antivirus kill) you get the reason + the log on screen
rem   - every step is appended to logs\launcher.log
setlocal
title Nexus Android Emulator - Launcher
set "HERE=%~dp0"
set "EXE=%HERE%NexusAndroid.exe"
set "LOGDIR=%HERE%logs"
set "LOG=%LOGDIR%\launcher.log"

if not exist "%LOGDIR%" mkdir "%LOGDIR%" >nul 2>&1
>>"%LOG%" echo [%DATE% %TIME%] launcher v3.4 start

rem --- 1. the exe must exist ---------------------------------------
if not exist "%EXE%" goto :noexe

rem --- 2. one-time unblock (downloaded files carry the "blocked"
rem mark; SmartScreen can silently kill them). First run only.
if exist "%HERE%.unblocked" goto :unblocked
>>"%LOG%" echo unblock: first run - clearing Mark-of-the-Web
powershell -NoProfile -ExecutionPolicy Bypass -Command "try{Unblock-File -LiteralPath '%EXE%','%HERE%nexus.exe' -ErrorAction SilentlyContinue}catch{}" >nul 2>&1
type nul > "%HERE%.unblocked"
>>"%LOG%" echo unblock: done
:unblocked

rem --- 3. launch DETACHED: closing this window NEVER kills the GUI --
set "NEXUS_PORTABLE=1"
>>"%LOG%" echo launch: NexusAndroid.exe --gui (detached)
start "" "%EXE%" --gui

rem --- 4. verify the GUI is actually alive after 5 s ----------------
rem (skipped when tasklist is unavailable, e.g. minimal systems)
timeout /t 5 /nobreak >nul
where tasklist >nul 2>&1
if errorlevel 1 goto :launched
tasklist /FI "IMAGENAME eq NexusAndroid.exe" 2>nul | find /I "NexusAndroid.exe" >nul
if errorlevel 1 goto :dead
goto :launched

:noexe
echo [LOI] Khong tim thay: %EXE%
echo [EN ] Missing file : %EXE%
echo.
echo Nguyen nhan pho bien: Windows Defender da XOA file exe
echo (file khong ky digital signature bi AI danh la virus gia).
echo Chay "Fix-Defender.bat" trong thu muc nay de tu dong sua.
echo.
>>"%LOG%" echo [FATAL] NexusAndroid.exe missing - antivirus quarantine?
start "" notepad "%LOG%"
pause
exit /b 1

:dead
echo [LOI] NexusAndroid.exe khong con chay sau khi khoi dong.
echo Nguyen nhan pho bien nhat: Windows Defender da chan/xoa file.
echo.
echo Cach sua nhanh: chay "Fix-Defender.bat" trong thu muc nay.
echo Cach sua tay: Windows Security - Protection history - Allow.
echo.
>>"%LOG%" echo [ERROR] process not alive 5 s after launch - AV kill?
start "" notepad "%LOG%"
pause
exit /b 1

:launched
echo Da mo giao dien Nexus Android Emulator.
echo (Cua so nay tu dong tat. Dong no KHONG lam tat GUI.)
timeout /t 2 /nobreak >nul
endlocal
exit /b 0
