# Host tests of the probe's console commands: the real firmware sources against idf/ stubs and a simulated board
# (truths.c), each command's transcript checked for the records the Makefile names.
#
#   make -C probe/test/host backtest      every console case (seconds); what CI runs
#   make -C probe/test/host golden        each profile's console against lumilang-tools' golden records (HW-34)
#   make -C probe/test/host golden-write  rewrite them there, for review and a lumilang-tools pull request
#   TARGET=esp32 builds the classic's own binary into build/esp32 (bfp_adc.c's calibration is compile-time)
#   TARGET=esp32p4 builds the P4's into build/esp32p4, for the MIPI-DSI cases (make dsi-cases, HW-154)

CC      ?= cc
MAIN    := ../../main
BOARD_IO := ../../../components/board_io
BFP     := ../../../components/board_fp
TARGET  ?= esp32s3
BUILD   := build$(if $(filter esp32,$(TARGET)),/esp32)$(if $(filter esp32p4,$(TARGET)),/esp32p4)
GOLDEN  := ../../../lumilang-tools/packages/board-fingerprint/fixtures/golden
GOLDEN_esp32s3 := fp_t_display_s3 fp_gt911_s3 fp_expander_s3
GOLDEN_esp32   := fp_esp32_classic
TARGET_FLAGS_esp32s3 := -DCONFIG_IDF_TARGET_ESP32S3=1 -DCONFIG_SPIRAM=1 -DCONFIG_SPIRAM_MODE_OCT=1
TARGET_FLAGS_esp32   := -DCONFIG_IDF_TARGET_ESP32=1
TARGET_FLAGS_esp32p4 := -DCONFIG_IDF_TARGET_ESP32P4=1 -DCONFIG_SPIRAM=1

FW_SRC  := $(MAIN)/flow.c $(MAIN)/logic.c $(MAIN)/fingerprint.c $(MAIN)/pinrace.c \
           $(MAIN)/handoff.c $(MAIN)/display.c $(MAIN)/pins.c $(MAIN)/console.c \
           $(MAIN)/probe_main.c $(MAIN)/rail.c $(MAIN)/i2cscan.c $(MAIN)/expander.c $(MAIN)/lamp.c $(MAIN)/xpt2046.c $(MAIN)/touch.c $(MAIN)/listen.c $(BFP)/bfp_core.c $(BFP)/bfp_adc.c $(BFP)/bfp_pin.c \
           $(addprefix $(BOARD_IO)/,board_io_select.c board_io_st7701.c board_io_bus.c board_io_panel.c board_io_sequences.c board_io_rgb.c board_io_touch.c board_io_touch_spi.c \
             board_io_orient.c board_io_power.c board_io_expander_map.c board_io_expander_lines.c board_io_init.c board_io_revision.c board_io_letter.c epd_colour.c)
SIM_SRC := ../race_model.c sim_rtos.c simhw.c world.c i2cbus.c simop.c truths.c backtest.c bfp_stub.c lcdread.c

COMMON  := -std=gnu11 -O1 -g -Iidf -I$(MAIN) -I$(BFP)/include -I$(BOARD_IO)/include -I$(BOARD_IO)/test -I.. -I. \
           -DCONFIG_IDF_TARGET='"$(TARGET)"' $(TARGET_FLAGS_$(TARGET))
