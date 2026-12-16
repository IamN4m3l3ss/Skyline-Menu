#!/bin/bash
# Installs or removes the mod loader. Close the game first.
#   ./install.sh <game folder>            install or update
#   ./install.sh <game folder> remove     put the game's own file back (mods/ stays)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); NAME=Bink2Scarlett
[ $# -ge 1 ] && [ -d "$1" ] || { sed -n '2,4s/^# \?//p' "$0"; exit 1; }
G=$1; OURS=$HERE/$NAME.dll; DLL=$G/$NAME.dll; REAL=$G/${NAME}Hooked.dll
ours() { grep -aq SkylineModLoader <(tr -d '\0' < "$1"); }   # the loader's own mark
put() { cp "$1" "$2.tmp" && cmp -s "$1" "$2.tmp" && mv -f "$2.tmp" "$2"; }
[ -f "$DLL" ] || { echo "no $NAME.dll in $G: is this the game folder?"; exit 1; }
if [ "${2:-install}" = remove ]; then
  ours "$DLL" || { echo "not installed"; exit 0; }
  [ -f "$REAL" ] || { echo "${NAME}Hooked.dll (the game's own file) is missing; nothing changed"; exit 1; }
  ! ours "$REAL" || { echo "${NAME}Hooked.dll is not the game's own file; nothing changed"; exit 1; }
  mv -f "$REAL" "$DLL"; echo "removed; the game has its own $NAME.dll again"; exit 0
fi
[ -f "$OURS" ] && ours "$OURS" || { echo "$NAME.dll of the mod loader is not beside this script"; exit 1; }
if ours "$DLL"; then [ -f "$REAL" ] || { echo "${NAME}Hooked.dll (the game's own file) is missing"; exit 1; }
else put "$DLL" "$REAL"; fi   # also after a game update that brought a new one
put "$OURS" "$DLL"; mkdir -p "$G/mods"
echo "installed. Put mods in $G/mods"
