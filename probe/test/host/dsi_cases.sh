#!/bin/sh
# @req HW-154. The MIPI-DSI branch against the P4 binary $1 (make dsi-cases; the Makefile runs it on a mutated binary too, which must fail).
# expander_ops= is what board_io was asked, in order, the DSI open and close among it (simhw.c). SIM_REVISION=ADDRESS[:BYTE] answers the revision probe.
B=${1:-build/esp32p4/backtest}
T=t_display_s3_rail_hypothesis
TAB5='lamp map id=m5stack-tab5 ctrl=ST7123 bus=dsi w=720 h=1280 sig=-1,22 dsi=2,1000,3,2500'
TIMING='lamp map rgb=70000000,2,40,40,2,8,220,0'
LINES='lamp map exp=PI4IOE5V6408 expa=67 expbus=31,32 expio=-1,4,-1,5,-1,-1,-1 explow=10 expup=2'
HOLD='lamp map exhold=0x44:0:1'
one() {   # NEEDLES COMMAND...
    needles=$1; shift
    out=$($B console $T "$needles" "$@") || { echo "$out"; exit 1; }
}
none() {   # NEEDLE COMMAND...: the transcript must not hold NEEDLE
    needle=$1; shift
    if $B console $T "$needle" "$@" >/dev/null; then echo "dsi: unexpected $needle"; exit 1; fi
}
OPS='expander_ops=bus:31/32 open:4@0x43 open:4@0x44 0x44.P0=1 0x43.P4=0 0x43.P5=0 0x43.P4=up 0x43.P5=1 bus:31/32:again'
DOWN='close:0x44 close:0x43 bus:closed dsi:close'
# The Tab5's order: the expander lines, the revision on the touch bus they share, the DSI open, and all undone in reverse - the DSI first.
SIM_REVISION=0x55:3 one "\"picked\":\"ST7123 with its touch\"|$OPS dsi:open:ST7123@720x1280/2x1000/ldo3:2500/pclk70000000/sync2,40,40,2,8,220/rst-1 dsi:close close:0x44 close:0x43 bus:closed|\"t\":\"dsi\",\"controller\":\"ST7123\",\"lanes\":2,\"lane_mbps\":1000,\"ldo_channel\":3,\"ldo_mv\":2500,\"pclk_hz\":70000000,\"fb_bytes\":3686400|\"t\":\"panel\",\"board\":\"m5stack-tab5\",\"controller\":\"ST7123\",\"bus\":\"dsi\",\"size\":\"720x1280\",\"up\":true|pins_ever_driven=22" \
    "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
# The two other revisions replace the controller, the lane rate and the timing.
SIM_REVISION=0x55:1 one '"picked":"ST7121 with ST7123 touch"|dsi:open:ST7121@720x1280/2x965/ldo3:2500/pclk70000000/sync2,40,40,20,24,200/rst-1' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
SIM_REVISION=0x14 one '"picked":"ILI9881C with GT911"|dsi:open:ILI9881C@720x1280/2x1000/ldo3:2500/pclk60000000/sync40,140,40,4,20,20/rst-1|"t":"draw","pattern":"bars","map":"m5stack-tab5","drawn":true|"bus":"dsi"' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'draw bars hold=1000'
# Nothing answering is said and the map's own controller, link and timing are driven.
one '"picked":null,"msg":"none of its 3 panel revisions answered on sda 31 scl 32 - the map'"'"'s own ST7123 is driven|dsi:open:ST7123@720x1280/2x1000/ldo3:2500/pclk70000000/sync2,40,40,2,8,220/rst-1' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
# A board with a reset GPIO and no expander (no revision table either) is opened with that reset and no bus.
WS='lamp map id=waveshare-p4-7b ctrl=EK79007 bus=dsi w=1024 h=600 sig=27,26 dsi=2,900,3,2500'
WT='lamp map rgb=52000000,10,160,160,1,23,12,0'
# HW-8: only its reset and its backlight are pads; the lanes are a PHY at one clock. Weak first, at their reset strength after the yes.
SIM_ANSWERS=draw.stripes=ok,draw.blue=blue,draw.red=red,draw.green=green,draw.white=white one '"at":"gentle","bus":"dsi","pclk_hz":52000000,"pads":{"5":[26,27]}|"at":"firmware","bus":"dsi","pclk_hz":52000000,"pads":{"20":[26,27]}|"pattern":"letter","map":"waveshare-p4-7b","drawn":true|pads_off_default=
' "$WS" "$WT" 'draw stripes hold=1000' 'draw blue hold=1000' 'draw red hold=1000' 'draw green hold=1000' 'draw white hold=1000' 'draw letter hold=1000 at=firmware'
one 'expander_ops=dsi:open:EK79007@1024x600/2x900/ldo3:2500/pclk52000000/sync10,160,160,1,23,12/rst27 dsi:close|"roles","bus":"dsi","reset":27,"backlight":26' "$WS" "$WT" 'lamp white=1 hold=1000'
none '"t":"revision"' "$WS" "$WT" 'lamp white=1 hold=1000'
# A map without its link or its timing is not ready and drives nothing.
one '"ready":false,"why":"dsi"|expander_ops=none' 'lamp map id=x ctrl=ST7123 bus=dsi w=720 h=1280 sig=-1,22' "$TIMING" 'lamp white=1 hold=1000'
one '"ready":false,"why":"rgb"|expander_ops=none' "$TAB5" 'lamp white=1 hold=1000'
# A controller board_io has no DSI driver for is a result, and nothing is driven for it.
one '"controller":"ST7789","using":"none","why":"no DSI driver for ST7789","drove":[]|expander_ops=none' 'lamp map id=x ctrl=ST7789 bus=dsi w=720 h=1280 sig=-1,22 dsi=2,1000,3,2500' "$TIMING" 'lamp white=1 hold=1000'
# Less PSRAM than two frames: refused with the figures, the DSI never opened, the expander lines given back.
SIM_PSRAM_FREE=3000000 one '"bus":"dsi","fb_bytes":3686400,"psram_free":3000000|"white":"failed"|expander_ops=bus:31/32 open:4@0x43 open:4@0x44 0x44.P0=1 0x43.P4=0 0x43.P5=0 0x43.P4=up 0x43.P5=1 bus:31/32:again close:0x44 close:0x43 bus:closed' \
    "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
