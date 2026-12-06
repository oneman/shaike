#!/bin/sh
# Compile a Floorplan export into a playable .bsp with ericw-tools (qbsp, vis, light).
#
#   tools/floorplan/compile.sh untitled_quake.zip [game_dir]
#   tools/floorplan/compile.sh maps/untitled.map  [game_dir]
#
# game_dir defaults to ./id1. The .bsp lands in game_dir/maps/, then in the
# game run:  map untitled
# Get ericw-tools from https://github.com/ericwa/ericw-tools/releases and put
# qbsp, vis and light on your PATH (or set QBSP, VIS, LIGHT).
set -eu
src=${1:?usage: compile.sh level_quake.zip|level.map [game_dir]}
game=${2:-id1}
QBSP=${QBSP:-qbsp}; VIS=${VIS:-vis}; LIGHT=${LIGHT:-light}
command -v "$QBSP" >/dev/null 2>&1 || { echo "qbsp not found: install ericw-tools or set QBSP=/path/to/qbsp" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
case "$src" in
  *.zip) unzip -q -o "$src" -d "$work"; map=$(ls "$work"/maps/*.map | head -n 1) ;;
  *.map) cp "$src" "$work/"; map="$work/$(basename "$src")"
         wad="$(dirname "$src")/floorplan.wad"; [ -f "$wad" ] && cp "$wad" "$work/" ;;
  *) echo "expected a .zip or .map" >&2; exit 1 ;;
esac
dir=$(dirname "$map"); name=$(basename "$map" .map)

python3 "$(dirname "$0")/check_map.py" "$map" "$dir/floorplan.wad" || echo "(continuing anyway)"
(cd "$dir" && "$QBSP" "$name.map")
if command -v "$VIS" >/dev/null 2>&1; then (cd "$dir" && "$VIS" "$name.bsp"); else echo "vis not found, skipping (map still plays)"; fi
if command -v "$LIGHT" >/dev/null 2>&1; then (cd "$dir" && "$LIGHT" "$name.bsp"); else echo "light not found, skipping (map will be fullbright)"; fi

mkdir -p "$game/maps"
cp "$dir/$name.bsp" "$game/maps/"
[ -f "$dir/$name.lit" ] && cp "$dir/$name.lit" "$game/maps/"
echo "ok: $game/maps/$name.bsp   (in the console: map $name)"
