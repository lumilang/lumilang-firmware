#!/bin/sh
# @req HW-8. What a picture is driven at, against the backtest binary $1 (make drive-mutants runs it on mutated binaries too, which must
# fail): gentle until the ramps and the four colours were answered as drawn, then the panel's own strength and clock, on pins just read back.
# pins_ever_strong and pads_off_default are the fake GPIO's: pads ever driven above 5 mA, and pads not back at their reset strength.
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
MAP1='lamp map id=board ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1'
MAP2='lamp map sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48'
SPI1='lamp map id=board ctrl=ST7789 bus=spi w=170 h=320 pwr=15:1'
SPI2='lamp map sig=17,8,-1,18,7,5,38'   # GPIO 17 and 18 leave reset at 10 mA on an S3, every other pin here at 20
one() {   # NAME ANSWERS NEEDLES COMMAND...
    name=$1; answers=$2; needles=$3; shift 3
    out=$(SIM_ANSWERS=$answers $B console $T "$needles" "$@") || { echo "$out"; echo "drive: $name"; exit 1; }
}
# The five pictures of the confirmation, as separate words for a command line.
S='draw stripes hold=1000'; BLUE='draw blue hold=1000'; R='draw red hold=1000'; G='draw green hold=1000'; W='draw white hold=1000'
F='draw letter hold=1000 at=firmware'
AT='"pattern":"letter","map":"board","drawn":'
NONE="${AT}\"none\",\"answer\":null"
NOT_YET='have not all been answered as drawn on this wiring since boot'

# Gentle: every pad at 5 mA, the bus at 8 MHz, and all of it given back.
one 'a gentle i80 picture' '' '"t":"driving","map":"board","at":"gentle","bus":"i80","pclk_hz":8000000,"pads":{"5":[5,6,7,8,9,38,39,40,41,42,45,46,47,48]},"untested":[]|"at":"gentle","pclk_hz":8000000}|pins_left_driven=
|pins_ever_strong=
|pads_off_default=
' "$MAP1" "$MAP2" "$S"
one 'the slow setting' '' '"at":"slow","bus":"i80","pclk_hz":4000000,"pads":{"5":[|"at":"slow","pclk_hz":4000000}|pins_ever_strong=
' "$MAP1" "$MAP2" 'draw stripes at=slow hold=1000'
one 'an unknown setting' '' 'usage: draw bars|hal_drives=0' "$MAP1" "$MAP2" 'draw stripes at=strong hold=1000'
one 'the lamp' '' '"at":"gentle","bus":"i80","pclk_hz":8000000|pins_ever_strong=
' "$MAP1" "$MAP2" 'lamp white=1 hold=1000'

# The panel's settings: 20 MHz on i80, 40 MHz on SPI, each pad at its own reset strength, the rail's enable with them, all given back.
one 'the i80 panel settings' '' '"at":"firmware","bus":"i80","pclk_hz":20000000,"pads":{"20":[5,6,7,8,9,38,39,40,41,42,45,46,47,48]}|"at":"firmware","pclk_hz":20000000}|"opts":"ok,mirror_x,upside_down,mirror_y,turn_cw,turn_ccw,transpose,transpose_anti,none,unknown,garbled,none_of_these"|pins_ever_strong=5,6,7,8,9,15,38,39,40,41,42,45,46,47,48
|pads_off_default=
|pins_left_driven=
' "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" "$F"
one 'the SPI panel settings' draw.stripes=ok,draw.blue=blue,draw.red=red,draw.green=green,draw.white=white '"at":"gentle","bus":"spi","pclk_hz":8000000,"pads":{"5":[5,7,8,17,18,38]}|"at":"firmware","bus":"spi","pclk_hz":40000000,"pads":{"10":[17,18],"20":[5,7,8,38]}|pads_off_default=
' "$SPI1" "$SPI2" "$S" "$BLUE" "$R" "$G" "$W" "$F"

# Not before every one of the five was right, and no pin moves for the refusal.
one 'nothing answered' '' "$NOT_YET|$NONE|pins_ever_driven=
" "$MAP1" "$MAP2" "$F"
one 'four of the five' '' "$NOT_YET|$NONE|pins_ever_strong=
" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$F"
one 'a colour seen wrong' draw.red=blue "$NOT_YET|$NONE|pins_ever_strong=
" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" "$F"
one 'ramps broken up' draw.stripes=garbled "$NOT_YET|$NONE|pins_ever_strong=
" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" "$F"
one 'a yes taken back' draw.white=white,draw.white=grey "$NOT_YET|$NONE|pins_ever_strong=
" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" "$W" "$F"
one 'another pin' '' "$NOT_YET|$NONE" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" 'lamp map sig=8,9,7,6,16,38,-1' "$F"
one 'a colour flag keeps the yes' '' "${AT}true|\"at\":\"firmware\",\"pclk_hz\":20000000}" "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" 'lamp map mirror_x=1' "$F"
one 'slow is a yes as well' '' "${AT}true|\"at\":\"firmware\",\"pclk_hz\":20000000}" "$MAP1" "$MAP2" "$S at=slow" "$BLUE at=slow" "$R at=slow" "$G at=slow" "$W at=slow" "$F"
one 'half at each setting is none' '' "$NOT_YET|$NONE" "$MAP1" "$MAP2" "$S" "$BLUE" "$R at=slow" "$G at=slow" "$W at=slow" "$F"

