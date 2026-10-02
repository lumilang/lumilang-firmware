#!/bin/sh
# TAPUX_ROOT=<tree> cpu_all.sh <render.m.wasm> <outdir> <bench-outdir>: wasm instructions per touch phase on tap-heavy screens (<bench-outdir>/_resolved holds the lib-resolved docs).
# build the metered twin first: TAPUX_ROOT=<tree> python3 meterwasm.py render.wasm render.m.wasm lv_indev_read_timer_cb lv_indev_search_obj indev_proc_press indev_proc_release indev_proc_short_click press_answers drag_cb hit_cb zone_walk zone_read apply_zone
W=$(realpath "$1"); O=$(realpath -m "$2"); B=$(realpath "$3"); mkdir -p "$O"; cd "$(dirname "$0")" || exit 2
ROOT=$(realpath "${TAPUX_ROOT:-../..}"); X=$ROOT/lumilang/examples; PL=$ROOT/plugin/plugins; R=$B/_resolved
run() { node cpu.mjs "$W" "$1" "$2" "$3" "$O/$4.json"; }
run $X/living_room/living_room.lumi.json $X/living_room/living_room.state.json 480x320 living_room_480
run $X/living_room/living_room.lumi.json $X/living_room/living_room.state.json 320x240 living_room_320
run $PL/samsung-tv/samsung_tv_keys.lumi.json - 480x320 samsung_tv_keys_480
run $PL/samsung-tv/samsung_tv_keys.lumi.json - 320x240 samsung_tv_keys_320
run $PL/calculator/calculator.lumi.json - 480x320 calculator_480
run $PL/grid-demo/grid.lumi.json - 480x320 grid_480
run $X/watch-launcher/watch-launcher.lumi.json $X/watch-launcher/watch-launcher.state.json 480x320 watch_launcher_480
run $R/ha_widgets_keys__ha_widgets_keys.lumi.json $X/ha_widgets_keys/ha_widgets_keys.state.json 480x320 ha_keys_480
run $R/ha_widgets_climate__ha_widgets_climate.lumi.json $X/ha_widgets_climate/ha_widgets_climate.state.json 480x320 ha_climate_480
run $X/heatpump_house/heatpump_house.lumi.json $X/heatpump_house/heatpump_house.state.json 480x320 heatpump_house_480
