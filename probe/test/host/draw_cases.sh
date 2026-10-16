#!/bin/sh
# HW-111: every draw answer's observations, the follow-up cards and `again`, against the binary $1 (the Makefile runs it on a mutated binary too, which must fail).
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
MAP1='lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1'
MAP2='lamp map sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48'
one() {   # ANSWERS NEEDLES COMMAND...
    answers=$1; needles=$2; shift 2
    out=$(SIM_ANSWERS=$answers $B console $T "$needles" "$MAP1" "$MAP2" "$@") || { echo "$out"; exit 1; }
}
D='"t":"draw","pattern":"'
one '' "${D}red\",\"map\":\"lilygo_t_display_s3\",\"drawn\":true,\"answer\":\"red\",\"at\":null,\"mm\":-1,\"failed\":[],\"hold_ms\":1000,\"shown\":1,\"obs\":{\"colour.order\":\"rgb\",\"colour.inverted\":false,\"colour.byte_swapped\":false}" 'draw red hold=1000'
one '' "${D}red\",\"map\":\"lilygo_t_display_s3\",\"drawn\":true,\"answer\":\"blue\"|\"obs\":{\"colour.order\":\"unknown\",\"colour.inverted\":false}|${D}green\",\"map\":\"lilygo_t_display_s3\",\"drawn\":true,\"answer\":\"green\"|\"obs\":{\"colour.order\":\"bgr\",\"colour.byte_swapped\":false}" 'lamp map bgr=1' 'draw red hold=1000' 'draw green hold=1000'
one '' '"answer":"red","at":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{"colour.order":"rgb","colour.byte_swapped":true}' 'lamp map swap_bytes=1' 'draw green hold=1000'
one draw.red=cyan '"answer":"cyan"|"obs":{"colour.inverted":true}' 'draw red hold=1000'
one draw.red=other,draw.green=unknown '"obs":{"colour.order":"unknown"}|"answer":"unknown"|"obs":{"colour.order":"unknown","colour.byte_swapped":"unknown"}' 'draw red hold=1000' 'draw green hold=1000'
one draw.bars=inverted_bgr '"answer":"inverted_bgr"|"obs":{"colour.order":"bgr","colour.inverted":true}' 'draw bars hold=1000'
one draw.bars=unknown '"obs":{"colour.order":"unknown","colour.inverted":"unknown"}' 'draw bars hold=1000'
one draw.bars=garbled '"obs":{"image.garbled":true}' 'draw bars hold=1000'
one '' '"answer":"ok","at":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{"image.garbled":false,"data.line_stuck_low":null}' 'draw stripes hold=1000'
one draw.stripes=black,draw.stripes.at=7 '"opts":"1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,unknown"|"answer":"black","at":"7"|"obs":{"image.garbled":true,"data.line_stuck_low":6}' 'draw stripes hold=1000'
one draw.stripes=black,draw.stripes.at=16 '"at":"16"|"data.line_stuck_low":15}' 'draw stripes hold=1000'
one draw.stripes=black,draw.stripes.at=unknown '"at":"unknown"|"data.line_stuck_low":null}' 'draw stripes hold=1000'
one draw.stripes=reversed,draw.stripes.group=green '"opts":"blue,green,red,unknown,none_of_these"|"answer":"reversed","at":"green"|"obs":{"image.garbled":true}' 'draw stripes hold=1000'
one draw.stripes=halves '"answer":"halves"|"obs":{"image.garbled":true,"colour.byte_swapped":true}' 'draw stripes hold=1000'
one draw.stripes=unknown '"answer":"unknown","at":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":1,"obs":{}' 'draw stripes hold=1000'
one draw.stripes=again,draw.stripes=again,draw.stripes=ok '"answer":"ok","at":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":3,"obs":{"image.garbled":false' 'draw stripes hold=1000'
one draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again,draw.stripes=again \
    '"answer":null,"at":null,"mm":-1,"failed":[],"hold_ms":1000,"shown":8,"obs":{}' 'draw stripes hold=1000'
one draw.corners=right,draw.mm=unknown '"answer":"right","at":null,"mm":-1' 'draw corners hold=1000'
one '' '"opts":"tl,tr,bl,br,none,unknown,none_of_these"' 'draw corner hold=1000'
one '' 'usage: draw bars|red|green|stripes|corner|corners' 'draw wave'
echo "draw cases: ok"
