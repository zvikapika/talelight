#!/bin/bash
# Rebuild soundapp v4.4 (schematic + PCB) from the frozen v4.3 files, then ERC/DRC against v4.3.
# Needs KiCad 10 at ~/Applications/KiCad/KiCad.app (kicad-cli + bundled python/pcbnew).
# Usage: soundapp/v4.4/scripts/run.sh [workdir]   (workdir default: a new mktemp dir)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)              # repo root
W=${1:-$(mktemp -d)}
mkdir -p "$W/out"
ln -sfn "$ROOT" "$W/repo"
cp "$HERE"/*.py "$HERE"/regen_*.sh "$W/"
cp -R "$HERE/ee" "$W/"
KC=~/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
V3="$ROOT/soundapp/v4.3/soundapp-v4.3"
$KC sch erc --format json --severity-all -o "$W/out/erc_base.json" "$V3.kicad_sch" >/dev/null
$KC pcb drc --format json --severity-all --schematic-parity -o "$W/out/drc_base.json" "$V3.kicad_pcb" >/dev/null
bash "$W/regen_sch.sh"
bash "$W/regen_pcb.sh"
echo "work dir: $W (out/erc1.json, out/drc1.json)"
