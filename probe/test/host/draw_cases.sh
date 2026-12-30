#!/bin/sh
# HW-111, HW-136: every draw answer's observations, the corners' follow-up card and `again`, against the binary $1 (the Makefile runs it on a mutated binary too, which must fail).
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
MAP1='lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1'
MAP2='lamp map sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48'
one() {   # ANSWERS NEEDLES COMMAND...
    answers=$1; needles=$2; shift 2
    out=$(SIM_ANSWERS=$answers $B console $T "$needles" "$MAP1" "$MAP2" "$@") || { echo "$out"; exit 1; }
}
D='"t":"draw","pattern":"'
R='","map":"lilygo_t_display_s3","drawn":true,"answer":"'
E='","mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{},"rgb565":'
# Each fill on the right map: its own colour named, one question each, nothing settled by the probe alone.
one '' "${D}blue${R}blue${E}|${D}red${R}red${E}|${D}green${R}green${E}|${D}white${R}white${E}" 'draw blue hold=1000' 'draw red hold=1000' 'draw green hold=1000' 'draw white hold=1000'
# The record keeps the drawn word and the flags it went out under (the byte swap only where a bus applies it).
one '' '"rgb565":31,"bus":"i80","bgr":1,"invert":0,"swap_bytes":0,"swap_applied":0' 'lamp map bgr=1' 'draw blue hold=1000'
one '' '"rgb565":63488,"bus":"i80","bgr":0,"invert":0,"swap_bytes":1,"swap_applied":1' 'lamp map swap_bytes=1' 'draw red hold=1000'
# The sim glass shows what each wrong flag would: the four colours the server derives from (SRV-80).
one '' "${D}blue${R}red${E}|${D}red${R}blue${E}|${D}green${R}green${E}|${D}white${R}white${E}" 'lamp map bgr=1' 'draw blue hold=1000' 'draw red hold=1000' 'draw green hold=1000' 'draw white hold=1000'
one '' "${D}blue${R}yellow${E}|${D}red${R}cyan${E}|${D}green${R}magenta${E}|${D}white${R}black${E}" 'lamp map invert=1' 'draw blue hold=1000' 'draw red hold=1000' 'draw green hold=1000' 'draw white hold=1000'
one '' "${D}blue${R}green${E}|${D}red${R}blue${E}|${D}green${R}red${E}|${D}white${R}white${E}" 'lamp map swap_bytes=1' 'draw blue hold=1000' 'draw red hold=1000' 'draw green hold=1000' 'draw white hold=1000'
# HW-136: on a serial bus swap_bytes=1 swaps the strip in software, as the panel's LVGL format does (the i80 peripheral flag did it already).
out=$($B console t_spi_colour "${D}blue${R}green${E}|${D}green${R}red${E}|${D}white${R}white${E}" 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=spi w=170 h=320 pwr=15:1' 'lamp map sig=8,9,-1,6,7,5,38' 'lamp map swap_bytes=1' \
    'draw blue hold=1000' 'draw green hold=1000' 'draw white hold=1000') || { echo "$out"; exit 1; }
one draw.blue=grey,draw.white=unknown "${D}blue${R}grey${E}|${D}white${R}unknown${E}" 'draw blue hold=1000' 'draw white hold=1000'
one '' '"opts":"black,white,grey,red,green,blue,cyan,magenta,yellow,other,unknown,none_of_these"' 'draw white hold=1000'
one '' "${D}stripes\",\"map\":\"lilygo_t_display_s3\",\"drawn\":true,\"answer\":\"ok\",\"mm\":-1,\"failed\":[],\"hold_ms\":1000,\"shown\":1,\"obs\":{\"image.garbled\":false}" 'draw stripes hold=1000'
one '' '"opts":"ok,garbled,dark,again,unknown,none_of_these"' 'draw stripes hold=1000'
one draw.stripes=garbled '"answer":"garbled"|"obs":{"image.garbled":true}' 'draw stripes hold=1000'
one draw.bars=inverted_bgr '"answer":"inverted_bgr"|"obs":{"colour.order":"bgr","colour.inverted":true}' 'draw bars hold=1000'
one draw.bars=unknown '"obs":{"colour.order":"unknown","colour.inverted":"unknown"}' 'draw bars hold=1000'
one draw.bars=garbled '"obs":{"image.garbled":true}' 'draw bars hold=1000'
one draw.stripes=unknown '"answer":"unknown","mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{}' 'draw stripes hold=1000'
one draw.stripes=again,draw.stripes=again,draw.stripes=ok '"answer":"ok","mm":-1,"failed":[],"hold_ms":1000,"shown":3,"obs":{"image.garbled":false' 'draw stripes hold=1000'
one draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again \
    '"answer":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":8,"obs":{}' 'draw stripes hold=1000'
one draw.corners=right,draw.mm=unknown '"answer":"right","mm":-1' 'draw corners hold=1000'
one '' '"opts":"tl,tr,bl,br,none,unknown,none_of_these"' 'draw corner hold=1000'
# HW-161: the F, its ten answers, and what each settles (the shape is a fact only when a turn was named).
one '' '"opts":"ok,mirror_x,upside_down,mirror_y,turn_cw,turn_ccw,transpose,transpose_anti,none,unknown,none_of_these"' 'draw letter hold=1000'
one draw.letter=ok '"pattern":"letter","map":"lilygo_t_display_s3","drawn":true,"answer":"ok"|"obs":{"image.shape":"ok"}' 'draw letter hold=1000'
one draw.letter=turn_ccw '"answer":"turn_ccw"|"obs":{"image.shape":"turn_ccw"}' 'draw letter hold=1000'
one draw.letter=none '"answer":"none","mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{}' 'draw letter hold=1000'
one draw.letter=unknown '"answer":"unknown","mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{}' 'draw letter hold=1000'
one '' 'usage: draw bars|stripes|blue|red|green|white|corner|corners|letter' 'draw wave'
# @req HW-107: on a round glass the corner squares are inside the circle (SIM_ROUND_GLASS ends the run otherwise), and the question says where.
export SIM_ROUND_GLASS=240
DISC='lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=240 h=240 dw=8 pwr=15:1 shape=round'
for pattern in corner corners; do
    $B console $T '"box":[36,36,168,168]|"drawn":true' "$DISC" "$MAP2" "draw $pattern hold=1000" >/dev/null || { echo "draw: $pattern on a round glass"; exit 1; }
done
unset SIM_ROUND_GLASS
echo "draw cases: ok"
