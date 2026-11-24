#!/bin/sh
# HW-123: the I2C touch test against the binary $1 (and `p4` as $2: the same wiring on pins a P4 may drive) (the Makefile runs it on mutated binaries too, which must fail). SIM_TOUCH_PART names the one simulated part that answers.
B=${1:-build/backtest}
if [ "${2:-}" = p4 ]; then T=t_display_p4_rail; SDA=7; SCL=8; RAIL=20; else T=t_display_s3_rail_hypothesis; SDA=18; SCL=17; RAIL=15; fi
MAP="lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320"
SIG="lamp map sig=10,11,12,46,4,5,-1"
run() {   # PART NEEDLES TOUCH-WORDS: the transcript must hold every needle
    part=$1; needles=$2; shift 2
    SIM_TOUCH_PART=$part SIM_TOUCH_MARK=1 $B console $T "$needles" "rail hold $RAIL" "$MAP" "$SIG" "touch i2c sda=$SDA scl=$SCL $*" >/dev/null || { echo "touch: $part $* lacks $needles"; exit 1; }
}
refused() {   # PART NEEDLE TOUCH-WORDS: the transcript must not hold the needle
    part=$1; needle=$2; shift 2
    if SIM_TOUCH_PART=$part SIM_TOUCH_MARK=1 $B console $T "$needle" "rail hold $RAIL" "$MAP" "$SIG" "touch i2c sda=$SDA scl=$SCL $*" >/dev/null; then echo "touch: $part $* holds $needle"; exit 1; fi
}
# each I2C family opens through board_io, passes its four marks, and is not opened by a part of another family answering
for family in GT911 GT1151 CST328 AXS15231B CHSC6x ST7123 TT21100 FT5x06; do
    run "$family" "\"outcome\":\"passed\",\"cause\":null,\"cs\":-1,\"hits\":[{\"id\":\"top-left\",\"hit\":true|\"ctrl\":\"$family\"" "ctrl=$family"
    for other in GT1151 CST328; do
        [ "$other" = "$family" ] && other=TT21100
        run "$other" "\"outcome\":\"absent\",\"cause\":\"no_ack\",\"cs\":-1,\"hits\":[]" "ctrl=$family"
        refused "$other" '"outcome":"passed"' "ctrl=$family"
    done
done
# a GT911: the id it reads, 0x5D then 0x14 with no reset the board does not have, one reset only on the first try
run GT911 '"chip_id":911,"identified":true' ctrl=GT911
run 'GT911@0x14' '"outcome":"passed"|touch_i2c=GT911@0x5d reset=-1;GT911@0x14 reset=-1;' ctrl=GT911
run 'GT911@0x5d' '"outcome":"passed"|touch_i2c=GT911@0x5d reset=3;' ctrl=GT911 rst=3
run 'GT911@0x14' '"outcome":"passed"|touch_i2c=GT911@0x5d reset=3;GT911@0x14 reset=-1;' ctrl=GT911 rst=3
# the scan's address first, and the other only when it is silent; both answering stops at the first
run 'GT911@0x14,0x5d' '"outcome":"passed"|touch_i2c=GT911@0x14 reset=-1;' ctrl=GT911 addr=0x14
refused 'GT911@0x14,0x5d' 'GT911@0x14 reset=-1;GT911@0x5d' ctrl=GT911 addr=0x14
run 'GT911@0x5d' '"outcome":"passed"|touch_i2c=GT911@0x14 reset=-1;GT911@0x5d reset=-1;' ctrl=GT911 addr=0x14
run 'GT911@0x14,0x5d' '"outcome":"passed"|touch_i2c=GT911@0x5d reset=-1;' ctrl=GT911
# nothing answers: absent, and the same two tries
run 'GT911@0x77' '"outcome":"absent","cause":"no_ack"|touch_i2c=GT911@0x5d reset=-1;GT911@0x14 reset=-1;' ctrl=GT911
# no known I2C reader: a name nobody knows, and the SPI families the I2C path never opens
for name in GSL3680 XPT2046 STMPE610; do
    run FT5x06 "\"outcome\":\"untestable\",\"cause\":\"no_driver\",\"cs\":-1,\"hits\":[],\"ctrl\":\"$name\"|hal_drives=" "ctrl=$name"
