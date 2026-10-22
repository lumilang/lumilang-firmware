#pragma once
/* @req HW-147 @req HW-69. The M5Stack Tab5's setup line as the board service sends it (tools/test_mksite.py holds it to the board file): the longest on file. */
static const char TAB5_LINE[] = "setup id=m5stack-tab5 ctrl=ST7123 bus=dsi w=720 h=1280 dw=0 sig=-1,22,-1,-1,-1,-1,-1 bl_low=0 blhz=5000 swap_xy=0 mirror_x=0 "
    "mirror_y=0 bgr=0 swap_bytes=0 invert=0 tsda=31 tscl=32 tctrl=ST7123 dmm=127 shape=rect rgb=70000000,2,40,40,2,8,220,0 dsi=2,1000,3,2500 "
    "exp=PI4IOE5V6408 expa=67 expbus=31,32 expio=-1,4,-1,5,-1,-1,-1 explow=10 expup=2 exhold=0x44:0:1 sdio=12,13,11,10,9,8,15 rotm=90 "
    "part=rx8130:touch:0x32:-,ina226:touch:0x41:-:5000:1:2";