# The board_io driver switches the probe's sdkconfig.defaults leaves on (HW-97).
SWITCH_SOURCES := $(BOARD_IO)/Kconfig ../../sdkconfig.defaults
# @req HW-288: the start-up record has its own host test (components/board_io/test/test_board_io_init_table.py); the simulated board has no such panel.
SWITCHES := $(filter-out -DCONFIG_BOARD_IO_INIT_TABLE=1,$(shell python3 ../../../tools/lcdgolden.py switches probe))
ifeq ($(SWITCHES),)
$(error tools/lcdgolden.py switches probe printed nothing: the probe would link no display driver)
endif
# @req CI-42. board_io_backlight_slot.h is not committed: written here, before a rule reads it; i2c_ranked.h is committed (lumilang-boards holds it to the catalogue).
HEADERS := $(shell python3 ../../../tools/firmware_headers.py write probe 2>&1 && python3 ../../../tools/i2c_priors.py header 2>&1 && echo written)
ifneq ($(lastword $(HEADERS)),written)
$(error the probe's derived headers were not written: $(HEADERS))
endif
FW_FLAGS  := $(COMMON) -DESP_PLATFORM -Wall -Wextra -Wno-unused-parameter $(SWITCHES)
# board_io's switches shape epd_panel_config_t, which the fake epd_panel_new reads (HW-251).
SIM_FLAGS := $(COMMON) $(filter -DCONFIG_BOARD_IO_%,$(SWITCHES)) -Wall -Wextra -Wno-unused-const-variable -Wno-unused-function \
             -Wno-missing-field-initializers

FW_OBJ  := $(patsubst %.c,$(BUILD)/fw/%.o,$(notdir $(FW_SRC)))
SIM_OBJ := $(patsubst %.c,$(BUILD)/sim/%.o,$(SIM_SRC)) $(BUILD)/sim/lcd_trace.o

.PHONY: all backtest qspi-mutants touch-mutants touch-frame-mutants draw-mutants epd-mutants expander-mutants layout-mutants dsi-cases dsi-mutants listen-mutants display-id-mutants golden golden-write clean

all: $(BUILD)/backtest

$(BUILD)/fw/%.o: $(MAIN)/%.c $(wildcard $(MAIN)/*.h) idf/idf_all.h | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/fw/%.o: $(BOARD_IO)/%.c $(SWITCH_SOURCES) | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/fw/%.o: $(BFP)/%.c | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/sim/%.o: %.c sim.h simop.h truths.h idf/idf_all.h $(MAIN)/panel_map.h | $(BUILD)/sim
	$(CC) $(SIM_FLAGS) -c $< -o $@
$(BUILD)/sim/lcd_trace.o: $(BOARD_IO)/test/lcd_trace.c $(BOARD_IO)/test/lcd_trace.h idf/idf_all.h | $(BUILD)/sim
	$(CC) $(SIM_FLAGS) -c $< -o $@
$(BUILD)/fw $(BUILD)/sim:
	mkdir -p $@

$(BUILD)/backtest: $(FW_OBJ) $(SIM_OBJ)
	$(CC) -o $@ $^ -lm

backtest: $(BUILD)/backtest drive-mutants touch-mutants touch-frame-mutants draw-mutants epd-mutants expander-mutants layout-mutants listen-mutants display-id-mutants qspi-mutants dsi-cases
	sh drive_cases.sh $(BUILD)/backtest
	sh draw_cases.sh $(BUILD)/backtest
	sh touch_cases.sh $(BUILD)/backtest
	sh qspi_cases.sh $(BUILD)/backtest
	sh expander_cases.sh $(BUILD)/backtest
# HW-154: only a P4 draws a MIPI-DSI map; any other chip refuses it before a pin or an expander line moves.
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"refused","id":"m5stack-tab5","bus":"dsi"|hal_drives=0|expander_ops=none' 'lamp map id=m5stack-tab5 ctrl=ST7123 bus=dsi w=720 h=1280 sig=-1,22 dsi=2,1000,3,2500' 'lamp map rgb=70000000,2,40,40,2,8,220,0' 'lamp white=1 hold=1000'
	sh epd_cases.sh $(BUILD)/backtest
	sh display_id_cases.sh $(BUILD)/backtest
	sh listen_cases.sh $(BUILD)/backtest
	python3 ../ask_size.py
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"rail","gpio":15,"level":1,"source":"asked","drove":true,"changed":[16,17,18]|"t":"i2c","sda":18,"scl":17,"addr":"0x15"' "rail 15" "rail hold 15" "i2c 18 17" "rail release"
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"rail","gpio":12,"level":1,"source":"asked","drove":true,"changed":[]' "rail 12"
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"step","group":"test","asked":"15:1","drove":[15],"hold_ms":50,"pairs":[[18,17]],"changed":[16,17,18],"came_back":[16,17,18],"returned":true,"kept_before":[-1],"kept_during":[1]|"t":"step","group":"control","asked":"12:1","drove":[12],"hold_ms":50,"pairs":[[18,17]],"changed":[],"came_back":[],"returned":true,"kept_before":[-1],"kept_during":[-1]' 'step pins=15:1 pairs=18/17 control=12'
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"caution","pin":0,"msg":"BOOT strap|"driving","pins":[0]|"straps":[0]|"asked":"0:1","drove":[0]|"t":"released"|GPIO 17 is one of the pairs to scan|usage: step' 'step pins=0:1' 'step pins=17:1 pairs=18/17' 'step pins=1,2,4,5,6,7,8,9,10'
	$(BUILD)/backtest console t_display_s3_rail_bus 'GPIO 27 is reserved, held or not a GPIO|GPIO 35 is reserved, held or not a GPIO|GPIO 43 is reserved, held or not a GPIO|GPIO 19 is reserved, held or not a GPIO|GPIO 20 is reserved, held or not a GPIO|GPIO 27 cannot be held|usage: step|hal_drives=0' 'step pins=27:1' 'step pins=35:1' 'step pins=43:1' 'step pins=19:1' 'step pins=20:1' 'rail hold 27' 'step pins=x:1'
# HW-116: GPIO 43/44 follow the measured console. Native USB alone measures and drives them with read-back; a UART0 line (a bridge) keeps them reserved; a load that beats 5 mA is reported and left alone.
	$(BUILD)/backtest console t_epd_usb '"con":{"u0":false,"usj":true}|43=H11|44=L00|"t":"rail","gpio":43,"level":1,"source":"asked","drove":true|"t":"rail","gpio":44,"level":0,"source":"asked","drove":true|"holding","pins":[43]|"released","what":"power rail","pins":[43]' 'fingerprint pins' 'rail 43' 'rail 44 low' 'rail hold 43' 'rail release'
	$(BUILD)/backtest console t_epd_bridge '43=R--|44=R--|"gpio":43,"level":1,"source":"asked","drove":false|GPIO 43 cannot be held|hal_drives=' 'fingerprint pins' 'rail 43' 'rail hold 43'
	! $(BUILD)/backtest console t_epd_bridge '"drove":true' 'rail 43' 'rail 44 low' >/dev/null
	$(BUILD)/backtest console t_epd_usb_loaded '44=H11|"t":"contention","pin":44,"drove":0,"read":1|"gpio":44,"level":0,"source":"asked","drove":false|GPIO 44 cannot be held|"holding","pins":[43]' 'fingerprint pins' 'rail 44 low' 'rail hold 44 low' 'rail hold 43' 'rail release'
# A line over UART0 reserves 43/44 again mid-session: the rail held on 43 before it is still released.
	$(BUILD)/backtest console t_epd_usb_then_bridge '"gpio":44,"level":1,"source":"asked","drove":true|"gpio":44,"level":0,"source":"asked","drove":false|"released","what":"power rail","pins":[43]' 'rail hold 43' 'rail 44' 'rail 44 low' 'rail release'
	! $(BUILD)/backtest console t_epd_usb_then_bridge 'pins_left_driven=4' 'rail hold 43' 'rail 44' 'rail 44 low' 'rail release' >/dev/null
	! $(BUILD)/backtest console t_epd_usb_loaded '"gpio":44,"level":0,"source":"asked","drove":true' 'rail 44 low' 'rail 44 low' >/dev/null
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"caution","pin":3|"t":"caution","pin":45|"t":"caution","pin":46|"holding","pins":[0],"level":1|"straps":[0]|"t":"released","what":"power rail","pins":[0]' 'step pins=3:1,45:0,46:1' 'rail hold 0' 'rail release'
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"xpt2046","phase":"begin"|"cs":[0]|"drove":[0,10,11]|"straps":[0]' 'xpt2046 sck=10 mosi=11 miso=12 cs=0'
	$(BUILD)/backtest console rst_gt911 '"rst":21,"int":0,"int_level":0,"selects":"0x5D","pulsed":true|"straps":[0]' 'touchrst rst=21 int=0 level=0 pair=8/9'
	sh layout_cases.sh $(BUILD)/backtest
	$(BUILD)/backtest console rst_gt911 '"confirmed":{"0x5D":"9110"}|"int_level":0,"selects":"0x5D","pulsed":true,"sda":8,"scl":9,"kept":1|"confirmed":{"0x14":"9110"}|"rst":14,"int":-1,"int_level":0,"selects":"none","pulsed":true,"sda":8,"scl":9,"kept":0' 'touchrst rst=21 int=16 level=0 pair=8/9' 'touchrst rst=21 int=16 level=1 pair=8/9' 'touchrst rst=14 pair=8/9'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"lamp","asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"lit"|"asked":"2:1","drove":[2],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"dark"|"ignored":"tsda"' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000' 'lamp pins=2:1 white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"","answer":"dark"|white needs a map|lamp map refused bus|GPIO 27 is reserved, held or not a GPIO|GPIO 8 is a pin the map uses|GPIO 38 is named twice|usage: lamp|GPIO 15 is a pin the map uses' 'lamp white=1' 'lamp map bus=mipi' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000' 'lamp pins=27:1' 'lamp pins=8:1 white=1' 'lamp pins=38:1,38:0' 'lamp pins=1,2,4,10,11,12,13,14,16' 'lamp map pwr=15:1' 'lamp pins=15:1 white=1'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"opts":"lit,dark,steady,again,none_of_these"|"asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"lit","hold_ms":3000,"blink_ms":1000,"shown":1|"answer":"dark","hold_ms":3000,"blink_ms":1000|pin_edges=2:H@0,2:F@550,2:H@1050,2:F@1550,2:H@2050|38:H@0,38:F@550,38:H@1050,38:F@1550,38:H@2050' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=3000 blink=1000' 'lamp pins=2:1 white=1 hold=3000 blink=1000'
	$(BUILD)/backtest console t_display_s3_lamp_on '"asked":"","drove":[],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"lit","hold_ms":3000,"blink_ms":1000|"asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"steady"|"asked":"","drove":[],"failed":[],"map":"","white":false,"pwr":"","answer":"lit","hold_ms":3000,"blink_ms":0,"shown":1' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp white=1 hold=3000 blink=1000' 'lamp pins=38:1 white=1 hold=3000 blink=1000' 'rail hold 15' 'lamp hold=3000'
	$(BUILD)/backtest console t_display_s3_lamp_low '"asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"dark"|"asked":"38:0","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"lit"|38:L@2419,38:F@2969,38:L@3469' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=3000 blink=1000' 'lamp pins=38:0 white=1 hold=3000 blink=1000'
	SIM_AGAIN=2 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"answer":"lit","hold_ms":1000,"blink_ms":1000,"shown":3' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000 blink=1000'
	SIM_AGAIN=9 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"answer":null,"hold_ms":1000,"blink_ms":1000,"shown":8,"ignored":"","straps":[0]|0:H@16000,0:F@16020' 'lamp pins=0:1 hold=1000 blink=1000'
	SIM_AGAIN=9 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"answer":null,"hold_ms":1000,"blink_ms":1000,"shown":8' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000 blink=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis 'blink needs pins or white|GPIO 27 is reserved, held or not a GPIO|usage: lamp [pins=G:L,... (at most 8)] [white=0|1] [hold=MS, 1000-60000] [blink=MS, 400-4000]|hal_drives=0' 'lamp blink=1000' 'lamp pins=27:1 blink=1000' 'lamp pins=38:1 blink=399' 'lamp pins=38:1 blink=4001'
	! $(BUILD)/backtest console t_display_s3_rail_hypothesis 'pin_edges=15:' 'draw bars' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'draw bars hold=1000' >/dev/null
	$(BUILD)/backtest console t_display_s3_rail_bus 'usage: xpt2046|GPIO 27 is reserved, held or not a GPIO|GPIO 19 is neither safe to drive nor input-only|"bus":"own","sck":10,"mosi":11,"miso":12,"cs":[13],"int":[14],"read_only":[],"drove":[13,10,11]|"cs":13,"s":[4095,4095,4095,4095]|"cs":13,"verdict":"silent"' 'xpt2046 cs=21' 'xpt2046 sck=27 mosi=13 miso=12 cs=21' 'xpt2046 sck=10 mosi=11 miso=19 cs=21' 'xpt2046 sck=10 mosi=11 miso=12 cs=13 int=14'
# HW-107: the touch test taps four marks and reports each hit with its coordinates; no part, no map, a controller this build cannot drive and a finger on the wrong place are results, never a pass.
	SIM_XPT_CS=21 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"spi","outcome":"passed","cause":null,"cs":21,"hits":[{"id":"top-left","hit":true,"x":23,"y":24,"dx":-1,"dy":0,"misses":0,"raw_x":450,"raw_y":3744},{"id":"top-right","hit":true|"id":"bottom-right","hit":true,"x":215,"y":296,"dx":-1,"dy":0' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch spi cs=21'
	SIM_XPT_CS=21 SIM_XPT_FIXED=1 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"spi","outcome":"failed","cause":null,"cs":21' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch spi cs=21'
# HW-40: a touch chip on SPI pins of its own is read on them under any display bus; half a bus and an STMPE610 there are never tried.
	SIM_XPT_CS=21 SIM_XPT_OWN=13,14,3 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"bus":"own","sck":13,"mosi":14,"miso":3,"cs":[21]|"t":"touch","bus":"spi","outcome":"passed","cause":null,"cs":21' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'touch spi cs=21 sck=13 mosi=14 miso=3'
	SIM_XPT_CS=21 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"untestable","cause":"other"' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch spi cs=21 sck=13 mosi=14'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"untestable","cause":"no_driver"' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch spi cs=21 sck=13 mosi=14 miso=3 ctrl=STMPE610'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"spi","outcome":"untestable","cause":"no_answer","cs":-1,"hits":[]' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch spi cs=21'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"spi","outcome":"untestable","cause":"map_unready"|hal_drives=0' 'touch spi cs=21'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"i2c","outcome":"untestable","cause":"no_driver","cs":-1,"hits":[]' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=GSL3680'
	SIM_TOUCH_MARK=1 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"touch","bus":"i2c","outcome":"passed","cause":null,"cs":-1,"hits":[{"id":"top-left","hit":true,"x":24,"y":24,"dx":0,"dy":0,"misses":0,"raw_x":-1,"raw_y":-1}' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=FT6336'
	! $(BUILD)/backtest console t_display_s3_rail_hypothesis 'outcome":"passed' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17' >/dev/null
	$(BUILD)/backtest console t_display_s3_rail_hypothesis 'usage: touch spi' 'touch' 'touch uart'
# HW-123: a scripted CST816 (reset, id at 0xA7, DisAutoSleep, polled frames). The id byte must agree with the variant named; no ACK is absent only where silence means absence; a clamped line is never absent.
	SIM_CST816=b6 SIM_TOUCH_MARK=1 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"passed","cause":null,"cs":-1,"hits":[{"id":"top-left","hit":true,"x":24,"y":24|"ctrl":"CST816D","chip_id":182,"identified":true|touch_i2c=reset=3;rx a7=b6;tx fe=01;rx a7=b6;rx 02 0100180018;' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816D rst=3'
	SIM_CST816=b6 SIM_TOUCH_MARK=1 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"passed"|"ctrl":"CST816S","chip_id":182,"identified":false' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816S rst=3'
	SIM_CST816=20 SIM_TOUCH_MARK=1 $(BUILD)/backtest console t_display_s3_rail_hypothesis '"ctrl":"CST816","chip_id":32,"identified":false' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=3'
	SIM_CST816=none $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"absent","cause":"no_ack","cs":-1,"hits":[],"reach":59,"corrected":null,"ctrl":"CST816","chip_id":-1,"identified":null|touch_i2c=reset=3;rx a7 nack;' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=3'
	SIM_CST816=none $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"untestable","cause":"no_answer"|touch the screen once to wake the controller' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816'
	! SIM_CST816=none $(BUILD)/backtest console t_display_s3_rail_hypothesis 'outcome":"absent' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816' >/dev/null
	SIM_CST816=none $(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"untestable","cause":"no_answer"' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=3'
	! SIM_CST816=none $(BUILD)/backtest console t_display_s3_rail_hypothesis 'outcome":"absent' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=3' >/dev/null
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"outcome":"untestable","cause":"no_driver","cs":-1,"hits":[],"reach":59,"corrected":null,"ctrl":"GSL3680","chip_id":-1,"identified":null|hal_drives=' 'rail hold 15' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=10,11,12,46,4,5,-1' 'touch i2c sda=18 scl=17 ctrl=GSL3680'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis 'touch refused: GPIO 17 cannot be the reset|touch refused: GPIO 27 cannot be the reset' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=17' 'touch i2c sda=18 scl=17 ctrl=CST816 rst=27'
	needle=$$(python3 -c 'import json; r = json.load(open("../vectors/primitives.json"))["hello"]["record"]; print(json.dumps(r, separators=(",", ":"))[1:-1])') && $(BUILD)/backtest console t_display_s3_rail_bus "$$needle" 'hello'
	$(BUILD)/backtest console t_display_s3_rail_bus '"touch":"held","int":16,"int_edges":|"confirmed":{"0x15":"b5"}|int is one of them' 'rail hold 15' 'i2cscan 18 17 touch=1 int=16' 'i2cscan 18 17 touch=1 int=18'
	$(BUILD)/backtest console t_display_s3_rail_bus '"sda":19,"scl":20,"outcome":"reserved"|"sda":18,"scl":17,"outcome":"clamped","low":"clamp"|"t":"i2c_sweep","scanned":7,"refused":13,"answering":0' 'i2c'
	$(BUILD)/backtest console t_display_s3_native_usb '"sda":19,"scl":20,"outcome":"reserved","skipped":"native_usb_console"|"sda":19,"scl":45,"outcome":"reserved","skipped":"native_usb_console"|"sda":18,"scl":17,"outcome":"clamped"|"t":"i2c_sweep","scanned":7,"refused":13,"answering":0|i2cscan refused: native_usb_console' 'i2c' 'i2cscan 20 21'
	! $(BUILD)/backtest console t_display_s3_uart_bridge '"skipped"' 'i2c' 'i2cscan 20 21' >/dev/null
	$(BUILD)/backtest console t_display_s3_uart_bridge '"t":"i2cscan","sda":19,"scl":20,"outcome":"ok"|"t":"i2cscan","sda":19,"scl":45,"outcome":"ok"' 'i2c'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"pattern":"bars","map":"lilygo_t_display_s3","drawn":true,"answer":"rgbw"|"pattern":"corner","map":"lilygo_t_display_s3","drawn":true,"answer":"tl"|"pattern":"corners","map":"lilygo_t_display_s3","drawn":true,"answer":"both"|"pattern":"stripes","map":"lilygo_t_display_s3","drawn":true,"answer":"ok"|"pattern":"bars","map":"lilygo_t_display_s3","drawn":true,"answer":"bgrw"|"pattern":"corner","map":"lilygo_t_display_s3","drawn":true,"answer":"tr"|usage: draw' 'draw bars' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48' 'draw bars hold=1000' 'draw corner hold=1000' 'draw corners hold=1000' 'draw stripes hold=1000' 'lamp map bgr=1' 'draw bars hold=1000' 'lamp map bgr=0 mirror_x=1' 'draw corner hold=1000' 'draw wave'
	$(BUILD)/backtest console t_display_s3_rail_bus 'no panel beside the probe' 'boot panel'
# HW-86/HW-92 (G-06): a controller without a driver, or none named, is a result, and nothing is driven for it (zero simulated pin, bus and panel calls).
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"driver","controller":"UC8151","using":"none","why":"no driver for UC8151","drove":[]}|"t":"lamp","asked":"","drove":[],"failed":[],"map":"epd-nodriver","white":"none","pwr":"","answer":null|hal_drives=0' 'lamp map id=epd-nodriver ctrl=UC8151 bus=spi w=400 h=300' 'lamp map sig=2,1,-1,46,4,5,-1,6' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"driver","controller":"UC8151","using":"none"|"t":"draw","pattern":"bars","map":"epd-nodriver","drawn":"none","answer":null,"mm":-1,"failed":[],"hold_ms":1000|hal_drives=0' 'lamp map id=epd-nodriver ctrl=UC8151 bus=spi w=400 h=300' 'lamp map sig=2,1,-1,46,4,5,-1,6' 'draw bars hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"GC9107","using":"gc9107"|"white":true' 'lamp map id=odd ctrl=GC9107 bus=spi w=128 h=128' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
# HW-164: borrow=1 lends a fallthrough controller the ILI9341 init and says so; without it, or for a controller board_io refuses or none, nothing is driven.
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"HX8357","using":"ili9341","why":"init borrowed: ILI9341 for HX8357"}|"white":true' 'lamp map id=borrowed ctrl=HX8357 bus=spi w=320 h=480 borrow=1' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	! $(BUILD)/backtest console t_display_s3_rail_hypothesis 'hal_drives=0' 'lamp map id=borrowed ctrl=HX8357 bus=spi w=320 h=480 borrow=1' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000' >/dev/null
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"HX8357","using":"none","why":"no driver for HX8357","drove":[]}|hal_drives=0' 'lamp map id=unlent ctrl=HX8357 bus=spi w=320 h=480' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"UC8151","using":"none","why":"no driver for UC8151","drove":[]}|hal_drives=0' 'lamp map id=refused ctrl=UC8151 bus=spi w=400 h=300 borrow=1' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
# HW-167: SSD1963 has its own sequence on the i80 bus, so it is driven without borrow=1; on SPI it has no row and nothing is driven.
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"SSD1963","using":"ssd1963"|"white":true' 'lamp map id=ssd1963-i80 ctrl=SSD1963 bus=i80 w=800 h=480 dw=8' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000'
# HW-166: SH1107 has a command set and a bus of its own: even with borrow=1 nothing is driven (restore a name in board_io_select.c's fallthrough list and these fail).
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"SH1107","using":"none","why":"no driver for SH1107","drove":[]}|hal_drives=0' 'lamp map id=own-init ctrl=SH1107 bus=spi w=128 h=128 borrow=1' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"SSD1351","using":"ssd1351"|"white":true' 'lamp map id=ssd1351-spi ctrl=SSD1351 bus=spi w=128 h=128' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"unknown","using":"none","why":"no driver for a map naming no controller","drove":[]}|hal_drives=0' 'lamp map id=blank ctrl=unknown bus=spi w=240 h=240 borrow=1' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"unknown","using":"none","why":"no driver for a map naming no controller","drove":[]}|hal_drives=0' 'lamp map id=blank ctrl=unknown bus=spi w=240 h=240' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"unknown","using":"none","why":"no driver for a map wired as e-paper","drove":[]}|hal_drives=0' 'lamp map id=blank ctrl=unknown bus=spi w=240 h=240' 'lamp map sig=2,1,-1,46,4,5,-1,6' 'lamp white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"controller":"ST7789","using":"st7789","why":"the controller this map declares"}|"white":true' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000'
# HW-86: a '+'-joined RGB controller (the Elecrow 7-inch) keeps the map ready and draws; a bus that picks a driver by name does not; an RGB init this build lacks is none.
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"ctrl":"EK9716BD3","bus":"rgb","ready":true,"why":null|"t":"draw","pattern":"bars","map":"dis08070h","drawn":true|"t":"panel","board":"dis08070h","controller":"EK9716BD3"' 'lamp map id=dis08070h ctrl=EK9716BD3+EK73002ACGB bus=rgb w=800 h=480 dw=16' 'lamp map sig=41,40,39,42,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45' 'lamp map rgb=15000000,48,40,40,1,31,13,8' 'draw bars hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"ctrl":"ST7789","bus":"spi","ready":false,"why":"ctrl"|usage: draw' 'lamp map id=cut ctrl=ST7789+GC9107 bus=spi w=240 h=320' 'lamp map sig=2,1,-1,46,4,5,-1' 'draw bars hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"driver","controller":"GC9503","using":"none","why":"no init sequence for GC9503","drove":[]}|"t":"draw","pattern":"bars","map":"rgb-gc9503","drawn":"none"|hal_drives=0' 'lamp map id=rgb-gc9503 ctrl=GC9503 bus=rgb w=480 h=480 dw=16' 'lamp map sig=41,40,39,42,2,-1,-1 data=15,7,6,5,4,9,46,3,8,16,1,14,21,47,48,45' 'draw bars hold=1000'
	! $(BUILD)/backtest console t_display_s3_rail_hypothesis 'hal_drives=0' 'lamp map id=lcd ctrl=ST7789 bus=spi w=240 h=320' 'lamp map sig=2,1,-1,46,4,5,-1' 'lamp white=1 hold=1000' >/dev/null
	printf 'board\nidentify\nhello\nfingerprint silicon\nfingerprint pins\nefuse\n' | $(BUILD)/backtest serve t_display_s3_rail_hypothesis > $(BUILD)/lines.txt
	grep -q '"t":"board"' $(BUILD)/lines.txt && grep -q '"t":"hello"' $(BUILD)/lines.txt && grep -q '"t":"fp"' $(BUILD)/lines.txt
	! grep -Eq '(^|[^0-9A-Fa-f])[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5}([^0-9A-Fa-f]|$$)' $(BUILD)/lines.txt   # @req SEC-24: no line carries a MAC
	while IFS='	' read -r truth pins needles; do case "$$truth" in '#'*|'') continue;; esac; \
	  $(BUILD)/backtest console "$$truth" "$$needles" "i2cscan $$pins" || exit 1; done < i2c_cases.tsv
	! $(BUILD)/backtest console i2c_any '"seen"' 'i2cscan 18 17' >/dev/null   # HW-80: a line acknowledging every address lists nothing
# HW-148: a malformed list or one that asks for both is refused before a pin moves; the plain command never sweeps a silent pair.
	$(BUILD)/backtest console i2c_gt911 'usage: i2cscan|hal_drives=0' 'i2cscan 8 9 addrs=zz' 'i2cscan 8 9 addrs=07' 'i2cscan 8 9 addrs=78' 'i2cscan 8 9 addrs=5d full=1' 'i2cscan 8 9 addrs=08,09,0a,0b,0c,0d,0e,0f,10,11,12,13,14,15,16,17,18'
	! $(BUILD)/backtest console i2c_eeprom '"phase":"full"' 'i2cscan 18 17' >/dev/null
# HW-148: the boot sweep asks the list of every candidate pair and sweeps the silent ones only when none answered.
	$(BUILD)/backtest console i2c_gt911 '"sda":8,"scl":9,"outcome":"ok"|"phase":"short_full"|"t":"i2c_sweep","scanned":11,"refused":9,"answering":1,"addresses":1,"second":0' 'i2c'
	$(BUILD)/backtest console i2c_eeprom '"sda":18,"scl":17,"outcome":"ok"|"phase":"short"|"probes":114|"t":"i2c_sweep","scanned":11,"refused":9,"answering":1,"addresses":1,"second":11' 'i2c'
# The Tab5's ES7210 at 0x40 is on the ranked list (i2c_ranked.h, from the board data), so its bus is not swept again.
	$(BUILD)/backtest console i2c_dense '"sda":18,"scl":17,"outcome":"implausible"|"seen":["0x10"|"phase":"short_full"|"answering":0,"addresses":0,"second":10' 'i2c'

# HW-123: the touch cases fail on each planted slip in the probe's touch.c (touch_mutants.tsv) and in board_io's touch open (touch_io_mutants.tsv).
touch-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/touch.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=touch.c TSV=touch_mutants.tsv CASES=touch_cases.sh LABEL=touch sh mutants.sh
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/board_io_touch.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(BOARD_IO) BUILD=$(BUILD) SOURCE=board_io_touch.c TSV=touch_io_mutants.tsv CASES=touch_cases.sh LABEL=touch_io sh mutants.sh
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/board_io_touch_spi.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(BOARD_IO) BUILD=$(BUILD) SOURCE=board_io_touch_spi.c TSV=touch_spi_mutants.tsv CASES=touch_cases.sh LABEL=touch_spi sh mutants.sh
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/logic.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=logic.c TSV=touch_reach_mutants.tsv CASES=touch_cases.sh LABEL=touch_reach sh mutants.sh
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/xpt2046.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=xpt2046.c TSV=touch_xpt_mutants.tsv CASES=touch_cases.sh LABEL=touch_xpt sh mutants.sh

# HW-194: the same cases fail on each planted slip in display.c's touch frame (touch_frame_mutants.tsv).
touch-frame-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=touch_frame_mutants.tsv CASES=touch_cases.sh LABEL=touch_frame sh mutants.sh

# HW-111: the draw cases fail on each planted slip in lamp.c (draw_mutants.tsv).
draw-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/lamp.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=lamp.c TSV=draw_mutants.tsv CASES=draw_cases.sh LABEL=draw sh mutants.sh

# HW-8: the drive cases fail on each planted slip in what sets, checks and gives back a pad's strength (drive_<file>_mutants.tsv).
DRIVE_MUTANTS := $(addprefix drive-mutants-,display lamp pins handoff xpt2046 i2cscan)
drive-mutants: $(DRIVE_MUTANTS)
$(DRIVE_MUTANTS): drive-mutants-%: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/$*.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=$*.c TSV=drive_$*_mutants.tsv CASES=drive_cases.sh LABEL=drive_$* sh mutants.sh

# HW-98: the e-paper cases fail on each planted slip in display.c (epd_mutants.tsv).
epd-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=epd_mutants.tsv CASES=epd_cases.sh LABEL=epd sh mutants.sh

# HW-112: the display_id cases fail on each planted slip in display.c (display_id_mutants.tsv).
display-id-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=display_id_mutants.tsv CASES=display_id_cases.sh LABEL=display_id sh mutants.sh

# HW-97: the QSPI cases fail on each planted slip in display.c's QSPI branch (qspi_mutants.tsv).
qspi-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=qspi_mutants.tsv CASES=qspi_cases.sh LABEL=qspi sh mutants.sh

# HW-117: the listen cases fail on each planted slip in listen.c (listen_mutants.tsv).
listen-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/listen.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=listen.c TSV=listen_mutants.tsv CASES=listen_cases.sh LABEL=listen sh mutants.sh

# HW-154: the MIPI-DSI cases run on the P4's own binary, and fail on each planted slip in display.c (dsi_mutants.tsv).
dsi-cases:
	$(MAKE) TARGET=esp32p4 build/esp32p4/backtest
	sh dsi_cases.sh build/esp32p4/backtest
	sh touch_cases.sh build/esp32p4/backtest p4
	sh qspi_cases.sh build/esp32p4/backtest
	$(MAKE) TARGET=esp32p4 dsi-mutants

dsi-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=dsi_mutants.tsv CASES=dsi_cases.sh LABEL=dsi sh mutants.sh

# HW-152: the layout cases fail on each planted slip in a chip's register layout (layout_mutants.tsv).
layout-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/board_io_expander_map.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(BOARD_IO) BUILD=$(BUILD) SOURCE=board_io_expander_map.c TSV=layout_mutants.tsv CASES=layout_cases.sh LABEL=layout sh mutants.sh

# HW-152: the expander cases fail on each planted slip in display.c (expander_mutants.tsv).
expander-mutants: $(BUILD)/backtest
	CC="$(CC)" FLAGS="$(FW_FLAGS)" OBJECTS="$(filter-out $(BUILD)/fw/display.o,$(FW_OBJ)) $(SIM_OBJ)" MAIN=$(MAIN) BUILD=$(BUILD) SOURCE=display.c TSV=expander_mutants.tsv CASES=expander_cases.sh LABEL=expander sh mutants.sh

# A probe change that moves a record fails here until lumilang-tools holds the new file and LumiLang pins it.
golden:
	$(MAKE) TARGET=esp32 build/esp32/backtest
	$(MAKE) TARGET=esp32s3 build/backtest
	for profile in $(GOLDEN_esp32); do build/esp32/backtest golden $$profile | diff -u $(GOLDEN)/$$profile.console - \
	  || { echo "$$profile: the probe's output moved; make golden-write, commit it in lumilang-tools, pin it"; exit 1; }; done
	for profile in $(GOLDEN_esp32s3); do build/backtest golden $$profile | diff -u $(GOLDEN)/$$profile.console - \
	  || { echo "$$profile: the probe's output moved; make golden-write, commit it in lumilang-tools, pin it"; exit 1; }; done

golden-write:
	$(MAKE) TARGET=esp32 build/esp32/backtest
	$(MAKE) TARGET=esp32s3 build/backtest
	mkdir -p $(GOLDEN)
	for profile in $(GOLDEN_esp32); do build/esp32/backtest golden $$profile > $(GOLDEN)/$$profile.console || exit 1; done
	for profile in $(GOLDEN_esp32s3); do build/backtest golden $$profile > $(GOLDEN)/$$profile.console || exit 1; done

clean:
	rm -rf build
