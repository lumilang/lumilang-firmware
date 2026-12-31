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
# a GT9271 is a GT911-family part: named GT911 by its controller name and identified by its id "9271"; an unknown id is not
export SIM_GT911_ID=9271
run GT911 '"outcome":"passed"|"ctrl":"GT9271","chip_id":9271,"identified":true' ctrl=GT9271
export SIM_GT911_ID=1158
run GT911 '"chip_id":-1,"identified":false' ctrl=GT911
unset SIM_GT911_ID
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
    run FT5x06 "\"outcome\":\"untestable\",\"cause\":\"no_driver\",\"cs\":-1,\"hits\":[],\"reach\":59,\"corrected\":null,\"ctrl\":\"$name\"|hal_drives=" "ctrl=$name"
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
spi SIM_XPT_CS=21 '"bus":"spi","outcome":"passed","cause":null,"cs":21,"hits":[{"id":"top-left","hit":true,"x":23,"y":24,"dx":-1,"dy":0,"misses":0,"raw_x":450,"raw_y":3744},{"id":"top-right","hit":true|"id":"bottom-right","hit":true,"x":215,"y":296,"dx":-1,"dy":0' cs=21
# HW-277: a light finger in the corner that reads weakest is a tap too, and the measurement prints every sample with its place
spi 'SIM_XPT_CS=21 SIM_XPT_LIGHT=1' '"bus":"spi","outcome":"passed","cause":null,"cs":21,"hits":[{"id":"top-left","hit":true,"x":23,"y":24' cs=21
spi 'SIM_XPT_CS=21 SIM_XPT_LIGHT=1' '"phase":"rest","cs":21,"s":[0,4095|"place":"none"|"phase":"light","cs":21,"s":[50,3995|"place":"top-left"|"phase":"normal"|"place":"middle"|"outcome":"untestable","cause":"other"' cs=21 press=1
spi 'SIM_XPT_CS=21 SIM_XPT_FIXED=1' '"bus":"spi","outcome":"failed","cause":null,"cs":21' cs=21
# @req HW-107: after the fit a tap is judged by its distance from the mark; the fit absorbs a share of a slip (50 px passes), the rest is the tap's residual (100 px leaves 67 against 59)
spi 'SIM_XPT_CS=21 SIM_XPT_SLIP=50' '"bus":"spi","outcome":"passed"|"id":"top-left","hit":true,"x":52,"y":24,"dx":28' cs=21
# @req HW-280: a passed test hands the fit on as the setup line's tcal; a failed one hands on none
spi SIM_XPT_CS=21 '"outcome":"passed"|"identified":null,"tcal":"368,1185,3821,2803,0"}' cs=21
spi 'SIM_XPT_CS=21 SIM_XPT_FIXED=1' '"outcome":"failed"|"tcal":null' cs=21
spi_refused SIM_XPT_CS=21 '"phase":"again"' cs=21
# @req HW-280: a slipped corner alone is asked again, once, and the fit is then the clean one; a corner that slips each time ends after two
spi 'SIM_XPT_CS=21 SIM_XPT_SLIP_ONCE=45' '"phase":"again","cs":21,"off":35,"limit":15}|GREEN square (top-left)|"outcome":"passed"|"id":"top-left","hit":true,"x":23,"y":24,"dx":-1,"dy":0|"tcal":"368,1185,3821,2803,0"' cs=21
asked_again() {   # ENV-ASSIGNMENT COUNT TOP-LEFT: how many corners are asked again, and how often the top-left one is asked in all (a needle no transcript holds prints it)
    seen=$(env $1 SIM_XPT_CS=21 SIM_TOUCH_MARK=1 $B console $T 'no such needle' "rail hold $RAIL" "$MAP" "$SIG" 'touch spi cs=21' 2>&1 || true)
    count="$(printf '%s\n' "$seen" | grep -c '"phase":"again"' || true) $(printf '%s\n' "$seen" | grep -c '"phase":"tap".*"top-left"' || true)"
    [ "$count" = "$2 $3" ] || { echo "touch: $1 asks $count corners again and the top-left in all, not $2 $3"; exit 1; }
}
asked_again SIM_XPT_SLIP_ONCE=45 1 2
asked_again SIM_XPT_SLIP=50 2 2
asked_again SIM_XPT_SLIP=0 0 1
# @req HW-280: a touch chip on SPI pins of its own is asked again and fitted the same way
if [ "$T" = t_display_s3_rail_hypothesis ]; then
    env SIM_XPT_CS=21 SIM_XPT_OWN=13,14,3 SIM_XPT_SLIP_ONCE=45 SIM_TOUCH_MARK=1 $B console $T '"bus":"own"|"phase":"again","cs":21|"outcome":"passed"|"tcal":"368,' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' \
        'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'touch spi cs=21 sck=13 mosi=14 miso=3' >/dev/null || { echo "touch: a chip on its own pins is not fitted as one on the display's"; exit 1; }
