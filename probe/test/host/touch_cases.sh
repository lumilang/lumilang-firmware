#!/bin/sh
# HW-123: the I2C touch test against the binary $1 (the Makefile runs it on mutated binaries too, which must fail). SIM_TOUCH_PART names the one simulated part that answers.
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
MAP="lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320"
SIG="lamp map sig=10,11,12,46,4,5,-1"
run() {   # PART NEEDLES TOUCH-WORDS: the transcript must hold every needle
    part=$1; needles=$2; shift 2
    SIM_TOUCH_PART=$part SIM_TOUCH_MARK=1 $B console $T "$needles" "rail hold 15" "$MAP" "$SIG" "touch i2c sda=18 scl=17 $*" >/dev/null || { echo "touch: $part $* lacks $needles"; exit 1; }
}
refused() {   # PART NEEDLE TOUCH-WORDS: the transcript must not hold the needle
    part=$1; needle=$2; shift 2
    if SIM_TOUCH_PART=$part SIM_TOUCH_MARK=1 $B console $T "$needle" "rail hold 15" "$MAP" "$SIG" "touch i2c sda=18 scl=17 $*" >/dev/null; then echo "touch: $part $* holds $needle"; exit 1; fi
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
