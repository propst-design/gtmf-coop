@echo off
setlocal
cd /d "%~dp0.."

if not exist dinput8.dll (
    echo [ERROR] dinput8.dll not found in game root! Run gtmf_coop\build.bat first.
    pause
    exit /b 1
)

set PORT=27055
set DELAY=4
set NAME=Host
echo =============================================================
echo   Graviteam Tactics: Mius-Front -- CO-OP HOST (LAN / WAN)
echo =============================================================
echo   Forward TCP port %PORT% (or use ZeroTier / Radmin VPN / Tailscale)
echo   and give your IP to your Co-op partner.
echo =============================================================
set /p INPUT_DELAY="Lockstep delay turns [2=LAN, 4=WAN (default 4)]: "
if not "%INPUT_DELAY%"=="" set DELAY=%INPUT_DELAY%
set /p INPUT_NAME="Your player name [default Host]: "
if not "%INPUT_NAME%"=="" set NAME=%INPUT_NAME%

echo Starting Host Co-op Bridge on TCP port %PORT% (delay=%DELAY%)...
start "GTMF Co-op HOST Bridge" gtmf_coop_bridge.exe --host --port %PORT% --slot 0 --name "%NAME%" --delay %DELAY%
timeout /t 1 /nobreak >nul

echo Launching Graviteam Tactics: Mius-Front...
set SteamAppId=312980
set GTMF_COOP_SLOT=0
start "" starter_x64.exe root\programs\opgame.progpack

echo.
echo Wait for your partner's Bridge to connect, then start any Quick Battle or Campaign battle.
echo Your partner will automatically receive the battle and join in lockstep!
echo Hotkeys: F8 = Deploy Ready | F9 = Toggle HUD | F10 = Co-op Pause | Ctrl+F10 = Co-op Speed
pause
