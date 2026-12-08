@echo off
chcp 65001 >nul
cd /d "%~dp0"
set "PYW=C:\Python313\pythonw.exe"
if not exist "%PYW%" (
    set "PYW=pyw -3.13"
)
start "" %PYW% "%~dp0netspeed_lite.py"
