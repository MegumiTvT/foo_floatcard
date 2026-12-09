@echo off
rem Build foo_floatcard.dll (x64) with the MSVC toolchain available on this machine.
setlocal
set ROOT=%~dp0..
set SDK=%ROOT%\refs\sdk\sdk
set OUT=%ROOT%\build\out
set SRC=%ROOT%\src

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 ( echo [build] vcvars64 failed & exit /b 1 )

if not exist "%OUT%" mkdir "%OUT%"

cl /nologo /LD /O2 /MD /EHsc /std:c++20 /utf-8 /W3 /DNDEBUG /DUNICODE /D_UNICODE ^
  /I"%SDK%\foobar2000" /I"%SDK%" /I"%SRC%" ^
  "%SRC%\main.cpp" "%SRC%\card_core.cpp" "%SRC%\fc_log.cpp" "%SRC%\playback_bridge.cpp" "%SRC%\cover.cpp" "%SRC%\lyrics.cpp" "%SRC%\prefs.cpp" "%SRC%\render.cpp" "%SRC%\neo_lyric_bridge.cpp" "%SRC%\output_switch.cpp" ^
  /Fo"%OUT%\\" /Fe:"%OUT%\foo_floatcard.dll" ^
  /link /SUBSYSTEM:WINDOWS /INCREMENTAL:NO ^
  "%ROOT%\build\lib\pfc.lib" ^
  "%ROOT%\build\lib\foobar2000_SDK.lib" ^
  "%ROOT%\build\lib\foobar2000_component_client.lib" ^
  "%SDK%\foobar2000\shared\shared-x64.lib" ^
  user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib comctl32.lib shlwapi.lib uuid.lib ^
  dwmapi.lib d2d1.lib dwrite.lib d3d11.lib dxgi.lib dcomp.lib windowscodecs.lib

if errorlevel 1 ( echo [build] FAILED & exit /b 1 )
echo [build] OK: %OUT%\foo_floatcard.dll
exit /b 0
