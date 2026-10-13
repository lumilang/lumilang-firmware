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
           $(MAIN)/probe_main.c $(MAIN)/rail.c $(MAIN)/i2cscan.c $(BFP)/bfp_core.c $(BFP)/bfp_adc.c $(BFP)/bfp_pin.c \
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
	$(BUILD)/backtest console t_display_s3_rail_bus '"t":"step","group":"test","drove":[15],"hold_ms":50,"changed":[16,17,18],"came_back":[16,17,18],"returned":true,"kept_before":[-1],"kept_during":[1]|"t":"step","group":"control","drove":[12],"hold_ms":50,"changed":[],"came_back":[],"returned":true,"kept_before":[-1],"kept_during":[-1]' 'step pins=15:1 pairs=18/17 control=12'
	$(BUILD)/backtest console t_display_s3_rail_bus 'GPIO 0 is a boot strap|GPIO 17 is one of the pairs to scan|usage: step' 'step pins=0:1' 'step pins=17:1 pairs=18/17' 'step pins=1,2,4,5,6,7,8,9,10'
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
