#!/usr/bin/env bash
# Downloads the DirectX Shader Compiler (docs/SHADERS.md) and writes DXC_DIR (the folder holding the library) to $GITHUB_ENV.
# Linux: the GitHub release tarball. Windows: the Microsoft.Direct3D.DXC NuGet package (dxcompiler.dll + dxil.dll for signing).
set -euo pipefail
tag=v1.10.2611
nuget=1.10.2611.19
out=${1:-dxc}
rm -rf "$out" && mkdir -p "$out"
case "$(uname -s)" in
  Linux)
    gh release download "$tag" -R microsoft/DirectXShaderCompiler -p 'linux_dxc_*.tar.gz' -D "$out/dl"
    tar xzf "$out"/dl/*.tar.gz -C "$out"
    lib=$(find "$out" -name libdxcompiler.so | head -1) ;;
  MINGW*|MSYS*|CYGWIN*)
    curl -sSfL -o "$out/dxc.zip" "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.dxc/$nuget/microsoft.direct3d.dxc.$nuget.nupkg"
    "$(cygpath "$SYSTEMROOT")/System32/tar.exe" -xf "$out/dxc.zip" -C "$out"   # Windows' bsdtar reads zip (Git Bash has no unzip, and its GNU tar cannot)
    lib=$(find "$out" -path '*bin/x64/dxcompiler.dll' | head -1) ;;
  *) echo "unsupported OS"; exit 1 ;;
esac
[ -n "$lib" ] || { echo "::error::DXC library not found in the download"; find "$out" | head -50; exit 1; }
dir=$(cd "$(dirname "$lib")" && pwd -W 2>/dev/null || pwd)
ls -l "$dir"
echo "DXC_DIR=$dir" >> "${GITHUB_ENV:-/dev/null}"
echo "DXC_DIR=$dir"