done
# no name at all is the FT5x06, the commonest
run FT5x06 '"outcome":"passed"'
# the SPI parts: an STMPE610 opened through board_io on the display's bus at its chip select, and the XPT2046 sampled by board_io's command sequence
spi() {   # ENV-ASSIGNMENT NEEDLES TOUCH-WORDS: the transcript must hold every needle
    assign=$1; needles=$2; shift 2
    env $assign SIM_TOUCH_MARK=1 $B console $T "$needles" "rail hold $RAIL" "$MAP" "$SIG" "touch spi $*" >/dev/null || { echo "touch: spi $assign $* lacks $needles"; exit 1; }
}
spi_refused() {   # ENV-ASSIGNMENT NEEDLE TOUCH-WORDS: the transcript must not hold the needle
    assign=$1; needle=$2; shift 2
    if env $assign SIM_TOUCH_MARK=1 $B console $T "$needle" "rail hold $RAIL" "$MAP" "$SIG" "touch spi $*" >/dev/null; then echo "touch: spi $assign $* holds $needle"; exit 1; fi
}
spi SIM_TOUCH_PART=STMPE610@21 '"bus":"spi","outcome":"passed","cause":null,"cs":21,"hits":[{"id":"top-left","hit":true|"ctrl":"STMPE610","chip_id":-1,"identified":null' cs=21 ctrl=STMPE610
spi SIM_TOUCH_PART=STMPE610@21 '"bus":"spi","outcome":"untestable","cause":"no_answer","cs":22' cs=22 ctrl=STMPE610
spi SIM_TOUCH_PART=XPT2046@21 '"outcome":"untestable","cause":"no_answer","cs":21' cs=21 ctrl=STMPE610
spi_refused SIM_TOUCH_PART=XPT2046@21 '"outcome":"passed"' cs=21 ctrl=STMPE610
spi SIM_TOUCH_PART=GT911 '"outcome":"untestable","cause":"no_answer"' cs=21 ctrl=STMPE610
spi SIM_XPT_CS=21 '"bus":"spi","outcome":"passed","cause":null,"cs":21,"hits":[{"id":"top-left","hit":true,"x":23,"y":24,"raw_x":450,"raw_y":3744},{"id":"top-right","hit":true|"id":"bottom-right","hit":true,"x":215,"y":296' cs=21
spi 'SIM_XPT_CS=21 SIM_XPT_FIXED=1' '"bus":"spi","outcome":"failed","cause":null,"cs":21' cs=21
spi SIM_NOTHING=1 '"bus":"spi","outcome":"untestable","cause":"no_answer","cs":-1,"hits":[]' cs=21
# @req HW-194
# Where the controller takes the flags the picture took (an SPI panel): a finger on each mark at its place on the glass, read in the glass's own frame, lands in the mark's quadrant.
# The eight swap and mirror triples are the four turns (0, 90, 180, 270 degrees) and the single flags; SIM_TOUCH_GLASS is the map's w,h. A frame this thin puts a wrong maximum in a wrong quadrant.
THIN="lamp map id=lcd ctrl=ST7789 bus=spi w=100 h=400"
SPI_HITS='"outcome":"passed","cause":null,"cs":-1,"hits":[{"id":"top-left","hit":true,"x":24,"y":24,"raw_x":-1,"raw_y":-1},{"id":"top-right","hit":true,"x":76,"y":24,"raw_x":-1,"raw_y":-1},{"id":"bottom-left","hit":true,"x":24,"y":376,"raw_x":-1,"raw_y":-1},{"id":"bottom-right","hit":true,"x":76,"y":376,"raw_x":-1,"raw_y":-1}]'
for flags in 'swap_xy=0' 'swap_xy=1 mirror_y=1' 'mirror_x=1 mirror_y=1' 'swap_xy=1 mirror_x=1' 'swap_xy=1' 'mirror_x=1' 'mirror_y=1' 'swap_xy=1 mirror_x=1 mirror_y=1'; do
    SIM_TOUCH_PART=FT5x06 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=100,400 $B console $T "$SPI_HITS" "rail hold 15" "$THIN" "$SIG" "lamp map $flags" 'touch i2c sda=18 scl=17' >/dev/null \
        || { echo "touch: a tap in the glass's own frame misses its mark under $flags"; exit 1; }
done
