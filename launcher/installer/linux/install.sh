#!/bin/sh
# Installs the Ignis launcher for the current user: ~/.local/opt/ignis-launcher plus a menu entry. Remove it by deleting that folder and
# ~/.local/share/applications/ignis-launcher.desktop (engine versions and projects live elsewhere and are not touched).
#   install.sh          install (or update) and say where
#   install.sh --run    the same, then start the installed launcher (what the launcher's own updater does)
# The files are copied next to their final names and renamed over them, so a launcher that is running while it is updated keeps working until it quits.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
prefix="${HOME}/.local/opt/ignis-launcher"
apps="${HOME}/.local/share/applications"
mkdir -p "$prefix" "$apps"
for f in ignis-launcher icon.png; do
  cp "$here/$f" "$prefix/$f.new"
  [ "$f" = ignis-launcher ] && chmod +x "$prefix/$f.new"
  mv -f "$prefix/$f.new" "$prefix/$f"
done
sed "s|@PREFIX@|$prefix|g" "$here/ignis-launcher.desktop" > "$apps/ignis-launcher.desktop"
echo "Installed to $prefix; start it from your application menu or run $prefix/ignis-launcher"
if [ "${1:-}" = "--run" ]; then
  sleep 1   # the launcher that started us is quitting
  exec "$prefix/ignis-launcher"
fi
