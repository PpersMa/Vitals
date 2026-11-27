@echo off
chcp 65001 >nul
cd /d "%~dp0"
set "SCRIPT=%~dp0etw_collector.py"
echo Requesting administrator privileges for ETW per-process traffic monitoring...
powershell -NoProfile -Command "$a='%SCRIPT%'; Start-Process -FilePath 'C:\Python313\pythonw.exe' -ArgumentList ('\"' + $a + '\"') -WorkingDirectory '%~dp0' -Verb RunAs"
echo.
echo If UAC prompt appeared, click Yes. You can close this window afterwards.
pause
