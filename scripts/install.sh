#!/bin/sh
# Atlas Recomp on Linux: installs the tools the build needs, then opens the launcher (Installieren.sh starts it).
#
# The game is built as a Windows program (smo_native.exe), cross-compiled here with clang 9 (tools/toolchain.py), and
# runs with Wine or Proton (tools/wine.py). Everything comes from its official source and is checked against its known
# SHA-256: LLVM 9 from releases.llvm.org, xwin from its GitHub release (it fetches Microsoft's C library and Windows SDK
# from Microsoft's servers), the Vulkan headers from Khronos' GitHub, shaderc_shared.dll (Windows) and the WebView2 SDK
# from NuGet, SDL3 from libsdl's GitHub release, libtinfo5 (only where clang 9 needs it) from Debian. What is already
# there is skipped, so it can run again. Your system's own packages (Python, Wine, curl, ...) are only checked: install
# those yourself. Nothing of the game comes with this project: in the launcher you choose the folder with your own
# game files.
#
#   ATLAS_ACCEPT_LICENCES=1    accept Microsoft's licence without asking (you have read it)
#   SMO_WINE                   the Wine / Proton runner (tools/wine.py), e.g. "wine", "umu-run" or "proton"
#   ATLAS_ADD_TO_STEAM=1       SteamOS: add the launcher to the Steam library without asking (0: do not)
set -u
REPO=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO" || exit 1
DEPS="$REPO/deps"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/atlas-recomp"
LOG="$REPO/install.log"
mkdir -p "$DEPS" "$CACHE"
echo "Atlas Recomp install $(date -Iseconds)" > "$LOG"

say()  { printf '\n\033[36m== %s\033[0m\n' "$1"; echo "== $1" >> "$LOG"; }
note() { echo "  $1"; echo "   $1" >> "$LOG"; }
fail() {     # to stderr: it also stops fetch inside $(...)
    printf '\n\033[31mFEHLER / ERROR: %s\033[0m\n' "$1" >&2; echo "ERROR: $1" >> "$LOG"
    echo "  Details: $LOG" >&2
    exit 1
}
# fetch <url> <file> <sha256>: into the download cache, checked; prints its path
fetch() {
    out="$CACHE/$2"
    if [ ! -f "$out" ] || [ "$(sha256sum "$out" | cut -d' ' -f1)" != "$3" ]; then
        note "lade / downloading $1" >&2
        curl -L --fail --retry 3 --progress-bar -o "$out.part" "$1" || fail "Download $2"
        mv -f "$out.part" "$out"
    fi
    [ "$(sha256sum "$out" | cut -d' ' -f1)" = "$3" ] || { rm -f "$out"; fail "$2: Pruefsumme falsch / wrong checksum"; }
    echo "$out"
}
# accept <what> <licence url>: the user accepts a licence (or ATLAS_ACCEPT_LICENCES=1)
accept() {
    echo
    echo "  $1 - dafuer gilt diese Lizenz / this licence applies:"
    printf '    \033[33m%s\033[0m\n' "$2"
    if [ "${ATLAS_ACCEPT_LICENCES:-}" = 1 ]; then
        echo "   licence accepted (ATLAS_ACCEPT_LICENCES=1): $2" >> "$LOG"; return 0
    fi
    while :; do
        printf '  Akzeptieren? / Accept? [y/n] '
        read -r a || a=n
        case "$a" in
            y|Y|j|J) echo "   licence accepted by the user: $2" >> "$LOG"; return 0 ;;
            n|N) fail "Lizenz nicht akzeptiert / licence not accepted ($1)" ;;
        esac
    done
}

# ---- what the system has to bring
say 'System'
missing=''
for t in curl tar xz sha256sum unzip; do command -v "$t" >/dev/null 2>&1 || missing="$missing $t"; done
[ -z "$missing" ] || fail "fehlt / missing:$missing (Paketmanager / package manager)"
[ "$(uname -m)" = x86_64 ] || fail "nur x86_64 / x86_64 only (uname -m: $(uname -m))"
PY=''
for p in python3.13 python3.12 python3.11 python3.10 python3; do
    if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys, venv; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; then
        PY=$(command -v "$p"); break
    fi
