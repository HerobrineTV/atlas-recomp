#!/bin/sh
# Builds "Atlas Recomp" (the launcher window, Linux) into the repository root: one file, no .NET install needed to run it.
# Needs the .NET 10 SDK. Only the launcher's own code is in it; the game is never part of it.
cd "$(dirname "$0")" || exit 1
dotnet publish AtlasRecomp.csproj -nologo -c Release -r linux-x64 --self-contained true -p:PublishSingleFile=true \
  -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none -o publish-linux || exit 1
cp -f "publish-linux/Atlas Recomp" "../../Atlas Recomp" && chmod +x "../../Atlas Recomp" || exit 1
echo '"Atlas Recomp" is ready in the repository root.'
