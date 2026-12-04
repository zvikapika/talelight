#!/bin/bash
# regenerate v4.4 schematic from frozen v4.3 + sch_edit.py, then ERC + netlist
set -e
cd "$(dirname "$0")"
S=repo/soundapp/v4.4/soundapp-v4.4.kicad_sch
cp repo/soundapp/v4.3/soundapp-v4.3.kicad_sch $S
sed -i '' -e 's/soundapp-v4\.3\.kicad_/soundapp-v4.4.kicad_/g' -e 's/soundapp-v4\.3"/soundapp-v4.4"/g' -e 's/(AudioApp 4\.3)/(AudioApp 4.4)/; s/(rev "4\.3")/(rev "4.4")/' $S
python3 sch_edit.py
KC=~/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
$KC sch erc --format json --severity-all -o out/erc1.json $S 2>&1 | grep -v Fontconfig | tail -1
$KC sch export netlist --format kicadxml -o out/net.xml $S 2>&1 | grep -v Fontconfig | tail -1
python3 viol.py out/erc_base.json out/erc1.json
