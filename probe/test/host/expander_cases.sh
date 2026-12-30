#!/bin/sh
# HW-152: the staged map's expander lines against the binary $1 (the Makefile runs it on a mutated binary too, which must fail).
# expander_ops= is what board_io_expander_lines.c asked of the simulated chips, in order (simhw.c).
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
BASE='lamp map id=x ctrl=ST7789 bus=i80 w=170 h=320 dw=8 exp=PI4IOE5V6408 expa=67 expbus=1,2'
PINS='lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48'
one() {   # NEEDLES COMMAND...
    needles=$1; shift
    out=$($B console $T "$needles" "$@") || { echo "$out"; exit 1; }
}
none() {   # NEEDLE COMMAND...: the transcript must not hold NEEDLE
    needle=$1; shift
    if $B console $T "$needle" "$@" >/dev/null; then echo "expander: unexpected $needle"; exit 1; fi
}
# The Tab5's order: chip, backlight dark, the second chip's hold, power, reset low then released, panel up and lit, then all undone.
one 'expander_ops=bus:1/2 open:4@0x43 0x43.P3=0 open:4@0x44 0x44.P0=1 0x43.P2=1 0x43.P4=0 0x43.P4=1 0x43.P3=1 0x43.P3=0 0x43.P2=0 close:0x44 close:0x43 bus:closed
|"t":"panel","board":"x"|"up":true' \
    "$BASE" 'lamp map expio=3,4,2,-1,-1,-1,-1 explow=2 exhold=0x44:0:1' "$PINS" 'lamp white=1 hold=1000'
# A reset the board says is active high; a role released to the pull-up where expup says so.
one 'expander_ops=bus:1/2 open:4@0x43 0x43.P3=0 0x43.P4=1 0x43.P4=0 0x43.P3=1 0x43.P3=0 close:0x43 bus:closed' \
    "$BASE" 'lamp map expio=3,4,-1,-1,-1,-1,-1 explow=0' "$PINS" 'lamp white=1 hold=1000'
one 'expander_ops=bus:1/2 open:4@0x43 0x43.P3=0 0x43.P4=0 0x43.P4=up 0x43.P3=1' \
    "$BASE" 'lamp map expio=3,4,-1,-1,-1,-1,-1 explow=2 expup=2' "$PINS" 'lamp white=1 hold=1000'
# HW-161: each chip board_io gained is opened by the probe's lamp through the same lines module (kinds: TCA9554 2, XL9535 3, AW9523 5, PCF8574 6,
# CH32V003 7, MCP23017 8, M5IOE1 9, M5PM1 10).
for chip in 'PCA9557 24 open:2@0x18 0x18' 'XL9555 32 open:3@0x20 0x20' 'AW9523 88 open:5@0x58 0x58' 'PCF8574 33 open:6@0x21 0x21' \
            'CH32V003 36 open:7@0x24 0x24' 'MCP23017 34 open:8@0x22 0x22' 'M5IOE1 79 open:9@0x4f 0x4f' 'M5PM1 110 open:10@0x6e 0x6e'; do
    set -- $chip
    one "expander_ops=bus:1/2 $3 $4.P3=0 $4.P4=0 $4.P4=1 $4.P3=1" \
        "lamp map id=x ctrl=ST7789 bus=i80 w=170 h=320 dw=8 exp=$1 expa=$2 expbus=1,2" 'lamp map expio=3,4,-1,-1,-1,-1,-1 explow=2' "$PINS" 'lamp white=1 hold=1000'
done
# HW-161: the STC8H1K28 helper (kinds 11 and 12) through the same lines module: its backlight line dark, its touch line held then released, lit.
one 'expander_ops=bus:15/16 open:12@0x30 0x30.P0=0 0x30.P1=0 0x30.P1=1 0x30.P0=1' \
    'lamp map id=x ctrl=ST7789 bus=i80 w=170 h=320 dw=8 exp=STC8H1K28-V1.3 expa=48 expbus=15,16' 'lamp map expio=0,-1,-1,1,-1,-1,-1' "$PINS" 'lamp white=1 hold=1000'
# No expander named: the lines module is not started and the GPIO backlight is driven as before.
one 'expander_ops=none|"asked":"","drove":[],' 'lamp map id=x ctrl=ST7789 bus=i80 w=170 h=320 dw=8' "$PINS" 'lamp white=1 hold=1000'
# Without explow the resets are active low, as the panel assumes.
one 'expander_ops=bus:1/2 open:4@0x43 0x43.P4=0 0x43.P4=1' "$BASE" 'lamp map expio=-1,4,-1,-1,-1,-1,-1' "$PINS" 'lamp white=1 hold=1000'
# The draw step brings the same map up and takes it down.
one 'expander_ops=bus:1/2 open:4@0x43 0x43.P3=0 0x43.P3=1 0x43.P3=0 close:0x43 bus:closed' \
    "$BASE" 'lamp map expio=3,-1,-1,-1,-1,-1,-1' "$PINS" 'draw blue hold=1000'
