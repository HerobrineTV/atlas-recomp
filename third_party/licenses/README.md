# Licences of what `Atlas Recomp.exe` contains

`Atlas Recomp.exe` (the launcher, built from `launcher/app` with `launcher\app\publish.cmd`) is a self-contained .NET
program: besides this project's own code (GPL-3.0-or-later, see `LICENSE`) it carries the libraries below. Their
licences require their notices to come with the program; they are here, as the packages ship them.

| Library | Licence | File |
|---|---|---|
| Avalonia 11.3 (UI framework) | MIT | `Avalonia.txt` |
| Inter (the launcher's font, in Avalonia.Fonts.Inter) | SIL Open Font License 1.1 | `Inter-font-OFL.txt` |
| .NET 10 runtime | MIT, plus the notices of what it contains | `dotnet-runtime.txt`, `dotnet-runtime-third-party-notices.txt` |
| SkiaSharp (drawing) | MIT | `SkiaSharp.txt` |
| Skia (inside SkiaSharp) | BSD-3-Clause | `Skia.txt` |
| HarfBuzzSharp (text shaping) | MIT | `HarfBuzzSharp.txt` |
| HarfBuzz (inside HarfBuzzSharp) | "Old MIT" | `HarfBuzz.txt` |
| ANGLE (OpenGL ES on Direct3D, Avalonia.Angle.Windows.Natives) | BSD-3-Clause | `ANGLE.txt` |

`third_party/steamworks/win64/steam_api64.dll` is Valve's; see `third_party/steamworks/README.md`.

Not shipped, only downloaded on your PC by `scripts/install.ps1`, each under its own licence: Python and the Python
packages in `launcher/requirements.txt`, LLVM 9, the Vulkan SDK, SDL3, the WebView2 SDK, xwin, and Microsoft's C
runtime and Windows SDK (or the Visual Studio Build Tools), whose licence you accept yourself during the install.
