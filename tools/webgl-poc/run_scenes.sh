#!/bin/sh
# The 3D scene comparison: the turning house and the 3D globe, CPU against WebGL, three turns. In a tinylab:
#   bash tools/webgl-poc/run_scenes.sh [OUT]       OUT gets report.json and the pictures (default /tmp/webgl-scenes)
set -e
cd "$(dirname "$0")/../.."
out=${1:-/tmp/webgl-scenes}
mkdir -p "$out/documents"
python3 tools/webgl-poc/globe3d.py "$out/documents/globe3d.lumi.json" "$out/documents/globe3d.state.json"
house=lumilang/examples/turntable_house_3d
python3 tools/webgl-poc/run.py --out "$out" \
  --scene turntable_house_3d=$house/turntable_house_3d.lumi.json --state-of turntable_house_3d=$house/turntable_house_3d.state.json \
  --turn turntable_house_3d=yaw:4 --frames turntable_house_3d=270 \
  --scene globe3d="$out/documents/globe3d.lumi.json" --state-of globe3d="$out/documents/globe3d.state.json" \
  --turn globe3d=yaw:4 --frames globe3d=270
python3 tools/webgl-poc/classify.py "$out"
