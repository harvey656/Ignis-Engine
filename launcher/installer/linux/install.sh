#!/bin/sh
# Installs the Ignis launcher for the current user: ~/.local/opt/ignis-launcher plus a menu entry. Remove it by deleting that folder and
# ~/.local/share/applications/ignis-launcher.desktop (engine versions and projects live elsewhere and are not touched).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
prefix="${HOME}/.local/opt/ignis-launcher"
apps="${HOME}/.local/share/applications"
mkdir -p "$prefix" "$apps"
cp "$here/ignis-launcher" "$here/icon.png" "$prefix/"
chmod +x "$prefix/ignis-launcher"
sed "s|@PREFIX@|$prefix|g" "$here/ignis-launcher.desktop" > "$apps/ignis-launcher.desktop"
echo "Installed to $prefix; start it from your application menu or run $prefix/ignis-launcher"
