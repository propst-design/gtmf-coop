@echo off
setlocal
cd /d "%~dp0.."

if not exist dinput8.dll (
    echo [ERROR] dinput8.dll not found in game root! Run gtmf_coop\build.bat first.
    pause
    exit /b 1
)

set DEFAULT_IP=127.0.0.1
if exist gtmf_coop.ini (
    for /f "tokens=1,2 delims==" %%a in (gtmf_coop.ini) do (
        if /i "%%a"=="host_ip" set DEFAULT_IP=%%b
    )
)

echo =============================================================
echo   Graviteam Tactics: Mius-Front -- CO-OP CLIENT (LAN / WAN)
echo =============================================================
set /p HOST_IP="Host IP address [default %DEFAULT_IP%]: "
if "%HOST_IP%"=="" set HOST_IP=%DEFAULT_IP%
set /p DELAY="Lockstep delay turns [2=LAN, 4=WAN (default 4)]: "
if "%DELAY%"=="" set DELAY=4
set /p NAME="Your player name [default Client]: "
if "%NAME%"=="" set NAME=Client

echo.
echo Connecting to Host %HOST_IP%:27055 (delay=%DELAY%)...
echo Leave this window open -- Graviteam Tactics will launch automatically
echo as soon as the Host starts a Quick Battle or Campaign battle!
echo.
echo Hotkeys: F8 = Deploy Ready ^| F9 = Toggle HUD ^| F10 = Co-op Pause ^| Ctrl+F10 = Co-op Speed
echo.
gtmf_coop_bridge.exe --join %HOST_IP% --port 27055 --slot 0 --name "%NAME%" --delay %DELAY%
pause
