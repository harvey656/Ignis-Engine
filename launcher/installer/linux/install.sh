#!/bin/sh
# Installs the Ignis launcher for the current user: ~/.local/opt/ignis-launcher plus a menu entry. Remove it by deleting that folder and
# ~/.local/share/applications/ignis-launcher.desktop (engine versions and projects live elsewhere and are not touched).
#   install.sh                install (or update) and say where
#   install.sh --run          the same, then start the installed launcher (what the launcher's own updater does)
#   install.sh --into DIR     update the launcher kept in DIR instead (a copy unpacked somewhere else); the menu entry is left alone
# The files are copied next to their final names and renamed over them, so a launcher that is running while it is updated keeps working until it quits.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
prefix="${HOME}/.local/opt/ignis-launcher"
apps="${HOME}/.local/share/applications"
run=0
menu=1
while [ $# -gt 0 ]; do
  case "$1" in
    --run) run=1 ;;
    --into) [ $# -ge 2 ] || { echo "install.sh: --into needs a folder" >&2; exit 2; }; prefix=$2; menu=0; shift ;;
    *) echo "usage: install.sh [--run] [--into DIR]" >&2; exit 2 ;;
  esac
  shift
done
[ "$prefix" = "${HOME}/.local/opt/ignis-launcher" ] && menu=1
mkdir -p "$prefix"
for f in ignis-launcher icon.png; do
  cp "$here/$f" "$prefix/$f.new"
  [ "$f" = ignis-launcher ] && chmod +x "$prefix/$f.new"
  mv -f "$prefix/$f.new" "$prefix/$f"
done
if [ "$menu" = 1 ]; then
  mkdir -p "$apps"
  sed "s|@PREFIX@|$prefix|g" "$here/ignis-launcher.desktop" > "$apps/ignis-launcher.desktop"
  echo "Installed to $prefix; start it from your application menu or run $prefix/ignis-launcher"
else
  echo "Updated the launcher in $prefix"
fi
if [ "$run" = 1 ]; then
  sleep 1   # the launcher that started us is quitting
  exec "$prefix/ignis-launcher"
fi
