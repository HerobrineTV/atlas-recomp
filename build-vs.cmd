@echo off
rem Builds the game from your own decrypted game files. Your paths go in local.cmd (not versioned; copy local.example.cmd).
cd /d "%~dp0"
if exist "%~dp0local.cmd" call "%~dp0local.cmd"
if not defined SMO_GAME_FILES (echo Set SMO_GAME_FILES ^(the folder with your decrypted ExeFS and RomFS^) in local.cmd - see local.example.cmd & exit /b 1)
if defined VULKAN_SDK set "PATH=%VULKAN_SDK%\Bin;%PATH%"
call "%~dp0scripts\xwin_env.cmd" || call "%VSVARS%" >nul || exit /b 1
.venv\Scripts\python -u scripts\setup.py --decrypted "%SMO_GAME_FILES%" %*
