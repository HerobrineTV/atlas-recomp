"""The C toolchain every build step uses, on Windows and on Linux.

The game is always built as a Windows x64 program (smo_native.exe, smo_game.dll): on Windows it runs as it is, on Linux
it runs with Wine or Proton (scripts/run.py, the launcher). So on both systems clang 9 compiles for the target
x86_64-pc-windows-msvc against Microsoft's C runtime and Windows SDK:

  Windows  clang.exe from LLVM_ROOT (default C:\\llvm-9.0.0). The C runtime / SDK come from deps\\xwin (INCLUDE / LIB set
           by scripts\\xwin_env.cmd, linked with lld-link: SMO_LINKER=lld) or from the Visual Studio Build Tools
           (vcvars64.bat sets INCLUDE / LIB, link.exe links).
  Linux    clang from LLVM_ROOT (default deps/llvm-9.0.0, put there by scripts/install.sh), with --target and lld-link
           always; the C runtime / SDK always from deps/xwin (install.sh), INCLUDE / LIB set here.

Import it, then use CLANG, TARGET (compile and link flags), LD (link flags) and env() (the environment for clang).
"""
import glob
import os

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOWS = os.name == 'nt'
XWIN = os.path.join(REPO, 'deps', 'xwin')


def llvm_root():
    if os.environ.get('LLVM_ROOT'):
        return os.environ['LLVM_ROOT']
    return 'C:/llvm-9.0.0' if WINDOWS else os.path.join(REPO, 'deps', 'llvm-9.0.0')


CLANG = os.path.join(llvm_root(), 'bin', 'clang.exe' if WINDOWS else 'clang')
# Linux: a cross build for Windows (the program runs with Wine / Proton)
TARGET = [] if WINDOWS else ['--target=x86_64-pc-windows-msvc']
# lld-link instead of link.exe: always on Linux, on Windows with deps\xwin (SMO_LINKER=lld from scripts\xwin_env.cmd)
LD = ['-fuse-ld=lld'] if (not WINDOWS or os.environ.get('SMO_LINKER') == 'lld') else []


def xwin_paths():
    """(INCLUDE list, LIB list) of the C runtime / Windows SDK in deps/xwin, or None when it is not there."""
    vc = sorted(glob.glob(os.path.join(XWIN, 'VC', 'Tools', 'MSVC', '*')))
    sdk = sorted(glob.glob(os.path.join(XWIN, 'Windows Kits', '10', 'Include', '*')))
    if not vc or not sdk:
        return None
    vc, ver = vc[-1], os.path.basename(sdk[-1])
    wk = os.path.join(XWIN, 'Windows Kits', '10')
    inc = [os.path.join(vc, 'include')] + [os.path.join(wk, 'Include', ver, d) for d in ('ucrt', 'um', 'shared', 'winrt')]
    lib = [os.path.join(vc, 'lib', 'x64')] + [os.path.join(wk, 'Lib', ver, d, 'x64') for d in ('ucrt', 'um')]
    return inc, lib


def env(base=None):
    """The environment for clang: on Linux INCLUDE / LIB from deps/xwin (and clang 9's libtinfo.so.5 stand-in, see
    scripts/install.sh); on Windows the given environment as it is (vcvars64.bat or scripts\\xwin_env.cmd set them)."""
    e = dict(os.environ if base is None else base)
    if WINDOWS:
        return e
    p = xwin_paths()
    if p:
        # ';' as on Windows, also on Linux: clang's MSVC driver and lld-link split INCLUDE / LIB only at ';'
        e.setdefault('INCLUDE', ';'.join(p[0]))
        e.setdefault('LIB', ';'.join(p[1]))
    compat = os.path.join(llvm_root(), 'compat')
    if os.path.isdir(compat):
        e['LD_LIBRARY_PATH'] = compat + (os.pathsep + e['LD_LIBRARY_PATH'] if e.get('LD_LIBRARY_PATH') else '')
    return e


def use():
    """Puts env() into this process's environment, so every clang started from it gets it."""
    os.environ.update(env())


def vulkan_headers():
    """The folder that holds vulkan/vulkan.h: VULKAN_HEADERS, the Vulkan SDK (VULKAN_SDK or C:\\VulkanSDK\\*; on Linux
    deps/VulkanSDK if you put the Windows SDK there), deps/Vulkan-Headers-*/include (scripts/install.sh), or the
    system's (/usr/include, libvulkan-dev / vulkan-headers)."""
    cands = [os.environ.get('VULKAN_HEADERS', '')]
    if os.environ.get('VULKAN_SDK'):
        cands += [os.path.join(os.environ['VULKAN_SDK'], 'Include'), os.path.join(os.environ['VULKAN_SDK'], 'include')]
    cands += sorted(glob.glob('C:/VulkanSDK/*/Include'), reverse=True)
    cands.append(os.path.join(REPO, 'deps', 'VulkanSDK', 'Include'))
    cands += sorted(glob.glob(os.path.join(REPO, 'deps', 'Vulkan-Headers-*', 'include')), reverse=True)
    cands += ['/usr/include', '/usr/local/include']
    return next((c for c in cands if c and os.path.isfile(os.path.join(c, 'vulkan', 'vulkan.h'))), '')


def shaderc_dll():
    """The Windows shaderc_shared.dll smo_glslang.dll loads (it turns GLSL into SPIR-V in the game): the Vulkan SDK's
    Bin folder (C:\\VulkanSDK\\*), else deps/shaderc/bin (on Linux: NuGet Silk.NET.Shaderc.Native, scripts/install.sh)."""
    cands = []
    vkh = vulkan_headers()
    if vkh:
        cands.append(os.path.join(os.path.dirname(vkh), 'Bin', 'shaderc_shared.dll'))
    cands.append(os.path.join(REPO, 'deps', 'shaderc', 'bin', 'shaderc_shared.dll'))
    return next((c for c in cands if os.path.isfile(c)), '')
