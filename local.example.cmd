@echo off
rem Copy to local.cmd (not versioned) and put in your own paths. Bring your own copy of the game as decrypted files:
rem nothing of the game comes with this project, and it decrypts nothing.
set "SMO_GAME_FILES=<folder with your decrypted ExeFS and RomFS (one subfolder per version is fine)>"
set "VULKAN_SDK=C:\VulkanSDK\<version>"
rem Only without deps\xwin (scripts\install.ps1 choice 1):
set "VSVARS=C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
