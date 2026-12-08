@echo off
setlocal
rem NOTE: if the toolchain path contains a space (E:\Min GW), windres passes the
rem path to gcc unquoted and it gets split -> "no resources" + errorlevel=9009.
rem Use the no-space copy at C:\mw when it exists.
set "MINGW=E:\Min GW\mingw64\bin"
rem gcc must come from the full toolchain: C:\mw has no headers.
set "GCC=%MINGW%\gcc.exe"
set "WINDRES=%MINGW%\windres.exe" & if exist "C:\mw\bin\windres.exe" set "WINDRES=C:\mw\bin\windres.exe"
set "ROOT=%~dp0"
set "SRC=%ROOT%src"
set "INC=%ROOT%include"
set "RES=%ROOT%res"
set "OUT=%ROOT%dist\PulseBar.exe"

if not exist "%ROOT%dist" mkdir "%ROOT%dist"

if not exist "%GCC%" (
  echo [BUILD] FAIL: gcc not found: %GCC%
  exit /b 2
)

rem 应用图标 + 版本信息：windres 需把 app.ico 作为相对资源，先切到 res 目录
pushd "%RES%"
"%WINDRES%" -i pulsebar.rc -o pulsebar.res --input-format=rc --output-format=coff
if errorlevel 1 (
  popd
  echo [BUILD] FAIL: windres errorlevel=%errorlevel%
  exit /b 2
)
popd

"%GCC%" -std=c11 -Os -Wall -Wextra -DUNICODE -D_UNICODE -I"%INC%" ^
  -ffunction-sections -fdata-sections -mwindows -municode ^
  "%SRC%\main.c" "%SRC%\util.c" "%SRC%\jsonlite.c" "%SRC%\cfg.c" ^
  "%SRC%\bar.c" "%SRC%\tray.c" "%SRC%\wndproc.c" "%SRC%\detail.c" ^
  "%SRC%\netmon.c" "%SRC%\state.c" "%SRC%\sensor.c" "%SRC%\proc.c" "%SRC%\table.c" "%SRC%\etw.c" "%SRC%\settings.c" "%SRC%\fwrule.c" "%SRC%\seltext.c" ^
  "%RES%\pulsebar.res" ^
  -o "%OUT%" ^
  -Wl,--gc-sections -Wl,--subsystem,windows -static-libgcc -static ^
  -luser32 -lgdi32 -lshell32 -lmsimg32 -luxtheme -ladvapi32 ^
  -liphlpapi -lws2_32 -lcomdlg32 -lpsapi -ltdh -lpdh -lole32 -loleaut32 -lwbemuuid -lcomctl32 -luuid

if errorlevel 1 (
  echo [BUILD] FAIL: gcc errorlevel=%errorlevel%
  exit /b 1
)

rem M5: the ETW collector is a separate elevated exe, linked on its own
"%GCC%" -std=c11 -Os -Wall -Wextra -DUNICODE -D_UNICODE -mwindows -municode ^
  "%SRC%\etw_collector.c" -o "%ROOT%dist\PulseBarEtw.exe" ^
  -Wl,--subsystem,windows -static-libgcc -static -ladvapi32 -lshell32 -lpsapi -liphlpapi -lws2_32

if errorlevel 1 (
  echo [BUILD] FAIL: etw_collector errorlevel=%errorlevel%
  exit /b 1
)

echo [BUILD] OK: %OUT%
"%GCC%" -print-file-name=objdump.exe >nul 2>&1
exit /b 0
