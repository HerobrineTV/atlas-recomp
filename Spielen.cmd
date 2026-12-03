@echo off
cd /d "%~dp0"
if exist "%~dp0local.cmd" call "%~dp0local.cmd"
.venv\Scripts\python scripts\run.py play --exe smo_native.exe --seconds 0
