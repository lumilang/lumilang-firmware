#!/bin/sh
# HW-117: the listen step against the binary $1 (the Makefile runs it on a mutated binary too, which must fail). SIM_PRESS and SIM_RESET_AT script the fingers (world.c).
B=${1:-build/backtest}
T=t_display_s3_rail_bus
one() {   # PRESSES RESET_AT NEEDLES COMMAND...
    presses=$1; reset=$2; needles=$3; shift 3
    out=$(SIM_PRESS=$presses SIM_RESET_AT=$reset $B console $T "$needles" "$@") || { echo "$out"; exit 1; }
}
none() {   # PRESSES NEEDLE COMMAND...: the transcript must not hold NEEDLE
    presses=$1; needle=$2; shift 2
    if SIM_PRESS=$presses $B console $T "$needle" "$@" >/dev/null; then echo "listen: unexpected $needle"; exit 1; fi
}
none_reset() {   # RESET_AT NEEDLE COMMAND...: as none, with the board reset at RESET_AT
    reset=$1; needle=$2; shift 2
    if SIM_PRESS='14@1000+300,12@4000+300' SIM_RESET_AT=$reset $B console $T "$needle" "$@" >/dev/null; then echo "listen: unexpected $needle"; exit 1; fi
}
P='"t":"press"'
# a press, then two presses on different pins far apart (no encoder), then one button pressed twice
one '14@1000+300' '' "${P},\"pin\":14,\"level\":0,\"ms\":999}|${P},\"pin\":14,\"level\":1,\"ms\":1299}|\"pressed\":[14],\"encoder\":[],\"ms\":2000}|\"t\":\"tid\",\"tech\":\"B\",\"fired\":true,\"found\":\"14\",\"ms\":2000}|pulls_left=0" 'listen pins=auto ms=2000'
one '14@1000+300,12@3000+300' '' '"pressed":[12,14],"encoder":[],"ms":5000}|"found":"12,14"' 'listen pins=12,14 ms=5000'
one '14@1000+40,14@1080+40' '' '"pressed":[14],"encoder":[],' 'listen pins=12,14 ms=2000'
# a bounce: chatter for 8 ms is one edge when it settles, a 10 ms tap is none
one '14@1000+300~8' '' "${P},\"pin\":14,\"level\":0,\"ms\":1007}|\"pressed\":[14]" 'listen pins=14 ms=2000'
none '12@1500+10' '"pin":12' 'listen pins=12 ms=2000'
none '12@1500+10' '"fired":true' 'listen pins=12 ms=2000'
# an encoder pair: edges in turn on two pins, close together, and a slow alternation that is two buttons
one '14@1000+60,12@1020+60' '' '"pressed":[12,14],"encoder":[[12,14]]' 'listen pins=12,14 ms=2000'
one '14@1000+330,12@1300+400' '' '"pressed":[12,14],"encoder":[]' 'listen pins=12,14 ms=2000'
one '14@1000+500,12@1020+800' '' '"pressed":[12,14],"encoder":[]' 'listen pins=12,14 ms=2000'
# RESET mid-listen: no closing line for the interrupted listen and the next one hears what comes after
one '14@1000+300,12@4000+300' 1500 'the board reset|"pressed":[12],"encoder":[]|pulls_left=0' 'listen pins=12,14 ms=3000' 'listen pins=12,14 ms=3000'
none_reset 1500 '"pressed":[14]' 'listen pins=12,14 ms=3000' 'listen pins=12,14 ms=3000'
# BOOT is pin 0, a strap: heard like any pin, flagged on its line
one '0@1000+300' '' "${P},\"pin\":0,\"level\":0,\"ms\":999,\"strap\":true}|\"pressed\":[0],\"encoder\":[],\"ms\":2000}|\"fired\":true,\"found\":\"0\",\"ms\":2000}" 'listen pins=auto ms=2000'
none '14@1000+300' '"strap"' 'listen pins=14 ms=2000'
# pins=auto holds exactly the pins the probe does not reserve; a reserved pin named is refused before any pin is touched
one '' '' '"pins":[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,21,38,39,40,41,42,45,46,47,48],"pressed":[]' 'listen pins=auto ms=500'
one '' '' 'GPIO 19 is reserved|GPIO 43 is reserved|GPIO 27 is reserved|usage: listen|hal_drives=0' 'listen pins=14,19' 'listen pins=43' 'listen pins=27,14' 'listen pins=x' 'listen' 'listen pins=14 ms=100' 'listen pins=60'
# a pin that does not rest while the pull-up settles is left out
one '13@0+100000~100' '' '"pins":[12,14],"pressed":[],' 'listen pins=12,13,14 ms=1000'
none '13@0+100000~100' '"pin":13' 'listen pins=12,13,14 ms=1000'
echo "listen cases: ok"