fi
# @req HW-280 @req HW-191: the fit is made in the panel's frame for the line's touch-only keys and mounting rotation: a mirrored key turns the counts round, a quarter mount exchanges the axes
spi_map() {   # MAP-WORDS NEEDLES
    env SIM_XPT_CS=21 SIM_TOUCH_MARK=1 $B console $T "$2" "rail hold $RAIL" "$MAP" "$SIG" "lamp map $1" 'touch spi cs=21' >/dev/null || { echo "touch: spi map $1 lacks $2"; exit 1; }
}
spi_map tmirror_x=1 '"outcome":"passed"|"tcal":"1188,371,3821,2803,0"'
spi_map rotm=90 '"outcome":"passed"|"tcal":"3821,2803,1188,371,1"'
spi 'SIM_XPT_CS=21 SIM_XPT_SLIP=100' '"bus":"spi","outcome":"failed"|"id":"top-left","hit":false,"x":91,"y":24,"dx":67|"id":"top-right","hit":true' cs=21
spi SIM_NOTHING=1 '"bus":"spi","outcome":"untestable","cause":"no_answer","cs":-1,"hits":[]' cs=21
# @req HW-194
# Where the controller takes the flags the picture took (an SPI panel): a finger on each mark at its place on the glass, read in the glass's own frame, lands in the mark's quadrant.
# The eight swap and mirror triples are the four turns (0, 90, 180, 270 degrees) and the single flags; SIM_TOUCH_GLASS is the map's w,h. A frame this thin puts a wrong maximum in a wrong quadrant.
THIN="lamp map id=lcd ctrl=ST7789 bus=spi w=100 h=400"
SPI_HITS='"outcome":"passed","cause":null,"cs":-1,"hits":[{"id":"top-left","hit":true,"x":24,"y":24,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"top-right","hit":true,"x":76,"y":24,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"bottom-left","hit":true,"x":24,"y":376,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"bottom-right","hit":true,"x":76,"y":376,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1}]'
for flags in 'swap_xy=0' 'swap_xy=1 mirror_y=1' 'mirror_x=1 mirror_y=1' 'swap_xy=1 mirror_x=1' 'swap_xy=1' 'mirror_x=1' 'mirror_y=1' 'swap_xy=1 mirror_x=1 mirror_y=1'; do
    SIM_TOUCH_PART=FT5x06 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=100,400 $B console $T "$SPI_HITS" "rail hold 15" "$THIN" "$SIG" "lamp map $flags" 'touch i2c sda=18 scl=17' >/dev/null \
        || { echo "touch: a tap in the glass's own frame misses its mark under $flags"; exit 1; }