SIM_PSRAM_FREE=3000000 none 'dsi:open' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
# A panel that does not come up is said, and the lines are given back with no DSI close for what never opened.
SIM_DSI_FAIL=1 one 'did not come up over MIPI-DSI|"white":"failed"|dsi:open:ST7123@720x1280/2x1000/ldo3:2500/pclk70000000/sync2,40,40,2,8,220/rst-1 close:0x44 close:0x43 bus:closed' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
SIM_DSI_FAIL=1 none 'dsi:close' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
# @req HW-158. The id is found as lamp and draw both stage it (one map): spelled the other way round it picks the same revision; a name the id field cannot hold is refused and picks none.
OTHER=$(echo "$TAB5" | sed 's/id=m5stack-tab5/id=M5Stack_Tab5/')
SIM_REVISION=0x55:3 one '"picked":"ST7123 with its touch"|"t":"panel","board":"M5Stack_Tab5"' "$OTHER" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
SIM_REVISION=0x14 one '"picked":"ILI9881C with GT911"|"t":"draw","pattern":"bars","map":"M5Stack_Tab5","drawn":true' "$OTHER" "$TIMING" "$LINES" "$HOLD" 'draw bars hold=1000'
NO_ID=$(echo "$TAB5" | sed 's/id=m5stack-tab5 //')
LONG='lamp map id=m5stack-tab5-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'
SIM_REVISION=0x55:3 one 'refused id: a name too long or empty|"t":"panel","board":"sent"|dsi:open:ST7123' "$LONG" "$NO_ID" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
SIM_REVISION=0x55:3 none '"t":"revision"' "$LONG" "$NO_ID" "$TIMING" "$LINES" "$HOLD" 'lamp white=1 hold=1000'
# @req HW-194
# A Tab5 tapped in the glass's own frame (SIM_TOUCH_GLASS): the DSI picture takes none of the map's flags, so none turns the touch.
# The four turns as swap and mirror triples (0, 90, 180, 270 degrees) and each single flag; the first of them is the words the server sent a test Tab5.
GLASS_HITS='"outcome":"passed","cause":null,"cs":-1,"hits":[{"id":"top-left","hit":true,"x":24,"y":24,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"top-right","hit":true,"x":696,"y":24,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"bottom-left","hit":true,"x":24,"y":1256,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1},{"id":"bottom-right","hit":true,"x":696,"y":1256,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1}]'
for flags in 'swap_xy=1 mirror_x=1 mirror_y=0' 'swap_xy=0' 'swap_xy=1 mirror_y=1' 'mirror_x=1 mirror_y=1' 'swap_xy=1' 'mirror_x=1' 'mirror_y=1'; do
    SIM_TOUCH_PART=ST7123 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=720,1280 SIM_REVISION=0x55:1 one "$GLASS_HITS" "$TAB5" "$TIMING" "$LINES" "$HOLD" "lamp map $flags" 'touch i2c sda=31 scl=32 ctrl=ST7123' \
        || { echo "dsi: a tap in the glass's own frame misses its mark under $flags"; exit 1; }
done
# @req HW-107
# The reach on a DSI glass: dmm=127 is 11.6 px a millimetre, so 93 px. A finger at the centre misses every mark and then hits it; one offset past the reach misses all four.
SIM_TOUCH_PART=ST7123 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=720,1280 SIM_REVISION=0x55:1 SIM_TOUCH_TAPS='360,640;m;360,640;m;360,640;m;360,640;m' one \
    '"id":"top-left","hit":false,"x":360,"y":640|"id":"bottom-right","hit":false,"x":360,"y":640|"outcome":"passed"|"reach":93' "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp map swap_xy=0 dmm=127' 'touch i2c sda=31 scl=32 ctrl=ST7123'
SIM_TOUCH_PART=ST7123 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=720,1280 SIM_REVISION=0x55:1 SIM_TOUCH_OFFSET=150,0 one '"outcome":"failed"|"id":"bottom-right","hit":false,"x":846,"y":1256,"dx":150' \
    "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp map swap_xy=0 dmm=127' 'touch i2c sda=31 scl=32 ctrl=ST7123'
SIM_TOUCH_PART=ST7123 SIM_TOUCH_MARK=1 SIM_TOUCH_GLASS=720,1280 SIM_REVISION=0x55:1 SIM_TOUCH_OFFSET=150,0 none '"hit":true,"x"' \
    "$TAB5" "$TIMING" "$LINES" "$HOLD" 'lamp map swap_xy=0 dmm=127' 'touch i2c sda=31 scl=32 ctrl=ST7123'
echo "dsi cases: ok"
