@echo off
rem Opens the Atlas Recomp launcher (Atlas Recomp.exe: mods, save editor, settings). Requires your own copy of the game.
cd /d "%~dp0"
if exist "Atlas Recomp.exe" (
    start "" "Atlas Recomp.exe"
) else (
    echo Atlas Recomp.exe is missing. Build it with launcher\app\publish.cmd ^(needs the .NET 10 SDK^).
    pause
)
