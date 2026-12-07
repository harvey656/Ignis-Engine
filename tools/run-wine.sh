#!/bin/bash
# Runs a Windows executable under Wine on a virtual X display, for cross-compiled test runs
# (used as CMAKE_CROSSCOMPILING_EMULATOR by cmake/toolchain-mingw-w64.cmake).
# Wine 9 aborts when it inherits some session environments, so it runs with a clean one.
# Needs: wine64, xvfb. D3D12 then goes Wine -> vkd3d -> whatever Vulkan driver is installed (e.g. Mesa lavapipe).
export IGNIS_WINEPREFIX="${IGNIS_WINEPREFIX:-/tmp/ignis-wineprefix}"
mkdir -p "${XDG_RUNTIME_DIR:-/tmp/xdg}"
exec xvfb-run -a -s "-screen 0 1280x720x24" bash -c '
  exec env -i DISPLAY="$DISPLAY" XAUTHORITY="$XAUTHORITY" HOME="$HOME" PATH=/usr/bin:/bin \
    WINEPREFIX="$IGNIS_WINEPREFIX" WINEDEBUG="${WINEDEBUG:--all}" VKD3D_DEBUG="${VKD3D_DEBUG:-none}" \
    XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp/xdg}" IGNIS_VALIDATION="${IGNIS_VALIDATION:-}" \
    /usr/lib/wine/wine64 "$@"' _ "$@"