# An ST7701 whose init bus is on expander pins is sent its init there (HW-89), as the panel does; with a pin missing it is not, and said.
RGB='lamp map id=st7701x ctrl=ST7701 bus=rgb w=480 h=480 dw=16 exp=PI4IOE5V6408 expa=67 expbus=1,2'
RGBPINS='lamp map sig=41,40,39,42,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45'
RGBTIMING='lamp map rgb=15000000,48,40,40,1,31,13,8'
one '"t":"init","id":"st7701x","controller":"ST7701","via":"expander","ops":36|expander_ops=bus:1/2 open:4@0x43 0x43.P3=0 0x43.P5=1 0x43.P6=0 0x43.P5=0 0x43.P6=0 0x43.P7=0 0x43.P6=1' \
    "$RGB" "$RGBPINS" "$RGBTIMING" 'lamp map expio=3,-1,-1,-1,5,6,7' 'draw bars hold=1000'
one '"note":"no init sequence was sent' "$RGB" "$RGBPINS" "$RGBTIMING" 'lamp map expio=3,-1,-1,-1,5,6,-1' 'draw bars hold=1000'
# HW-201: CS on the expander, SCK and SDA on GPIOs: the init goes out over the mix, CS toggled on the chip.
one '"t":"init","id":"st7701x","controller":"ST7701","via":"expander","ops":36|0x43.P5=0 0x43.P5=1' \
    "$RGB" "$RGBPINS" "$RGBTIMING" 'lamp map expio=3,-1,-1,-1,5,-1,-1 ispi=-1,12,13' 'draw bars hold=1000'
# A chip that does not answer: said, the panel not driven, the frame failed, the pair given back.
if ! SIM_EXPANDER_ABSENT=1 $B console $T 'did not start - the panel behind it is not driven|"white":"failed"|expander_ops=bus:1/2 open:0x43:absent bus:closed' "$BASE" 'lamp map expio=3,4,2,-1,-1,-1,-1' "$PINS" 'lamp white=1 hold=1000' >/dev/null; then echo "expander: an absent chip is not reported"; exit 1; fi
if SIM_EXPANDER_ABSENT=1 $B console $T '"up":true' "$BASE" 'lamp map expio=3,4,2,-1,-1,-1,-1' "$PINS" 'lamp white=1 hold=1000' >/dev/null; then echo "expander: a panel came up behind an absent chip"; exit 1; fi
# Refusals: the expander's pair on flash pins is not driven; a bad list or hold text is not staged.
one 'refused: the map'"'"'s expander bus GPIO 31 is reserved|expander_ops=none' 'lamp map id=x ctrl=ST7789 bus=i80 w=170 h=320 dw=8 exp=PI4IOE5V6408 expa=67 expbus=31,32' 'lamp map expio=3,4,2,-1,-1,-1,-1' "$PINS" 'lamp white=1 hold=1000'
one 'lamp map refused expio: a list out of range|lamp map refused exhold: exhold is 0xAA:P:L pairs|lamp map refused expa: a size or data width out of range' \
    "$BASE" 'lamp map expio=16' 'lamp map exhold=zz' 'lamp map expa=200'
one '"pins":[1,2,5,6,7,8,9,39,40,41,42,45,46,47,48]' "$BASE" "$PINS"
one 'GPIO 1 is a pin the map uses' "$BASE" "$PINS" 'lamp pins=1:1 white=1'
# A touch part on the expander's own pair shares its bus, and a CH422G's 0x38 is not sent FT5x06 reads.
SIM_TOUCH_MARK=1 $B console $T 'bus:18/17 open:4@0x43 0x43.P3=0 0x43.P3=1 bus:18/17:again 0x43.P3=0 close:0x43 bus:closed|"outcome":"passed"' \
    'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 exp=PI4IOE5V6408 expa=67 expbus=18,17' 'lamp map sig=10,11,12,46,4,5,-1 expio=3,-1,-1,-1,-1,-1,-1' 'touch i2c sda=18 scl=17 ctrl=FT6336' >/dev/null || { echo "expander: a touch on the expander's pair"; exit 1; }
# HW-159: the touch test's own bus (no expander on its pair) opens with the glitch filter of 7 it has always had.
one 'bus:8/9:glitch7' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=8 scl=9 ctrl=FT6336'
one 'touch not tried: 0x38 belongs to the CH422G on this bus|"outcome":"untestable"' \
    'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 exp=CH422G expa=36 expbus=18,17' 'lamp map sig=10,11,12,46,4,5,-1 expio=3,-1,-1,-1,-1,-1,-1' 'touch i2c sda=18 scl=17 ctrl=FT6336'
# A bring-up that stops after the chip started gives it back, since the touch step never calls down.
if ! SIM_BUS_FAIL=1 $B console $T 'spi bus refused these pins|"outcome":"untestable","cause":"other"|expander_ops=bus:18/17 open:4@0x43 0x43.P3=0 0x43.P3=0 close:0x43 bus:closed' \
    'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 exp=PI4IOE5V6408 expa=67 expbus=18,17' 'lamp map sig=10,11,12,46,4,5,-1 expio=3,-1,-1,-1,-1,-1,-1' 'touch i2c sda=18 scl=17 ctrl=FT6336' >/dev/null; then echo "expander: a failed bring-up leaves the chip up"; exit 1; fi
echo "expander cases: ok"