done
[ -n "$PY" ] || fail 'Python 3.10+ mit venv fehlt / missing (z. B. / e.g. python3 python3-venv)'
note "$PY ($("$PY" -V 2>&1))"
# SMO_WINE, umu-run, wine, else the Proton Steam installed (tools/wine.py; SteamOS / Steam Deck)
WINE=$("$PY" tools/wine.py --runner 2>/dev/null || true)
if [ -n "$WINE" ]; then note "Wine / Proton: $WINE"
else fail 'Weder Proton noch Wine gefunden / neither Proton nor Wine found: in Steam unter Bibliothek > Werkzeuge "Proton Experimental" installieren, oder Wine 9+ / install "Proton Experimental" in Steam (Library > Tools), or Wine 9 or newer'
fi
# the launcher window (Avalonia) needs X11's session libraries; every desktop has them, minimal systems (WSL) may not
for l in libICE.so.6 libSM.so.6 libfontconfig.so.1; do
    ldconfig -p 2>/dev/null | grep -q "$l" ||
        note "Warnung / warning: $l fehlt / is missing: der Launcher startet ohne nicht / the launcher needs it (libice6 libsm6 libfontconfig1)"
done
command -v vulkaninfo >/dev/null 2>&1 && ! vulkaninfo --summary >/dev/null 2>&1 &&
    note 'Warnung / warning: vulkaninfo findet keine GPU / finds no GPU (Mesa / Treiber / driver installiert?)'

# ---- LLVM / clang 9.0.0 (compiles the converted game code; cross-compiles for Windows)
say 'LLVM 9.0.0'
LLVM="${LLVM_ROOT:-$DEPS/llvm-9.0.0}"
if [ ! -x "$LLVM/bin/clang" ]; then
    f=$(fetch 'https://releases.llvm.org/9.0.0/clang+llvm-9.0.0-x86_64-linux-gnu-ubuntu-18.04.tar.xz' \
        'clang+llvm-9.0.0-x86_64-linux-gnu-ubuntu-18.04.tar.xz' 'a23b082b30c128c9831dbdd96edad26b43f56624d0ad0ea9edec506f5385038d') || exit 1
    note "entpacke nach / unpacking to $LLVM (1-2 Minuten / minutes)"
    mkdir -p "$LLVM" && tar -xJf "$f" -C "$LLVM" --strip-components=1 || fail 'LLVM entpacken / unpacking'
fi
# clang 9 was built against libtinfo.so.5 (ncurses 5 symbol versions; .so.6 does not have them). Systems without it
# (Ubuntu 24.04, Fedora, Arch, ...) get Debian's libtinfo5 in deps/llvm-9.0.0/compat, which tools/toolchain.py puts on
# LD_LIBRARY_PATH for clang only.
clang_ok() { LD_LIBRARY_PATH="$LLVM/compat${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" "$LLVM/bin/clang" --version >/dev/null 2>&1; }
if ! clang_ok; then
    f=$(fetch 'https://deb.debian.org/debian/pool/main/n/ncurses/libtinfo5_6.4-4_amd64.deb' 'libtinfo5_6.4-4_amd64.deb' \
        'dd347f794e651039e7b4c391f86c674fed7f415b3dca6b0937beb0d470f09c1a') || exit 1
    rm -rf "$LLVM/compat" && mkdir -p "$LLVM/compat"
    # a .deb is an ar archive with data.tar.xz inside: Python reads both, no dpkg needed
    "$PY" -I - "$f" "$LLVM/compat/libtinfo.so.5" <<'PYEOF' || fail 'libtinfo5 entpacken / unpacking'
import io, sys, tarfile
d = open(sys.argv[1], 'rb').read()
p, data = 8, None
while p < len(d):
    name, size = d[p:p + 16].decode().strip().rstrip('/'), int(d[p + 48:p + 58])
    if name.startswith('data.tar'):
        data = d[p + 60:p + 60 + size]
    p += 60 + size + (size & 1)
with tarfile.open(fileobj=io.BytesIO(data)) as t:
    m = next(m for m in t.getmembers() if m.isfile() and '/libtinfo.so.5' in m.name)
    open(sys.argv[2], 'wb').write(t.extractfile(m).read())
PYEOF
    note "libtinfo.so.5 (Debian libtinfo5 6.4) -> $LLVM/compat"
    clang_ok || fail "clang 9 laeuft nicht / does not run: $LLVM/bin/clang --version"
