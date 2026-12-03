#!/bin/sh
# Atlas Recomp (Linux): installs the tools the build needs (clang 9, the Windows SDK, the Vulkan SDK, ...), then opens
# the launcher, where you choose your own game files. Requires your own copy of the game, and Wine or Proton.
exec sh "$(dirname "$0")/scripts/install.sh" "$@"