done
# @req HW-107
# The reach: a tap within the square's half (24 px) and 6 mm of its centre is a hit, anywhere else a miss that leaves the square for another try; only the 20 s end a mark.
SIZED="lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 dmm=48"   # 400 px diagonal over 48 mm: 8.3 px/mm, reach 74 px
reach() {   # ENV-ASSIGNMENTS MAP NEEDLES TOUCH-WORDS: the transcript must hold every needle
    assign=$1; map=$2; needles=$3; shift 3
    env SIM_TOUCH_PART=${PART:-FT5x06} $assign SIM_TOUCH_MARK=1 $B console $T "$needles" "rail hold $RAIL" "$map" "$SIG" "touch i2c sda=$SDA scl=$SCL $*" >/dev/null || { echo "touch reach: $assign lacks $needles"; exit 1; }
}
reach_refused() {   # ENV-ASSIGNMENTS MAP NEEDLE TOUCH-WORDS: the transcript must not hold the needle
    assign=$1; map=$2; needle=$3; shift 3
    if env SIM_TOUCH_PART=${PART:-FT5x06} $assign SIM_TOUCH_MARK=1 $B console $T "$needle" "rail hold $RAIL" "$map" "$SIG" "touch i2c sda=$SDA scl=$SCL $*" >/dev/null; then echo "touch reach: $assign holds $needle"; exit 1; fi
}
CENTRE_THEN_MARK='SIM_TOUCH_TAPS=120,160;m;120,160;m;120,160;m;120,160;m'
for family in GT911 GT1151 CST328 AXS15231B CHSC6x ST7123 TT21100 FT5x06; do   # a finger at the centre misses each corner mark, then the mark is hit
    PART=$family reach "$CENTRE_THEN_MARK" "$SIZED" '"id":"top-left","hit":false,"x":120,"y":160|"id":"top-right","hit":false,"x":120,"y":160|"id":"bottom-left","hit":false,"x":120,"y":160|"id":"bottom-right","hit":false,"x":120,"y":160|"outcome":"passed"|"reach":74' "ctrl=$family"
done
reach "$CENTRE_THEN_MARK" "$SIZED" '"id":"top-left","hit":true,"x":24,"y":24,"dx":0,"dy":0,"misses":1|"id":"bottom-right","hit":true,"x":216,"y":296,"dx":0,"dy":0,"misses":1'
# a finger that stays at the centre never hits: each mark runs out its time, the test is failed, and no mark is hit
CENTRE_ALWAYS="SIM_TOUCH_TAPS=$(yes 120,160 | head -1100 | tr '\n' ';')"
reach "$CENTRE_ALWAYS" "$SIZED" '"outcome":"failed"|"id":"top-left","hit":false,"x":120,"y":160,"dx":96,"dy":136|"id":"bottom-right","hit":false,"x":120,"y":160,"dx":-96,"dy":-136,"misses":'
reach_refused "$CENTRE_ALWAYS" "$SIZED" '"hit":true,"x"'
# the edge of the reach: 74 px hits, 75 misses
reach 'SIM_TOUCH_OFFSET=74,0' "$SIZED" '"outcome":"passed"|"dx":74,"dy":0,"misses":0'
reach 'SIM_TOUCH_OFFSET=75,0' "$SIZED" '"outcome":"failed"|"hit":false,"x":99,"y":24,"dx":75'
reach 'SIM_TOUCH_OFFSET=45,45' "$SIZED" '"outcome":"passed"'   # 63.6 px along the diagonal
reach 'SIM_TOUCH_OFFSET=-55,-55' "$SIZED" '"outcome":"failed"'  # 77.8 px
# one offset every tap shares, past the reach, fails all four marks and reports where each landed
reach 'SIM_TOUCH_OFFSET=100,0' "$SIZED" '"outcome":"failed"|"id":"top-left","hit":false,"x":124,"y":24,"dx":100,"dy":0|"id":"top-right","hit":false,"x":316,"y":24|"id":"bottom-left","hit":false,"x":124,"y":296|"id":"bottom-right","hit":false,"x":316,"y":296,"dx":100'
reach_refused 'SIM_TOUCH_OFFSET=100,0' "$SIZED" '"hit":true,"x"'
# the pixels a millimetre takes: the width, else the diagonal, else 150 dpi
reach 'SIM_TOUCH_OFFSET=72,0' "lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 wmm=30 dmm=48" '"outcome":"passed"|"reach":72'
reach 'SIM_TOUCH_OFFSET=73,0' "lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320 wmm=30 dmm=48" '"outcome":"failed"'
reach 'SIM_TOUCH_OFFSET=59,0' "$MAP" '"outcome":"passed"|"reach":59'
reach 'SIM_TOUCH_OFFSET=60,0' "$MAP" '"outcome":"failed"'
# @req HW-107
# A controller wired to some other triple than the picture's (SIM_TOUCH_WIRING=SWAP,MX,MY,W,H): the taps, misses included, are read through the eight touch-only flips and the one that puts every tap on its mark is reported and the test passed.
SQUARE="lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=240 dmm=48"
# the picture's own flips come first (a map with swap_xy, mirror_x, mirror_y), so the controller's flips are the wiring turned over them
for picture in '0,0,0:' '1,1,0:swap_xy=1 mirror_x=1' '0,0,1:mirror_y=1' '1,0,0:swap_xy=1'; do
    for wiring in '0,0,0' '0,1,0' '0,0,1' '0,1,1' '1,0,0' '1,1,0' '1,0,1' '1,1,1'; do
        flips=$(echo "${picture%%:*} $wiring" | awk '{ split($1, p, ","); split($2, w, ","); s = (p[1] + w[1]) % 2; x = (p[2] + w[2]) % 2; y = (p[3] + w[3]) % 2;
            if (s + x + y == 0) printf "null"; else printf "{\"tswap_xy\":%d,\"tmirror_x\":%d,\"tmirror_y\":%d}", s, x, y }')
        map="$SQUARE"; [ -n "${picture#*:}" ] && map=$(echo "$SQUARE ${picture#*:}")
        reach "SIM_TOUCH_WIRING=$wiring,240,240" "$map" "\"outcome\":\"passed\"|\"corrected\":$flips"
        reach "SIM_TOUCH_WIRING=$wiring,240,240 SIM_TOUCH_OFFSET=12,8" "$map" "\"outcome\":\"passed\"|\"corrected\":$flips"
    done
