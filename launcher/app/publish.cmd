@echo off
rem Builds "Atlas Recomp.exe" (the launcher window) into the repository root: one file, no .NET install needed to run it.
rem "publish.cmd linux" builds the Linux one instead ("Atlas Recomp", into publish-linux; tools/dev/pack.py --linux).
rem Needs the .NET 10 SDK. Only the launcher's own code is in it; the game is never part of it.
cd /d "%~dp0"
if /i "%~1"=="linux" goto linux
dotnet publish AtlasRecomp.csproj -nologo -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true ^
  -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none -o publish || exit /b 1
copy /y "publish\Atlas Recomp.exe" "..\..\Atlas Recomp.exe" >nul || exit /b 1
echo Atlas Recomp.exe is ready in the repository root.
exit /b 0
:linux
dotnet publish AtlasRecomp.csproj -nologo -c Release -r linux-x64 --self-contained true -p:PublishSingleFile=true ^
  -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none -o publish-linux || exit /b 1
echo "Atlas Recomp" for Linux is ready in launcher\app\publish-linux.
