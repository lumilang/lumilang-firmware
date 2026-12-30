#!/bin/sh
# HW-98 @req HW-228 @req HW-251: an SSD1683, UC8179, JD79676 or colour e-paper map draws one picture through the shared driver, against the binary $1 (the Makefile runs it on a mutated binary too, which must fail).
B=${1:-build/backtest}
T=t_display_s3_rail_hypothesis
SSD='lamp map id=nm-epd-420 ctrl=SSD1683 bus=spi w=400 h=300'
SSD_PINS='lamp map sig=2,1,-1,46,4,5,-1,6'
UC='lamp map id=trmnl-og-75 ctrl=UC8179 bus=spi w=800 h=480'
UC_PINS='lamp map sig=7,9,-1,12,10,13,-1,4'
JD='lamp map id=seeed_ee05_213_bwry ctrl=JD79676 bus=spi w=128 h=250'
JD_PINS='lamp map sig=7,9,-1,44,10,38,-1,4'
NL='
'
one() {   # ENVIRONMENT ANSWERS NEEDLES COMMAND...: every needle is in the transcript
    environment=$1; answers=$2; needles=$3; shift 3
    out=$(env $environment SIM_ANSWERS=$answers $B console $T "$needles" "$@") || { echo "$out"; exit 1; }
}
none() {   # ENVIRONMENT ANSWERS NEEDLE COMMAND...: the transcript must not hold NEEDLE
    environment=$1; answers=$2; needle=$3; shift 3
    if env $environment SIM_ANSWERS=$answers $B console $T "$needle" "$@" >/dev/null; then echo "epd: unexpected $needle"; exit 1; fi
}
# One picture each, one refresh each: the squares, bars and stripes where the frame puts them (white pixels, top left, bottom right, edges along the first row).
one '' draw.corner=tl "\"pattern\":\"corner\",\"map\":\"nm-epd-420\",\"drawn\":true,\"answer\":\"tl\"|\"refreshes\":1|epd_frames=400x300:white=2304,tl=1,br=0,edges=1${NL}" "$SSD" "$SSD_PINS" 'draw corner hold=1000'
one '' draw.letter=ok "\"pattern\":\"letter\",\"map\":\"nm-epd-420\",\"drawn\":true,\"answer\":\"ok\"|epd_frames=400x300:white=21160,tl=0,br=0,edges=0${NL}" "$SSD" "$SSD_PINS" 'draw letter hold=1000'
one '' draw.corners=both "\"pattern\":\"corners\",\"map\":\"nm-epd-420\",\"drawn\":true,\"answer\":\"both\"|epd_frames=400x300:white=4608,tl=1,br=1,edges=1${NL}" "$SSD" "$SSD_PINS" 'draw corners hold=1000'
one '' draw.bars=garbled "\"pattern\":\"bars\",\"map\":\"nm-epd-420\",\"drawn\":true|epd_frames=400x300:white=60000,tl=0,br=1,edges=3${NL}" "$SSD" "$SSD_PINS" 'draw bars hold=1000'
one '' draw.stripes=ok "\"pattern\":\"stripes\",\"map\":\"nm-epd-420\",\"drawn\":true,\"answer\":\"ok\"|epd_frames=400x300:white=60000,tl=0,br=1,edges=15${NL}" "$SSD" "$SSD_PINS" 'draw stripes hold=1000'
one '' draw.corner=tl "\"t\":\"driver\",\"controller\":\"UC8179\",\"using\":\"uc8179\"|\"map\":\"trmnl-og-75\",\"drawn\":true,\"answer\":\"tl\"|epd_frames=800x480:white=2304,tl=1,br=0,edges=1${NL}" "$UC" "$UC_PINS" 'draw corner hold=1000'
# HW-228: a JD79676 frame is two bits a pixel, white 01 and black 00, and reads back as the same picture.
one '' draw.corner=tl "\"t\":\"driver\",\"controller\":\"JD79676\",\"using\":\"jd79676\"|\"map\":\"seeed_ee05_213_bwry\",\"drawn\":true,\"answer\":\"tl\"|epd_frames=128x250:white=2304,tl=1,br=0,edges=1${NL}" "$JD" "$JD_PINS" 'draw corner hold=1000'
# The question finds the panel gone and every pin let go, a power enable included.
one '' draw.corner=tl "draw.corner:panel=0:held=;|pins_left_driven=${NL}|\"drawn\":true" "$SSD" "$SSD_PINS" 'lamp map pwr=15:1' 'draw corner hold=1000'
none '' draw.corner=tl 'draw.corner:panel=1' "$SSD" "$SSD_PINS" 'draw corner hold=1000'
# A backlight pin a map names for an e-paper is never driven.
one '' draw.corner=tl "pins_ever_driven=1,2,4,5,46${NL}|\"drawn\":true" "$SSD" 'lamp map sig=2,1,-1,46,4,5,38,6' 'draw corner hold=1000'
# BUSY that never falls, or a callback that never comes: failed, nothing asked, nothing left held.
one SIM_EPD_STUCK=1 '' "\"pattern\":\"corner\",\"map\":\"nm-epd-420\",\"drawn\":\"failed\",\"answer\":null,\"mm\":-1,\"failed\":[],\"hold_ms\":1000,\"shown\":1|\"refreshes\":1|pins_left_driven=${NL}|asked_state=${NL}" "$SSD" "$SSD_PINS" 'draw corner hold=1000'
one SIM_EPD_SILENT=1 '' "\"drawn\":\"failed\",\"answer\":null|\"refreshes\":1|pins_left_driven=${NL}|asked_state=${NL}" "$SSD" "$SSD_PINS" 'draw corner hold=1000'
# Three refreshes a session, kept across `lamp map clear`; the fourth is refused, said, and spends nothing.
A=draw.corner=tl,draw.corner=tl,draw.corner=tl,draw.corner=tl
one '' $A '"refreshes":3|"t":"refused","id":"nm-epd-420","refreshes":3,"msg":"this session'"'"'s 3 e-paper refreshes are spent|"pattern":"corner","map":"nm-epd-420","drawn":"none","answer":null|epd_frames=400x300:white=2304,tl=1,br=0,edges=1 400x300:white=2304,tl=1,br=0,edges=1 400x300:white=2304,tl=1,br=0,edges=1'"${NL}" \
    "$SSD" "$SSD_PINS" 'draw corner hold=1000' 'draw corner hold=1000' 'lamp map clear' "$SSD" "$SSD_PINS" 'draw corner hold=1000' 'draw corner hold=1000'
