@echo off
cd /d "%~dp0"
if exist ..\dinput8.dll del /F /Q ..\dinput8.dll
if exist ..\gtmf_coop_bridge.exe del /F /Q ..\gtmf_coop_bridge.exe
if exist ..\data\common\shared\config\tacgame_image.cfgpack.sp_backup (
    move /Y ..\data\common\shared\config\tacgame_image.cfgpack.sp_backup ..\data\common\shared\config\tacgame_image.cfgpack >nul
)
echo [OK] GTMF Co-op Mod uninstalled. Vanilla game files are untouched.
