#!/bin/sh
# @req HW-68 @req HW-97. The QSPI branch against the backtest binary $1 (make qspi-mutants runs it on mutated binaries too, which must fail).
# lcdtrace is the esp_lcd calls the probe made; sig is sclk d0-d3 cs rst backlight, the order board_io_screen_open reads.
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
SIG=47,21,48,40,39,41,42,-1
drawn() {   # CONTROLLER SIG: the trace of a white screen on that QSPI map
    $B lcdtrace $T "lamp map id=amoled ctrl=$1 bus=qspi w=368 h=448" "lamp map sig=$2" 'lamp white=1 hold=1000'
}
has() {   # NAME NEEDLE
    case "$out" in *"$2"*) ;; *) echo "qspi: $1 lacks $2"; exit 1;; esac
}
out=$(drawn SH8601 $SIG) || { echo "qspi: SH8601 trace failed"; exit 1; }
has SH8601 'spi_bus sclk=47 quad=21,48,40,39'
has SH8601 'io_spi cs=41 dc=-1 pclk_hz=10000000 queue=4 mode=0 cmd_bits=32 param_bits=8 quad=1 done=0'
has SH8601 'panel_new driver=sh8601 reset=42 bgr=0 bits=16 quad=1 buffer=-1'
has SH8601 'draw_bitmap'
has SH8601 'spi_bus_free'
out=$(drawn AXS15231B $SIG) || { echo "qspi: AXS15231B trace failed"; exit 1; }
has AXS15231B 'mode=3 cmd_bits=32'
has AXS15231B 'panel_new driver=axs15231b'
out=$(drawn CO5300 $SIG) || { echo "qspi: CO5300 trace failed"; exit 1; }
has CO5300 'panel_new driver=co5300 reset=42 bgr=0 bits=16 quad=1'
# A bus with a data line unknown is not drawn (a half-known bus writes to the pins it does know), and a controller no QSPI driver speaks is refused.
$B console $T '"ready":false' 'lamp map id=a ctrl=SH8601 bus=qspi w=368 h=448' 'lamp map sig=47,21,48,-1,39,41,42,38' >/dev/null || { echo "qspi: a map missing d2 was taken as ready"; exit 1; }
$B console $T '"using":"none","why":"no driver for ST7789"' 'lamp map id=a ctrl=ST7789 bus=qspi w=240 h=320' "lamp map sig=$SIG" 'lamp white=1 hold=1000' >/dev/null || { echo "qspi: an SPI-only controller on a QSPI map was driven"; exit 1; }
