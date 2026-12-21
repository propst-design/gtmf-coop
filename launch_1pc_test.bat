@echo off
setlocal
cd /d "%~dp0.."

if not exist dinput8.dll (
    echo [ERROR] dinput8.dll not found in game root! Run gtmf_coop\build.bat first.
    pause
    exit /b 1
)

echo =============================================================
echo   Graviteam Tactics: Mius-Front -- 1-PC Dual-Instance Co-op
echo =============================================================
echo   [1] Campaign / Quick Battle Menu (Host picks battle, Client auto-joins)
echo   [2] Instant Side-by-Side Battle (loads current tacgame_image.cfgpack)
echo =============================================================
set /p MODE="Choose [1 or 2, default 1]: "
if "%MODE%"=="" set MODE=1

echo Starting Host Bridge (slot 0, port 27055)...
start "GTMF Co-op HOST Bridge" gtmf_coop_bridge.exe --host --port 27055 --slot 0 --name Host --delay 2 --winpos 0,0,960,540
timeout /t 1 /nobreak >nul

echo Starting Client Bridge (slot 1 -> 127.0.0.1:27055)...
start "GTMF Co-op CLIENT Bridge" gtmf_coop_bridge.exe --join 127.0.0.1 --port 27055 --slot 1 --name Client --delay 2 --winpos 960,0,960,540
timeout /t 1 /nobreak >nul

set SteamAppId=312980
if "%MODE%"=="2" (
    echo Launching Host Tactical Battle (left window)...
    start "" /B cmd /c "set GTMF_COOP_SLOT=0&& set GTMF_COOP_WINPOS=0,0,960,540&& starter_x64.exe root\programs\tacgame.progpack"
    timeout /t 1 /nobreak >nul
    echo Launching Client Tactical Battle (right window)...
    start "" /B cmd /c "set GTMF_COOP_SLOT=1&& set GTMF_COOP_WINPOS=960,0,960,540&& starter_x64.exe root\programs\tacgame.progpack"
) else (
    echo Launching Host Menu/Campaign (left window)...
    echo Pick any Quick Battle or Campaign battle on Host -- Client will auto-join!
    start "" /B cmd /c "set GTMF_COOP_SLOT=0&& set GTMF_COOP_WINPOS=0,0,960,540&& starter_x64.exe root\programs\opgame.progpack"
)

echo.
echo Hotkeys: F8 = Deploy Ready | F9 = Toggle HUD | F10 = Co-op Pause | Ctrl+F10 = Co-op Speed
echo Close both Bridge windows when finished playing.
pause
