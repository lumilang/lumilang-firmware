# Host backtest of the probe's question flow (probe/test/host/README in the
# report's header; plan in PR description). Builds the real firmware sources
# against idf/ stubs and the world model, then runs the wave-1 suite.
#
#   make -C probe/test/host backtest     selftest, calibration, owned boards (seconds)
#   make -C probe/test/host report       + corpus truths + fallible operator (minutes)
#   make -C probe/test/host one ARGS="1 esp32-4848s040c rb_swap"
#   make -C probe/test/host coverage     every answer at every question, forked (minutes;
#                                        manual, not CI) -> probe/test/answer-coverage.md

CC      ?= cc
MAIN    := ../../main
BOARD_IO := ../../../components/board_io
BFP     := ../../components/board_fp
BUILD   := build
REPORT  := ../backtest-report.md

FW_SRC  := $(MAIN)/flow.c $(MAIN)/discover.c $(MAIN)/refine.c $(MAIN)/logic.c \
           $(MAIN)/handoff.c $(MAIN)/display.c $(MAIN)/pins.c $(MAIN)/console.c \
           $(MAIN)/probe_main.c $(MAIN)/rail.c $(MAIN)/i2cscan.c $(MAIN)/expander.c $(MAIN)/lamp.c $(MAIN)/xpt2046.c $(BFP)/bfp_core.c $(BFP)/bfp_adc.c $(BFP)/bfp_pin.c \
           $(addprefix $(BOARD_IO)/,board_io_select.c board_io_st7701.c board_io_bus.c board_io_panel.c board_io_touch.c \
             board_io_orient.c)
SIM_SRC := sim_rtos.c simhw.c world.c i2cbus.c simop.c tables.c truths.c mutants.c \
           backtest.c runner.c wave1.c calib.c covmutants.c coverage.c bfp_stub.c

COMMON  := -std=gnu11 -O1 -g -Iidf -I$(MAIN) -I$(BFP)/include -I$(BOARD_IO)/include -I.. -I. \
           -DCONFIG_IDF_TARGET_ESP32S3=1 -DCONFIG_SPIRAM=1 -DCONFIG_SPIRAM_MODE_OCT=1
# The firmware is held to its own warnings; tables it never reads under the
# shim's renamed copies are the only thing silenced.
FW_FLAGS  := $(COMMON) -DESP_PLATFORM -include shim_tables.h -Wall -Wextra \
             -Wno-unused-const-variable -Wno-unused-parameter
SIM_FLAGS := $(COMMON) -Wall -Wextra -Wno-unused-const-variable -Wno-unused-function \
             -Wno-missing-field-initializers

FW_OBJ  := $(patsubst %.c,$(BUILD)/fw/%.o,$(notdir $(FW_SRC)))
SIM_OBJ := $(patsubst %.c,$(BUILD)/sim/%.o,$(SIM_SRC))

.PHONY: all backtest report one coverage clean

all: $(BUILD)/backtest

