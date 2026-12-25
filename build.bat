@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [ERROR] Could not initialize VS 2019 x64 Build Tools!
    exit /b 1
)

if not exist build mkdir build

echo [0/2] Building and running desync diagnostics test...
cl /nologo /std:c++17 /O2 /MD /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /Fo:build\ /Fe:build\diag_test.exe tests\diag_test.cpp
if errorlevel 1 exit /b 1
build\diag_test.exe
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /MD /EHsc /W3 /Fo:build\ /Fe:build\approx_test.exe tests\approx_test.cpp
if errorlevel 1 exit /b 1
build\approx_test.exe
if errorlevel 1 exit /b 1

cl /nologo /std:c++17 /O2 /MD /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /Fo:build\ /Fe:build\mod_content_test.exe tests\mod_content_test.cpp
if errorlevel 1 exit /b 1
build\mod_content_test.exe
if errorlevel 1 exit /b 1

echo [1/2] Compiling dinput8.dll (GTMF Co-op Mod)...
cl /nologo /std:c++17 /O2 /MD /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /LD ^
   /Fo:build\ /Fe:build\dinput8.dll ^
   src\common\log.cpp ^
   src\common\hook.cpp ^
   src\mod\dinput8_proxy.cpp ^
   src\mod\ipc_client.cpp ^
   src\mod\lockstep.cpp ^
   src\mod\plugin_host.cpp ^
   src\mod\diag_capture.cpp ^
   src\mod\place_sync.cpp ^
   src\mod\local_rng.cpp ^
   src\mod\smooth_units.cpp ^
   src\mod\clean_memory.cpp ^
   src\mod\tree_order.cpp ^
   src\mod\smoke_sync.cpp ^
   src\mod\shared_camera.cpp src\mod\aircraft_order.cpp src\mod\track_belt.cpp ^
   src\mod\approx_math.cpp ^
   src\mod\engine_hooks.cpp ^
   src\mod\overlay.cpp ^
   src\mod\dllmain.cpp ^
   /link /DEF:src\mod\dinput8.def user32.lib gdi32.lib d3d11.lib dxgi.lib d3dcompiler.lib
if errorlevel 1 exit /b 1

echo [2/2] Compiling gtmf_coop_bridge.exe (Host/Client WAN/LAN Broker)...
cl /nologo /std:c++17 /O2 /MD /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS ^
   /Fo:build\ /Fe:build\gtmf_coop_bridge.exe ^
   src\common\log.cpp ^
   src\bridge\main.cpp ^
   /link ws2_32.lib
if errorlevel 1 exit /b 1

copy /Y build\dinput8.dll ..\dinput8.dll >nul
copy /Y build\gtmf_coop_bridge.exe ..\gtmf_coop_bridge.exe >nul
if not exist ..\gtmf_coop.ini copy /Y gtmf_coop.ini ..\gtmf_coop.ini >nul
echo [OK] Built and deployed dinput8.dll + gtmf_coop_bridge.exe to game root!
