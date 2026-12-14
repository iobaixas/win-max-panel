@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
rc /nologo /fo build\app.res res\app.rc || exit /b 1
cl /nologo /utf-8 /std:c++17 /O2 /EHsc /W3 /MT /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN ^
   src\common.cpp src\pawnio.cpp src\hw.cpp src\config.cpp src\lid.cpp src\kbfilter.cpp src\controller.cpp src\sysctl.cpp src\gamepad.cpp src\main.cpp ^
   build\app.res /Fo:build\ /Fe:build\WinMaxPanel.exe ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO ^
   user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib powrprof.lib setupapi.lib ^
   cfgmgr32.lib xinput.lib wbemuuid.lib d2d1.lib dwrite.lib windowscodecs.lib || exit /b 1
echo Built build\WinMaxPanel.exe
rem Preview build (UI only, no admin) for layout checks
rc /nologo /fo build\preview.res res\preview.rc || exit /b 1
link /nologo /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:build\WinMaxPanel-preview.exe build\common.obj build\pawnio.obj build\hw.obj build\config.obj build\lid.obj build\kbfilter.obj build\controller.obj build\sysctl.obj build\gamepad.obj build\main.obj build\preview.res ^
   user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib powrprof.lib setupapi.lib cfgmgr32.lib xinput.lib wbemuuid.lib d2d1.lib dwrite.lib windowscodecs.lib || exit /b 1
