#!/bin/bash
set -e
cd "$(dirname "$0")"
B=repo/soundapp/v4.4/soundapp-v4.4.kicad_pcb
cp repo/soundapp/v4.3/soundapp-v4.3.kicad_pcb $B
sed -i '' -e 's/soundapp-v4\.3\.kicad_/soundapp-v4.4.kicad_/g' -e 's/soundapp-v4\.3\.step/soundapp-v4.4.step/g' -e 's/soundapp-v4\.3"/soundapp-v4.4"/g' -e 's/(AudioApp 4\.3)/(AudioApp 4.4)/; s/(rev "4\.3")/(rev "4.4")/' $B
KP=~/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3
$KP pcb_edit.py 2>&1 | grep -v -E 'assert "".traits' 
KC=~/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
$KC pcb drc --format json --severity-all --schematic-parity -o out/drc1.json $B 2>&1 | tail -3
python3 viol.py out/drc_base.json out/drc1.json
