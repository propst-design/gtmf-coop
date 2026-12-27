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
echo   [1] Campaign / Quick Battle Menu (side-by-side auto-sized windows)
echo   [2] Instant Side-by-Side Battle  (loads current tacgame_image.cfgpack)
echo   [3] Fullscreen Alt-Tab Battle    (full native monitor res, Alt-Tab)
echo =============================================================
set /p MODE="Choose [1, 2, or 3, default 1]: "
if "%MODE%"=="" set MODE=1
if "%MODE%"=="1" goto :mode1
if "%MODE%"=="2" goto :mode2
if "%MODE%"=="3" goto :mode3
goto :mode1

:mode1
echo Starting Host Bridge (slot 0, port 27055, left half)...
start /min "GTMF Co-op HOST Bridge" gtmf_coop_bridge.exe --host --port 27055 --slot 0 --name Host --delay 2 --winpos left
timeout /t 1 /nobreak >nul
echo Starting Client Bridge (slot 1 -^> 127.0.0.1:27055, right half)...
start /min "GTMF Co-op CLIENT Bridge" gtmf_coop_bridge.exe --join 127.0.0.1 --port 27055 --slot 1 --name Client --delay 2 --winpos right
timeout /t 2 /nobreak >nul
echo Launching Host Menu/Campaign...
echo Pick any WW2 or DLC Quick Battle / Campaign battle on Host -- Client will auto-join!
set SteamAppId=312980
set GTMF_COOP_SLOT=0
set GTMF_COOP_WINPOS=left
start "" starter_x64.exe
goto :done

:mode2
echo Starting Host Bridge (slot 0, port 27055, left half)...
start /min "GTMF Co-op HOST Bridge" gtmf_coop_bridge.exe --host --port 27055 --slot 0 --name Host --delay 2 --winpos left
timeout /t 1 /nobreak >nul
echo Starting Client Bridge (slot 1 -^> 127.0.0.1:27055, right half)...
start /min "GTMF Co-op CLIENT Bridge" gtmf_coop_bridge.exe --join 127.0.0.1 --port 27055 --slot 1 --name Client --delay 2 --winpos right
timeout /t 2 /nobreak >nul
set SteamAppId=312980
echo Launching Host Tactical Battle (left window)...
set GTMF_COOP_SLOT=0
set GTMF_COOP_WINPOS=left
start "" starter_x64.exe root\programs\tacgame.progpack,data\common\shared\config\tacgame_image.cfgpack,track_rec=1
timeout /t 2 /nobreak >nul
echo Launching Client Tactical Battle (right window)...
set GTMF_COOP_SLOT=1
set GTMF_COOP_WINPOS=right
start "" starter_x64.exe root\programs\tacgame.progpack,data\common\shared\config\tacgame_image.cfgpack,track_rec=1
goto :done

:mode3
echo Starting Host Bridge (slot 0, port 27055, fullscreen)...
start /min "GTMF Co-op HOST Bridge" gtmf_coop_bridge.exe --host --port 27055 --slot 0 --name Host --delay 2
timeout /t 1 /nobreak >nul
echo Starting Client Bridge (slot 1 -^> 127.0.0.1:27055, fullscreen)...
start /min "GTMF Co-op CLIENT Bridge" gtmf_coop_bridge.exe --join 127.0.0.1 --port 27055 --slot 1 --name Client --delay 2
timeout /t 2 /nobreak >nul
set SteamAppId=312980
set GTMF_COOP_WINPOS=
echo Launching Host Tactical Battle (fullscreen)...
set GTMF_COOP_SLOT=0
start "" starter_x64.exe root\programs\tacgame.progpack,data\common\shared\config\tacgame_image.cfgpack,track_rec=1
timeout /t 2 /nobreak >nul
echo Launching Client Tactical Battle (fullscreen)...
set GTMF_COOP_SLOT=1
start "" starter_x64.exe root\programs\tacgame.progpack,data\common\shared\config\tacgame_image.cfgpack,track_rec=1
goto :done

:done
echo.
echo Hotkeys: F8 = Deploy Ready ^| F9 = Toggle HUD ^| F10 = Co-op Pause ^| Ctrl+F10 = Co-op Speed
echo          Alt+LMB/RMB/MMB = Tactical Pings ^| Alt+T = Claim Platoon
echo Close both Bridge windows when finished playing.
pause
