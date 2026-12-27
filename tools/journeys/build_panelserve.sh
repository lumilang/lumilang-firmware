#!/bin/bash
# @req WEB-101
# Build tools/journeys/panelserve: the panel's serial door as a Linux process, from panel/main's own sources.
# The compile line is the one panel/test/test_board_unset.c uses in CI (.github/workflows-src/040-logic).
#   bash tools/journeys/build_panelserve.sh [OUT]
set -euo pipefail
[ "${1:-}" = --help ] && { sed -n 2,5p "$0" | cut -c3-; exit 0; }
tree=$(cd "$(dirname "$0")/../.." && pwd)
out=${1:-$tree/tools/journeys/build/panelserve}
host=$tree/plugin/host
fingerprint=$tree/probe/components/board_fp
work=$(dirname "$out")
mkdir -p "$work"
# board_io_backlight_slot.h and setup_fields.inc are generated from the schema, and panel_config.c includes them.
python3 "$tree/tools/setupfields.py" write > /dev/null
# board_hold.h, board_ports.h and board_keys.h come from boards/*.yml, never by hand (tools/boardgen.py).
python3 "$tree/tools/boardgen.py" > /dev/null
# The store has to hold a whole setup line, which the plugin harness's 96 entries cannot: the same widening CI does.
sed 's/#define MAX_ENTRIES 96/#define MAX_ENTRIES 4096/' "$host/platform/fake_nvs.c" > "$work/fake_nvs_big.c"
cc -Wall -Wextra -Werror -pthread -o "$out" "$tree/tools/journeys/panel_console_serve.c" "$tree/tools/journeys/panel_glass.c" \
   "$tree/panel/main/panel_config.c" "$tree/panel/main/panel_boot.c" "$tree/panel/main/store_url.c" "$tree/panel/main/wake_line.c" \
   "$tree/panel/components/hex_text/hex_text.c" \
   "$tree/components/board_io/board_io_wake.c" "$tree/components/board_io/board_io_st7701.c" \
   "$tree/components/board_io/board_io_orient.c" "$tree/components/board_io/board_io_power.c" \
   "$tree/components/board_io/board_io_out.c" "$tree/components/board_io/board_io_part.c" \
   "$tree/panel/main/pixel_fix.c" "$tree/panel/main/pixel_strips.c" "$tree/panel/main/row_stretch.c" \
   "$tree/panel/main/part_attach.c" "$tree/panel/main/sensor_attach.c" \
   "$host/fakes/fake_cap_keep.c" "$host/platform/fake_uart.c" \
   "$host/core/host_shim.c" "$host/core/host_tasks.c" "$fingerprint/bfp_core.c" \
   -I"$tree/tools/journeys/shim" -I"$tree/lumilang-engine/lumilang/include" -I"$work" -I"$tree/panel/test" -I"$host/shim" -I"$host/core" -I"$host/fakes" -I"$host/platform" \
   -I"$tree/panel/main" -I"$fingerprint/include" -I"$tree/components/board_io/include" \
   -I"$tree/panel/components/hex_text/include" -I"$tree/panel/components/plug/include" \
   -I"$tree/plugin/caps/cap_keep/include" -lm
echo "panelserve: $out"