$(BUILD)/fw/%.o: $(MAIN)/%.c $(wildcard $(MAIN)/*.inc $(MAIN)/*.h) shim_tables.h idf/idf_all.h | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/fw/%.o: $(BOARD_IO)/%.c | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/fw/%.o: $(BFP)/%.c | $(BUILD)/fw
	$(CC) $(FW_FLAGS) -c $< -o $@
$(BUILD)/sim/%.o: %.c sim.h backtest.h simop.h idf/idf_all.h $(MAIN)/board_profiles.h | $(BUILD)/sim
	$(CC) $(SIM_FLAGS) -c $< -o $@
$(BUILD)/fw $(BUILD)/sim:
	mkdir -p $@

$(BUILD)/backtest: $(FW_OBJ) $(SIM_OBJ)
	$(CC) -o $@ $^ -lm

# Seconds: the role-model selftest, the calibration replay and the owned
# boards with a truthful operator. What CI runs.
backtest: $(BUILD)/backtest
	$(BUILD)/backtest selftest
	python3 calib.py $(BUILD)/frames.tsv
	$(BUILD)/backtest calib $(BUILD)/frames.tsv $(BUILD)/report-calibration.txt
	$(BUILD)/backtest wave1 --owned $(BUILD)/report-owned.md
	$(BUILD)/backtest check findings.tsv
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"rail","gpio":15,"level":1,"source":"asked","drove":true,"changed":[16,17,18]|"t":"i2c","sda":18,"scl":17,"addr":"0x15"' "rail 15" "rail hold 15" "i2c 18 17" "rail release"
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"rail","gpio":12,"level":1,"source":"asked","drove":true,"changed":[]' "rail 12"
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"step","group":"test","asked":"15:1","drove":[15],"hold_ms":50,"pairs":[[18,17]],"changed":[16,17,18],"came_back":[16,17,18],"returned":true,"kept_before":[-1],"kept_during":[1]|"t":"step","group":"control","asked":"12:1","drove":[12],"hold_ms":50,"pairs":[[18,17]],"changed":[],"came_back":[],"returned":true,"kept_before":[-1],"kept_during":[-1]' 'step pins=15:1 pairs=18/17 control=12'
	$(BUILD)/backtest console t_display_s3_rail_bus 'GPIO 0 is a boot strap|GPIO 17 is one of the pairs to scan|usage: step' 'step pins=0:1' 'step pins=17:1 pairs=18/17' 'step pins=1,2,4,5,6,7,8,9,10'
	$(BUILD)/backtest console exp_tca9554 '"t":"expander_step","addr":"0x20","chip":"PCA9554","pin":2,"level":1,"hold_ms":200|"pairs":[[8,9]]|"kept_before":[1],"kept_during":[2],"restored":true' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=2 level=1 pairs=8/9'
	$(BUILD)/backtest console exp_tca9554 'reading low against its pull-up|does not read as the one named|no register map this probe trusts|"blacklisted":"0x20:5","kept":true|blacklisted: the board reset|"blacklist":""' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=6 level=1' 'expander sda=8 scl=9 addr=0x20 chip=TCA9555 pin=2 level=1' 'expander sda=8 scl=9 addr=0x20 chip=CH32V003 pin=2 level=1' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=5 level=1' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=5 level=1' 'expander clear'
	$(BUILD)/backtest console exp_ch422g '"chip":"CH422G","pin":3,"level":1|"kept_before":[4],"kept_during":[5],"restored":true' 'expander sda=8 scl=9 addr=0x24 chip=CH422G pin=3 level=1 pairs=8/9'
	$(BUILD)/backtest console exp_pi4ioe '"chip":"PI4IOE5V6408","pin":5,"level":1|"kept_before":[1],"kept_during":[2],"restored":true|reading high against its pull-down' 'expander sda=8 scl=9 addr=0x43 chip=PI4IOE5V6408 pin=5 level=1 pairs=8/9' 'expander sda=8 scl=9 addr=0x43 chip=PI4IOE5V6408 pin=6 level=1'
	$(BUILD)/backtest console rst_gt911 '"confirmed":{"0x5D":"9110"}|"int_level":0,"selects":"0x5D","pulsed":true,"sda":8,"scl":9,"kept":1|"confirmed":{"0x14":"9110"}|"rst":14,"int":-1,"int_level":0,"selects":"none","pulsed":true,"sda":8,"scl":9,"kept":0' 'touchrst rst=21 int=16 level=0 pair=8/9' 'touchrst rst=21 int=16 level=1 pair=8/9' 'touchrst rst=14 pair=8/9'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"t":"lamp","asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"lit"|"asked":"2:1","drove":[2],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"15:1","answer":"dark"|"ignored":"tsda"' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000' 'lamp pins=2:1 white=1 hold=1000'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"asked":"38:1","drove":[38],"failed":[],"map":"lilygo_t_display_s3","white":true,"pwr":"","answer":"dark"|white needs a map|lamp map refused bus|GPIO 0 is a boot strap|GPIO 8 is a pin the map uses|GPIO 38 is named twice|usage: lamp|GPIO 15 is a pin the map uses' 'lamp white=1' 'lamp map bus=qspi' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8' 'lamp map sig=8,9,7,6,5,-1,-1 data=39,40,41,42,45,46,47,48 tsda=-1' 'lamp pins=38:1 white=1 hold=1000' 'lamp pins=0:1' 'lamp pins=8:1 white=1' 'lamp pins=38:1,38:0' 'lamp pins=1,2,4,10,11,12,13,14,16' 'lamp map pwr=15:1' 'lamp pins=15:1 white=1'
	$(BUILD)/backtest console t_display_s3_rail_bus 'usage: xpt2046|GPIO 0 is a boot strap|GPIO 19 is neither safe to drive nor input-only|"bus":"own","sck":10,"mosi":11,"miso":12,"cs":[13],"int":[14],"read_only":[],"drove":[13,10,11]|"cs":13,"s":[4095,4095,4095,4095]|"cs":13,"verdict":"silent"' 'xpt2046 cs=21' 'xpt2046 sck=0 mosi=13 miso=12 cs=21' 'xpt2046 sck=10 mosi=11 miso=19 cs=21' 'xpt2046 sck=10 mosi=11 miso=12 cs=13 int=14'
	$(BUILD)/backtest console t_display_s3_rail_bus "$$(python3 -c 'import json; r = json.load(open("../vectors/primitives.json"))["hello"]["record"]; print(json.dumps(r, separators=(",", ":"))[1:-1])')" 'hello'
	$(BUILD)/backtest console t_display_s3_rail_hypothesis '"pattern":"bars","map":"lilygo_t_display_s3","drawn":true,"answer":"rgbw"|"pattern":"corner","map":"lilygo_t_display_s3","drawn":true,"answer":"tl"|"pattern":"corners","map":"lilygo_t_display_s3","drawn":true,"answer":"both"|"pattern":"stripes","map":"lilygo_t_display_s3","drawn":true,"answer":"ok"|"pattern":"bars","map":"lilygo_t_display_s3","drawn":true,"answer":"bgrw"|"pattern":"corner","map":"lilygo_t_display_s3","drawn":true,"answer":"tr"|usage: draw' 'draw bars' 'lamp map id=lilygo_t_display_s3 ctrl=ST7789 bus=i80 w=170 h=320 dw=8 pwr=15:1' 'lamp map sig=8,9,7,6,5,38,-1 data=39,40,41,42,45,46,47,48' 'draw bars hold=1000' 'draw corner hold=1000' 'draw corners hold=1000' 'draw stripes hold=1000' 'lamp map bgr=1' 'draw bars hold=1000' 'lamp map bgr=0 mirror_x=1' 'draw corner hold=1000' 'draw wave'
	while IFS='	' read -r truth pins needles; do case "$$truth" in '#'*|'') continue;; esac; \
	  $(BUILD)/backtest console "$$truth" "$$needles" "i2cscan $$pins" || exit 1; done < i2c_cases.tsv

# Minutes: every corpus truth and the fallible operator on the owned boards.
# This is what writes probe/test/backtest-report.md.
report: $(BUILD)/backtest
	$(BUILD)/backtest selftest
	python3 calib.py $(BUILD)/frames.tsv
	$(BUILD)/backtest calib $(BUILD)/frames.tsv $(BUILD)/report-calibration.txt
	$(BUILD)/backtest wave1 --fallible $(REPORT)

# Every option at every question of every truthful run, each fork judged to
# the end; coverage.py writes the report. COV_J sets the parallel jobs.
COV_J ?= $(shell nproc 2>/dev/null || echo 4)
coverage: $(BUILD)/backtest
	$(BUILD)/backtest coverage -j $(COV_J) $(BUILD)/coverage.tsv
	python3 coverage.py $(BUILD)/coverage.tsv ../answer-coverage.md

one: $(BUILD)/backtest
	$(BUILD)/backtest one $(ARGS)

clean:
	rm -rf $(BUILD)