fi
# lld wants libxml2.so.2 (it merges manifests with it, which the build does not use). Newer systems (SteamOS, Arch) only have
# libxml2.so.16, with the same functions: a link to it beside libtinfo
lld_ok() { LD_LIBRARY_PATH="$LLVM/compat${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" "$LLVM/bin/lld-link" --version >/dev/null 2>&1; }
if ! lld_ok; then
    x=$(ldconfig -p 2>/dev/null | sed -n 's/.*libxml2\.so\.[0-9]* .*x86-64.*=> //p' | head -n 1)
    [ -n "$x" ] && mkdir -p "$LLVM/compat" && ln -sf "$x" "$LLVM/compat/libxml2.so.2" && note "libxml2.so.2 -> $x"
    lld_ok || fail "lld laeuft nicht, fehlt libxml2? / does not run, is libxml2 missing? $LLVM/bin/lld-link --version"
fi
note "$LLVM"

# ---- the C library and Windows SDK clang compiles and links against (Microsoft's, under Microsoft's licence):
# xwin (https://github.com/Jake-Shadle/xwin, MIT/Apache-2.0) fetches just these files from Microsoft's own servers.
say 'C-Bibliothek und Windows SDK / C library and Windows SDK'
XW="$DEPS/xwin"
if ! ls "$XW"/VC/Tools/MSVC/*/lib/x64/libcmt.lib >/dev/null 2>&1; then
    accept "Microsofts C-Bibliothek (MSVC) und Windows SDK / Microsoft's C library and Windows SDK (xwin, ca. / about 70 MB)" \
        'https://go.microsoft.com/fwlink/?LinkId=2086102'
    f=$(fetch 'https://github.com/Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-x86_64-unknown-linux-musl.tar.gz' \
        'xwin-0.10.0-x86_64-unknown-linux-musl.tar.gz' 'd870eb4b2f390878af6da1ccd3cf321d22fcb72720984853b4be732ae597fc88') || exit 1
    tmp=$(mktemp -d) && tar -xzf "$f" -C "$tmp" || fail 'xwin entpacken / unpacking'
    xw=$(find "$tmp" -type f -name xwin | head -n 1)
    note 'lade MSVC 14.29 + Windows SDK 10.0.19041 von Microsoft / downloading them from Microsoft (1-3 Minuten / minutes)'
    # VS 2019's versions (manifest 16), as on Windows. Symlinks on: they give the headers' other spellings (Linux is
    # case-sensitive, the Windows headers are not written for that).
    # its temporary files beside its output: it moves them, which fails from one file system to another (SteamOS: /tmp is
    # in memory)
    mkdir -p "$DEPS/xwin-tmp"
    TMPDIR="$DEPS/xwin-tmp" "$xw" --accept-license --manifest-version 16 --sdk-version 10.0.19041 --arch x86_64 --variant desktop \
        --temp -L warn splat --use-winsysroot-style --preserve-ms-arch-notation --output "$XW"
    r=$?; rm -rf "$tmp" "$DEPS/xwin-tmp"
    [ $r = 0 ] && ls "$XW"/VC/Tools/MSVC/*/lib/x64/libcmt.lib >/dev/null 2>&1 || fail 'xwin: MSVC / Windows SDK nicht geladen / not downloaded'
fi
echo '  ok'

# ---- the project's Python environment
say 'Python-Pakete / packages'
if [ -d .venv ] && ! .venv/bin/python -c 'import sys' >/dev/null 2>&1; then
    echo '  .venv passt nicht zu diesem PC, wird neu erstellt / .venv does not fit this PC, recreating'
    rm -rf .venv
fi
[ -x .venv/bin/python ] || "$PY" -m venv .venv || fail 'venv (python3-venv installiert? / installed?)'
# the module list lives in launcher/deps.py (the launcher uses it too, to offer what is missing)
.venv/bin/python launcher/deps.py --install || fail 'pip install (launcher/deps.py)'
echo '  ok'

# ---- what the build takes from the Vulkan SDK on Windows, from their own sources: the Vulkan headers (Khronos,
# Apache-2.0) and shaderc_shared.dll for Windows (Google's shaderc, built by the .NET Foundation's Silk.NET,
# Apache-2.0): the game compiles its shaders with it. LunarG's SDK installer does not run under Wine (it needs
# Windows' own ICU), and the loader vulkan-1.dll comes with Wine.
say 'Vulkan-Header 1.4.363 + shaderc'
if [ ! -f "$DEPS/Vulkan-Headers-1.4.363/include/vulkan/vulkan.h" ]; then
    f=$(fetch 'https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.363.tar.gz' 'Vulkan-Headers-1.4.363.tar.gz' \
        'cbaf687d3c59b9666fe080e7f8396b6b4f4d344a768ee6b337c59852f4526b68') || exit 1
    tar -xzf "$f" -C "$DEPS" || fail 'Vulkan-Header entpacken / unpacking'
