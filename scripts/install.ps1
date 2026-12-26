# Atlas Recomp: installs the tools the build needs, then opens the launcher (Installieren.cmd / Install.cmd start it).
# Everything comes from its official source: Python, the Vulkan SDK and the Visual Studio 2019 Build Tools through
# winget, LLVM 9 from releases.llvm.org (the 9.0.0 Windows installer is not on GitHub), SDL3 from libsdl's GitHub release, the WebView2 SDK from NuGet.
# Each download is checked against its known SHA-256. What is already installed is skipped, so it can run again.
# Nothing of the game comes with this project: in the launcher you choose the folder with your own game files.
param([switch]$NoLaunch)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo
$deps = Join-Path $repo 'deps'
New-Item -ItemType Directory -Force $deps | Out-Null
$log = Join-Path $repo 'install.log'
"Atlas Recomp install $(Get-Date -Format s)" | Out-File $log -Encoding utf8

function Say($t) { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan; "== $t" | Out-File $log -Append -Encoding utf8 }
function Note($t) { Write-Host "  $t"; "   $t" | Out-File $log -Append -Encoding utf8 }
function Fail($t) {
    Write-Host ''; Write-Host "FEHLER / ERROR: $t" -ForegroundColor Red; "ERROR: $t" | Out-File $log -Append -Encoding utf8
    Write-Host "  Details: $log"
    Read-Host 'Enter zum Beenden / Enter to close'; exit 1
}
# Any other error (a broken download, a declined admin prompt, ...) would otherwise close the window without a word.
trap { Fail ("$($_.Exception.Message) [" + $_.InvocationInfo.PositionMessage.Split([char]10)[0].Trim() + ']') }
# Named Install-WithWinget, not "Winget": PowerShell names ignore case, so "& winget" inside a function called
# Winget would call the function itself again and again instead of winget.exe.
function Install-WithWinget($id, $extra) {
    $wg = Get-Command 'winget.exe' -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    # A PATH inherited with an unexpanded %USERPROFILE%\...\WindowsApps entry hides winget: look where the App Installer puts it.
    if (-not $wg) { $wg = Get-Command "$env:LOCALAPPDATA\Microsoft\WindowsApps\winget.exe" -CommandType Application -ErrorAction SilentlyContinue }
    if (-not $wg) { Fail 'winget fehlt (App-Installer aus dem Microsoft Store) / winget is missing (App Installer from the Microsoft Store)' }
    # --source winget: the msstore source is not needed and is a common reason winget hangs on its first start
    $a = @('install', '--id', $id, '-e', '--source', 'winget', '--accept-package-agreements', '--accept-source-agreements', '--disable-interactivity') + $extra
    Note "winget installiert / installs $id ..."
    & $wg.Source @a
    "   winget exit $LASTEXITCODE" | Out-File $log -Append -Encoding utf8
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne -1978335189) { Fail "winget $id (Code $LASTEXITCODE)" }   # -1978335189: already installed
}
function Fetch($url, $file, $sha) {
    $out = Join-Path $env:TEMP $file
    if (-not (Test-Path $out) -or (Get-FileHash $out -Algorithm SHA256).Hash -ne $sha) {
        Note "lade / downloading $url"
        $curl = Get-Command 'curl.exe' -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($curl) {
            # curl (part of Windows 10/11) shows a progress bar, so a big download does not look like a hang
            & $curl.Source -L --fail --retry 3 --progress-bar -o $out $url
            if ($LASTEXITCODE) { Fail "Download $file (curl $LASTEXITCODE)" }
        } else {
            $ProgressPreference = 'SilentlyContinue'
            [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -Uri $url -OutFile $out -UseBasicParsing
        }
    }
    if ((Get-FileHash $out -Algorithm SHA256).Hash -ne $sha) { Remove-Item $out -Force; Fail "${file}: Pruefsumme falsch / wrong checksum" }
    return $out
}
# The registry keeps entries like %USERPROFILE%\AppData\Local\Microsoft\WindowsApps (where winget lives) unexpanded.
function RefreshPath { $env:Path = [Environment]::ExpandEnvironmentVariables([Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')) }

# ---- Python 3.13
Say 'Python 3.13'
# A real python.exe that runs and is 3.13 (never the Microsoft Store alias in WindowsApps).
function PyOk($p) {
    if (-not $p -or -not (Test-Path $p) -or $p -like '*\WindowsApps\*') { return $false }
    try { $v = & $p -c 'import sys; print(sys.version_info[0], sys.version_info[1])' 2>$null } catch { return $false }
    return ($LASTEXITCODE -eq 0 -and "$v".Trim() -eq '3 13')
}
function FindPy {
    $c = @("$env:LOCALAPPDATA\Programs\Python\Python313\python.exe", "$env:ProgramFiles\Python313\python.exe", "${env:ProgramFiles(x86)}\Python313\python.exe")
    foreach ($k in @('HKCU:\Software\Python\PythonCore\3.13\InstallPath', 'HKLM:\Software\Python\PythonCore\3.13\InstallPath', 'HKLM:\Software\WOW6432Node\Python\PythonCore\3.13\InstallPath')) {
        $i = Get-ItemProperty $k -ErrorAction SilentlyContinue
        if ($i) { if ($i.ExecutablePath) { $c += $i.ExecutablePath }; if ($i.'(default)') { $c += (Join-Path $i.'(default)' 'python.exe') } }
    }
    # (no "py -3.13" probe: the newer Python install manager may stop and ask whether to install it)
    foreach ($p in $c) { if (PyOk $p) { return $p } }
    return $null
}
$py = FindPy
if (-not $py) {
    # The official installer from python.org, for this user only (no admin rights), not added to PATH.
    # Not through winget: on some PCs winget's first start hangs without any output.
    $f = Fetch 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-amd64.exe' 'python-3.13.17-amd64.exe' '5DA012101BA2E17113A9A1CD901E9CE1441086F2B7ECB5DE06EC94163899A190'
    $target = Join-Path $env:LOCALAPPDATA 'Programs\Python\Python313'
    Note "installiere nach / installing to $target (1-2 Minuten / minutes)"
    $p = Start-Process $f -ArgumentList '/quiet', 'InstallAllUsers=0', "TargetDir=$target", 'PrependPath=0', 'Include_test=0', 'Include_launcher=0', 'Shortcuts=0', 'AssociateFiles=0' -Wait -PassThru
    "python installer exit $($p.ExitCode)" | Out-File $log -Append -Encoding utf8
    $py = FindPy
    if (-not $py) { Fail "Python 3.13 nicht installiert (Code $($p.ExitCode)) / not installed" }
}
Note $py

# ---- Vulkan SDK (headers and shaderc for the shader compiler)
Say 'Vulkan SDK'
if (-not (Get-ChildItem 'C:\VulkanSDK\*\Include\vulkan\vulkan.h' -ErrorAction SilentlyContinue)) { Install-WithWinget 'KhronosGroup.VulkanSDK' @('--silent') }
if (-not (Get-ChildItem 'C:\VulkanSDK\*\Include\vulkan\vulkan.h' -ErrorAction SilentlyContinue)) { Fail 'Vulkan SDK nicht gefunden / not found' }
Write-Host '  ok'

# ---- The C library and Windows SDK clang compiles and links against (both are Microsoft's, under Microsoft's licence)
# Either xwin (https://github.com/Jake-Shadle/xwin, MIT/Apache-2.0) fetches just these files from Microsoft's own servers
# into deps\xwin (about 70 MB, linked with LLVM's lld-link; scripts\xwin_env.cmd), or the full Visual Studio 2019 Build
# Tools are installed (several GB). Either way you accept Microsoft's licence yourself: the installer asks.
Say 'C-Bibliothek und Windows SDK / C library and Windows SDK'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
function HasVc { (Test-Path $vswhere) -and (& $vswhere -latest -products * -find 'VC\Auxiliary\Build\vcvars64.bat') }
$xwinDir = Join-Path $deps 'xwin'
function HasXwin { Test-Path (Join-Path $xwinDir 'VC\Tools\MSVC\*\lib\x64\libcmt.lib') }
if (-not (HasXwin) -and -not (HasVc)) {
    $licence = 'https://go.microsoft.com/fwlink/?LinkId=2086102'
    Write-Host ''
    Write-Host '  Der Build braucht Microsofts C-Bibliothek (MSVC) und das Windows SDK. Dafuer gilt Microsofts Lizenz:'
    Write-Host '  The build needs Microsoft''s C library (MSVC) and the Windows SDK. Microsoft''s licence applies to them:'
    Write-Host "    $licence" -ForegroundColor Yellow
    Write-Host '  [1] nur diese Dateien laden (xwin, ca. 70 MB, empfohlen) / only these files (xwin, about 70 MB, recommended)'
    Write-Host '  [2] Visual Studio 2019 Build Tools installieren (einige GB, 15-30 Min.) / install them (a few GB, 15-30 min)'
    Write-Host '  Mit 1 oder 2 akzeptierst du Microsofts Lizenz. / Choosing 1 or 2 means you accept Microsoft''s licence.'
    $pick = $env:ATLAS_TOOLCHAIN
    while ($pick -notin @('1', '2')) { $pick = (Read-Host '  1 / 2 (n = abbrechen / cancel)').Trim(); if ($pick -eq 'n') { Fail 'Lizenz nicht akzeptiert / licence not accepted' } }
    "   toolchain choice $pick (licence accepted by the user)" | Out-File $log -Append -Encoding utf8
    if ($pick -eq '1') {
        $f = Fetch 'https://github.com/Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-x86_64-pc-windows-msvc.tar.gz' 'xwin-0.10.0-x86_64-pc-windows-msvc.tar.gz' '96E83665EF5C1406AABD0BE603A8D08E67E604F36FDA630B6807EE948A614E26'
        $tmp = Join-Path $env:TEMP 'atlas-xwin'
        if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
        New-Item -ItemType Directory -Force $tmp | Out-Null
        # Windows' own tar (bsdtar, Windows 10 1803+), not another tar.exe earlier in PATH (Git's cannot take C:\ paths)
        & "$env:SystemRoot\System32\tar.exe" -xzf $f -C $tmp
        if ($LASTEXITCODE) { Fail 'xwin entpacken / unpacking xwin' }
        $xw = Get-ChildItem $tmp -Recurse -Filter 'xwin.exe' | Select-Object -First 1
        Note 'lade MSVC 14.29 + Windows SDK 10.0.19041 von Microsoft / downloading them from Microsoft (1-3 Minuten / minutes)'
        # VS 2019's versions (manifest 16): the ones clang 9 is known to work with. No symlinks (they need admin rights).
        & $xw.FullName --accept-license --manifest-version 16 --sdk-version 10.0.19041 --arch x86_64 --variant desktop --temp -L warn splat --use-winsysroot-style --preserve-ms-arch-notation --disable-symlinks --output $xwinDir
        "   xwin exit $LASTEXITCODE" | Out-File $log -Append -Encoding utf8
        Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
        if ($LASTEXITCODE -or -not (HasXwin)) { Fail 'xwin: MSVC / Windows SDK nicht geladen / not downloaded' }
    } else {
        Note 'Das dauert eine Weile (einige GB, oft 15-30 Minuten) / this takes a while (a few GB, often 15-30 minutes)'
        Install-WithWinget 'Microsoft.VisualStudio.2019.BuildTools' @('--override', '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.Windows10SDK.19041')
        if (-not (HasVc)) { Fail 'Visual Studio Build Tools nicht gefunden / not found' }
    }
}
Write-Host '  ok'

# ---- LLVM / clang 9.0.0 (compiles the converted game code)
Say 'LLVM 9.0.0'
$llvm = if ($env:LLVM_ROOT) { $env:LLVM_ROOT } else { 'C:\llvm-9.0.0' }
if (-not (Test-Path "$llvm\bin\clang.exe")) {
    $f = Fetch 'https://releases.llvm.org/9.0.0/LLVM-9.0.0-win64.exe' 'LLVM-9.0.0-win64.exe' '71ED99A6720945D76B6772584735F2ED472F12719DFF184A0B1A6A35047B8863'
    Note 'installiere nach / installing to C:\llvm-9.0.0'
    Write-Host '  Windows fragt gleich nach Admin-Rechten: bitte mit "Ja" bestaetigen (das Fenster kann hinter diesem liegen).' -ForegroundColor Yellow
    Write-Host '  Windows asks for admin rights now: please click "Yes" (the prompt may be behind this window).' -ForegroundColor Yellow
    try { $p = Start-Process $f -ArgumentList '/S', '/D=C:\llvm-9.0.0' -Verb RunAs -Wait -PassThru }
    catch { Fail 'Admin-Abfrage abgelehnt. Installieren.cmd noch mal starten und mit "Ja" bestaetigen. / Admin prompt declined. Run Installieren.cmd again and click "Yes".' }
    "   llvm installer exit $($p.ExitCode)" | Out-File $log -Append -Encoding utf8
    $llvm = 'C:\llvm-9.0.0'
    if (-not (Test-Path "$llvm\bin\clang.exe")) { Fail 'clang 9 nicht installiert / not installed' }
}
Note $llvm

# ---- SDL3 3.4.18 (controllers, window)
Say 'SDL3 3.4.18'
if (-not (Test-Path (Join-Path $deps 'SDL3-3.4.18\include'))) {
    $f = Fetch 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-devel-3.4.18-VC.zip' 'SDL3-devel-3.4.18-VC.zip' '78D84602AE616CFE26B33A73B7D3B9B6B56E8A6650E53D92C9C6CA938F747ACD'
    Expand-Archive $f -DestinationPath $deps -Force
}
Write-Host '  ok'

# ---- WebView2 SDK 1.0.2903.40 (the game's Help in the game window)
Say 'WebView2 SDK'
$wv = Join-Path $deps 'webview2-1.0.2903.40'
if (-not (Test-Path (Join-Path $wv 'build\native\include\WebView2.h'))) {
    $f = Fetch 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40' 'webview2-1.0.2903.40.zip' 'EF128016DD1E51C59178C827ED5B8AA3322C57AFA8675D930F8109505542AD74'
    Expand-Archive $f -DestinationPath $wv -Force
}
Write-Host '  ok'

# ---- the project's Python environment
Say 'Python-Pakete / packages'
# A .venv copied from another PC points at that PC's Python and does not run here: rebuild it then.
if ((Test-Path '.venv') -and -not (PyOk (Join-Path $repo '.venv\Scripts\python.exe'))) {
    Write-Host '  .venv passt nicht zu diesem PC, wird neu erstellt / .venv does not fit this PC, recreating'
    Remove-Item '.venv' -Recurse -Force
}
if (-not (Test-Path '.venv\Scripts\python.exe')) { & $py -m venv .venv; if ($LASTEXITCODE) { Fail 'venv' } }
if (-not (PyOk (Join-Path $repo '.venv\Scripts\python.exe'))) { Fail '.venv laeuft nicht / does not run' }
# the module list lives in launcher\deps.py (the launcher uses it too, to offer what is missing)
& .venv\Scripts\python.exe launcher\deps.py --install
if ($LASTEXITCODE) { Fail 'pip install (launcher\deps.py)' }
Write-Host '  ok'

# ---- local.cmd: where the tools are (read by the launcher's build)
$vk = (Get-ChildItem 'C:\VulkanSDK\*\Include\vulkan\vulkan.h' | Sort-Object FullName | Select-Object -Last 1).Directory.Parent.Parent.FullName
if (-not (Test-Path 'local.cmd')) {
    "@echo off`r`nset `"VULKAN_SDK=$vk`"`r`nset `"LLVM_ROOT=$llvm`"`r`n" | Out-File 'local.cmd' -Encoding ascii
}

Say 'Fertig / Done'
Write-Host '  Der Launcher startet jetzt. Waehle beim ersten Start den Ordner mit deinen Spieldateien (ExeFS und RomFS).'
Write-Host '  The launcher starts now. On first start choose the folder with your game files (ExeFS and RomFS).'
if (-not $NoLaunch) { Start-Process (Join-Path $repo 'Atlas Recomp.exe') -WorkingDirectory $repo }