# Right gently and broken up at the panel's settings: a fact of its own, and the wiring stays confirmed.
one 'broken up at the panel settings' draw.letter=garbled "${AT}true,\"answer\":\"garbled\"|\"obs\":{\"image.garbled\":true}|\"at\":\"firmware\"|\"pattern\":\"corners\",\"map\":\"board\",\"drawn\":true" \
    "$MAP1" "$MAP2" "$S" "$BLUE" "$R" "$G" "$W" "$F" 'draw corners hold=1000 at=firmware'

# A pin something else holds (GPIO 44 of this board is loaded): read back, let go, named, and nothing is drawn on the map.
H='t_epd_usb_loaded'
out=$($B console $H '"t":"contention","pin":44,"drove":0,"read":1|"t":"refused","id":"board","pin":44|"pattern":"stripes","map":"board","drawn":"failed","answer":null,"mm":-1,"failed":[44]|"at":"gentle","pclk_hz":0}|pins_left_driven=
|pins_ever_strong=
|pads_off_default=
' 'lamp map id=board ctrl=ST7789 bus=spi w=170 h=320 sig=17,8,-1,18,44,5,-1' "$S") || { echo "$out"; echo 'drive: a held pin'; exit 1; }

# A restart into the panel leaves no pad weak: a pin the bench command left driven is put back too.
out=$(SIM_PANEL_BESIDE=1 $B console $T '"t":"boot","to":"panel"|the board reset|pads_off_default=
' 'gpio force 21 1' 'boot panel') || { echo "$out"; echo 'drive: the restart into the panel'; exit 1; }
out=$($B console $T 'pads_off_default=21
' 'gpio force 21 1') || { echo "$out"; echo 'drive: the bench pin is not weak, so the case above shows nothing'; exit 1; }

# RGB: the map's own clock at the panel's settings, at most 16 MHz before; with no rgb= the panel's timing is not known, so it stays gentle.
YES=draw.stripes=ok,draw.blue=blue,draw.red=red,draw.green=green,draw.white=white
RGB1='lamp map id=board ctrl=EK9716BD3 bus=rgb w=800 h=480 dw=16'
RGB2='lamp map sig=41,40,39,42,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45'
RGB3='lamp map rgb=20000000,48,40,40,1,31,13,8'
one 'the RGB panel settings' $YES '"at":"gentle","bus":"rgb","pclk_hz":16000000,"pads":{"5":[1,2,3,|"at":"firmware","bus":"rgb","pclk_hz":20000000,"pads":{"20":[1,2,3,4,5,6,7,8,9,14,15,16,21,39,40,41,42,45,46,47,48]}|pads_off_default=
|pins_left_driven=
' "$RGB1" "$RGB2" "$RGB3" "$S" "$BLUE" "$R" "$G" "$W" "$F"
one 'the slow RGB setting' '' '"at":"slow","bus":"rgb","pclk_hz":8000000' "$RGB1" "$RGB2" "$RGB3" 'draw stripes hold=1000 at=slow'
one 'an RGB map with no timing' $YES "the map states no rgb= timing|$NONE|pins_ever_strong=
" "$RGB1" "$RGB2" "$S" "$BLUE" "$R" "$G" "$W" "$F"

# A pin the chip's table keeps (GPIO 36) cannot be read back: drawn gently as before, named, and never at the panel's strength
# (15 is the power enable, which was read back; 36 is the chip's own pad, whose strength is left as the chip set it).
one 'a pin that cannot be read back' $YES '"untested":[36]|cannot be read back, so it is not driven at the panel|"pattern":"letter","map":"board","drawn":"failed"|pins_ever_strong=15,36
' "$SPI1" 'lamp map sig=36,8,-1,18,7,5,38' "$S" "$BLUE" "$R" "$G" "$W" "$F"

# With no chip select the panel hears the read-back's clock, so it is one whole byte, 0x00 (NOP); with one it is a single edge.
one 'eight edges with no select' '' '10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:H@0,10:L@0,10:F@' \
    "$SPI1" 'lamp map sig=10,8,-1,-1,7,-1,-1' "$S"
one 'one edge with a select' '' '10:H@0,10:L@0,10:F@' "$SPI1" 'lamp map sig=10,8,-1,18,7,-1,-1' "$S" "$S"
echo "drive cases: ok"
