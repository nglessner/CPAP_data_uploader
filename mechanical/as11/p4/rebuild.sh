#!/usr/bin/env bash
# Run with Python 3.12, requirements.txt installed and Blender 5.0 on PATH.
# Replaces generated gauges and views in this directory. Never slices or prints.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
python plate.py "$work"
python verify.py "$work" | tee mockup/geometry.txt
python template.py
python proxy.py "$work"
blender -b -t 14 --python-exit-code 1 -P "$PWD/render.py" -- "$work"
blender -b -t 14 --python-exit-code 1 -P "$PWD/connected.py" -- "$work" | tee "$work/cable.log"
grep "P4-D rear model X" "$work/cable.log" > mockup/hose-check.txt
(cd mockup && sha256sum *.step *.stl *.pdf >SHA256SUMS)
echo 'Repeat slicing after geometry changes. The reference drawings, trim test and slices describe the original P4-D only.'