fi
if [ ! -f "$DEPS/shaderc/bin/shaderc_shared.dll" ]; then
    f=$(fetch 'https://api.nuget.org/v3-flatcontainer/silk.net.shaderc.native/2.23.0/silk.net.shaderc.native.2.23.0.nupkg' \
        'silk.net.shaderc.native.2.23.0.nupkg' '50f67d5ebaefe97bd55f9b0eed4044f57c925675d55100d35a51718ccab948be') || exit 1
    mkdir -p "$DEPS/shaderc/bin" &&
        unzip -q -o -j "$f" 'runtimes/win-x64/native/shaderc_shared.dll' -d "$DEPS/shaderc/bin" || fail 'shaderc entpacken / unpacking'
fi
echo '  ok'

# ---- SDL3 3.4.18 (the game's controllers and window: the Windows DLL, it runs inside Wine)
say 'SDL3 3.4.18'
if [ ! -d "$DEPS/SDL3-3.4.18/include" ]; then
    f=$(fetch 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-devel-3.4.18-VC.zip' \
        'SDL3-devel-3.4.18-VC.zip' '78d84602ae616cfe26b33a73b7d3b9b6b56e8a6650e53d92c9c6ca938f747acd') || exit 1
    unzip -q -o "$f" -d "$DEPS" || fail 'SDL3 entpacken / unpacking'
fi
# the launcher reads the controller with the system's SDL3 (optional: without it, keyboard and mouse only)
ldconfig -p 2>/dev/null | grep -q 'libSDL3\.so' ||
    note 'Hinweis / note: ohne libSDL3 kein Controller im Launcher / no controller in the launcher without libSDL3 (Paket / package sdl3)'
echo '  ok'

# ---- WebView2 SDK 1.0.2903.40 (the game's Help window; compiled in, rarely used under Wine)
say 'WebView2 SDK'
WV="$DEPS/webview2-1.0.2903.40"
if [ ! -f "$WV/build/native/include/WebView2.h" ]; then
    f=$(fetch 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40' 'webview2-1.0.2903.40.zip' \
        'ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74') || exit 1
    unzip -q -o "$f" -d "$WV" || fail 'WebView2 entpacken / unpacking'
fi
echo '  ok'

# ---- the launcher in the application menu (this user only)
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
if [ -x "$REPO/Atlas Recomp" ] && mkdir -p "$APPS" 2>/dev/null; then
    cat > "$APPS/atlas-recomp.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Atlas Recomp
Comment=Atlas Recomp launcher (unofficial fan project)
Exec="$REPO/Atlas Recomp"
Path=$REPO
Icon=$REPO/launcher/web/img/icon.png
Terminal=false
Categories=Game;
EOF
    note "Menue-Eintrag / menu entry: $APPS/atlas-recomp.desktop"
    # SteamOS: into the Steam library, so that the game mode shows it (only when the user wants it)
    if command -v steamos-add-to-steam >/dev/null 2>&1; then
        a="${ATLAS_ADD_TO_STEAM:-}"
        if [ -z "$a" ] && [ -t 0 ]; then
            printf '  In die Steam-Bibliothek aufnehmen (fuer den Spielmodus)? / Add it to your Steam library (for game mode)? [y/n] '
            read -r a || a=n
        fi
        case "$a" in
            1|y|Y|j|J) steamos-add-to-steam "$APPS/atlas-recomp.desktop" >/dev/null 2>&1 &&
                           note 'Steam-Bibliothek: Atlas Recomp hinzugefuegt / added to the Steam library' ||
                           note 'Steam hat es nicht aufgenommen / Steam did not add it: Spiele > Steam-fremdes Spiel hinzufuegen / Games > Add a Non-Steam Game' ;;
        esac
    fi
fi

say 'Fertig / Done'
echo '  Der Launcher startet jetzt. Waehle beim ersten Start den Ordner mit deinen Spieldateien (ExeFS und RomFS).'
echo '  The launcher starts now. On first start choose the folder with your game files (ExeFS and RomFS).'
if [ "${1:-}" != --no-launch ]; then
    if [ -x "$REPO/Atlas Recomp" ]; then
        (cd "$REPO" && nohup "./Atlas Recomp" >/dev/null 2>&1 &)
    else
        echo '  "Atlas Recomp" fehlt / is missing: launcher/app/publish.sh (braucht / needs the .NET 10 SDK)'
    fi
fi