# Fills have no e-paper form; they are refused before a pin moves.
one '' '' '"t":"refused","id":"nm-epd-420","refreshes":0,"msg":"an e-paper draws corner, corners, bars, stripes or letter|"pattern":"blue","map":"nm-epd-420","drawn":"none","answer":null|hal_drives=0'"${NL}"'|epd_frames='"${NL}" "$SSD" "$SSD_PINS" 'draw blue hold=1000'
# No lamp on an e-paper, and no panel without a BUSY pin: nothing driven.
one '' '' '"t":"lamp","asked":"","drove":[],"failed":[],"map":"nm-epd-420","white":"none","pwr":"","answer":null|hal_drives=0' "$SSD" "$SSD_PINS" 'lamp white=1 hold=1000'
one '' '' '"controller":"SSD1683","using":"none","why":"SSD1683 needs a BUSY pin and the map names none","drove":[]}|"pattern":"corner","map":"nm-epd-420","drawn":"none"|hal_drives=0' "$SSD" 'lamp map sig=2,1,-1,46,4,5,-1' 'draw corner hold=1000'
# No memory for the frame: said with the size, nothing drawn, no refresh spent.
one SIM_HEAP_MAX=10000 '' '"t":"err","msg":"no memory for the 15000-byte e-paper frame"|"drawn":"none"|"refreshes":0' "$SSD" "$SSD_PINS" 'draw corner hold=1000'
# @req HW-251. A colour glass draws bars through every ink it shows; two controllers need the board's row for the second chip select.
E1002='lamp map id=seeed_reterminal_e1002 ctrl=ED2208 bus=spi w=800 h=480'
E1004='lamp map id=seeed_reterminal_e1004 ctrl=T133A01 bus=spi w=1200 h=1600'
one '' '' "\"controller\":\"ED2208\",\"using\":\"epd_colour\"|\"map\":\"seeed_reterminal_e1002\",\"drawn\":true|epd_frames=800x480:inks=012345,white=63840,edges=5${NL}" "$E1002" 'lamp map sig=7,9,-1,10,11,12,-1,13' 'draw bars hold=1000'
one '' '' "\"map\":\"seeed_reterminal_e1004\",\"drawn\":true|epd_frames=1200x1600:inks=012345,white=320000,edges=5${NL}" "$E1004" 'lamp map sig=7,9,8,10,11,38,-1,13' 'draw bars hold=1000'
# HW-8: the second controller's select is the board row's (GPIO 2), an output as the map's own: read back, gentle, named and given back. No e-paper
# is driven at the panel's settings: its colours cannot be confirmed in three refreshes.
one '' draw.bars=rgbw "\"at\":\"gentle\",\"bus\":\"spi\",\"pclk_hz\":10000000,\"pads\":{\"5\":[2,7,9,10,11,38]}|pins_ever_driven=2,7,9,10,11,38${NL}|pins_ever_strong=${NL}|pins_left_driven=${NL}|pads_off_default=${NL}" "$E1004" 'lamp map sig=7,9,8,10,11,38,-1,13' 'draw bars hold=1000'
one '' draw.stripes=ok '"at":"firmware","msg":"an e-paper is shown gently only|"pattern":"letter","map":"nm-epd-420","drawn":"none","answer":null|"refreshes":1|pins_ever_strong='"${NL}" "$SSD" "$SSD_PINS" 'draw stripes hold=1000' 'draw letter hold=1000 at=firmware'
one '' '' "\"map\":\"soldered_inkplate_6color\",\"drawn\":true|epd_frames=600x448:inks=0123456,white=38528,edges=6${NL}" 'lamp map id=soldered_inkplate_6color ctrl=UC8159 bus=spi w=600 h=448' 'lamp map sig=10,23,-1,27,33,19,-1,32' 'draw bars hold=1000'
# The probe drives a colour glass no faster than its vendor's clock: the Inkplate 6COLOR's UC8159 at 2 MHz, as the panel does.
$B lcdtrace $T 'lamp map id=soldered_inkplate_6color ctrl=UC8159 bus=spi w=600 h=448' 'lamp map sig=10,23,-1,27,33,19,-1,32' 'draw bars hold=1000' | grep -q 'io_spi cs=27 dc=33 pclk_hz=2000000 ' || { echo "epd: the Inkplate 6COLOR is not driven at 2 MHz"; exit 1; }
one '' '' "\"map\":\"seeed_reterminal_e1002\",\"drawn\":true|epd_frames=800x480:inks=10,white=2304,edges=1${NL}" "$E1002" 'lamp map sig=7,9,-1,10,11,12,-1,13' 'draw corner hold=1000'
one '' '' '"t":"err","msg":"panel driver init failed"|"map":"nosuch","drawn":"failed"|epd_frames='"${NL}" 'lamp map id=nosuch ctrl=T133A01 bus=spi w=1200 h=1600' 'lamp map sig=7,9,8,10,11,38,-1,13' 'draw bars hold=1000'
echo "epd cases: ok"