done
# no flip explains a tap that is off by more than the reach, or one that is at the centre: the taps are reported and the test fails
reach 'SIM_TOUCH_WIRING=1,0,1,240,240 SIM_TOUCH_OFFSET=100,0' "$SQUARE" '"outcome":"failed"|"corrected":null'
reach "$CENTRE_ALWAYS SIM_TOUCH_WIRING=1,0,1,240,240" "$SQUARE" '"outcome":"failed"|"corrected":null'
reach 'SIM_TOUCH_OFFSET=100,0' "$SQUARE" '"outcome":"failed"|"corrected":null'
# @req HW-107: a line from the host while a mark waits ends the run, on a resistive panel too; without one the same run passes
reach 'SIM_TYPED_AT_MS=100' "$MAP" '"outcome":"untestable","cause":"stopped"'
reach_refused 'SIM_TYPED_AT_MS=100' "$MAP" '"outcome":"passed"'
# @req HW-107: a round glass (shape=round) has its marks inside the circle: SIM_ROUND_GLASS ends the run at a square with a corner outside it. The four
# marks still tell the axes and mirrors apart: a part wired each other way round is corrected as on a rectangle.
DISC="lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=240 shape=round dmm=46"
SIM_ROUND_GLASS=240 SIM_TOUCH_PART=FT5x06 reach '' "$DISC" '"outcome":"passed"|"id":"top-left","hit":true,"x":60,"y":60|"id":"bottom-right","hit":true,"x":180,"y":180'
for wiring in 1,0,0 0,1,0 0,0,1 1,1,0 1,0,1 0,1,1 1,1,1; do
    SIM_ROUND_GLASS=240 reach "SIM_TOUCH_WIRING=$wiring,240,240" "$DISC" '"outcome":"passed"|"corrected":{"tswap_xy"'
done
env SIM_ROUND_GLASS=240 SIM_XPT_CS=21 SIM_TOUCH_MARK=1 $B console $T '"outcome":"passed"|"id":"top-left","hit":true' "rail hold $RAIL" "$DISC" "$SIG" 'touch spi cs=21' >/dev/null \
    || { echo "touch: the resistive marks on a round glass"; exit 1; }
spi 'SIM_XPT_CS=21 SIM_TYPED_AT_MS=100' '"bus":"spi","outcome":"untestable","cause":"stopped","cs":21' cs=21
