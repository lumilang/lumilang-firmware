#!/bin/sh
# @req HW-84 @req HW-152. The expander step's switch of one pin on each chip's register layout (board_io_expander_map.c), against the binary $1;
# the Makefile runs it on a binary with one planted slip in a layout too (layout_mutants.tsv), which must fail.
B=${1:-build/backtest}
fail() { echo "layout: a case failed"; exit 1; }
$B console exp_tca9554 '"t":"expander_step","addr":"0x20","chip":"PCA9554","pin":2,"level":1,"hold_ms":200|"pairs":[[8,9]]|"kept_before":[1],"kept_during":[2],"restored":true' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=2 level=1 pairs=8/9' >/dev/null || fail
$B console exp_tca9554 'reading low against its pull-up|does not read as the one named|no register map this probe trusts|"blacklisted":"0x20:5","kept":true|blacklisted: the board reset|"blacklist":""' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=6 level=1' 'expander sda=8 scl=9 addr=0x20 chip=TCA9555 pin=2 level=1' 'expander sda=8 scl=9 addr=0x20 chip=CH32V003 pin=2 level=1' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=5 level=1' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=5 level=1' 'expander clear' >/dev/null || fail
$B console exp_tca9554 'writes_before_consent=0|"chip":"PCA9554","pin":2' 'expander sda=8 scl=9 addr=0x20 chip=PCA9554 pin=2 level=1' >/dev/null || fail
$B console exp_tca9555 '"t":"expander_step","addr":"0x21","chip":"TCA9555","pin":9,"level":1,"hold_ms":200|"changed":[8,9]|"restored":true' 'expander sda=8 scl=9 addr=0x21 chip=TCA9555 pin=9 level=1 pairs=8/9' >/dev/null || fail
$B console exp_aw9523 'expander refused: an input with no pull on this chip|"addr":"0x58","pin":9' 'expander sda=8 scl=9 addr=0x58 chip=AW9523 pin=9 level=1 pairs=8/9' >/dev/null || fail
# HW-161: an MCP23017 is named by its reset values; its pins rest unpulled (GPPU 0), so no pin is switched, and a TCA9555 is not taken for one.
$B console exp_mcp23017 'expander refused: an input with no pull on this chip|"addr":"0x20","pin":9' 'expander sda=8 scl=9 addr=0x20 chip=MCP23017 pin=9 level=1 pairs=8/9' >/dev/null || fail
$B console exp_tca9555 'does not read as the one named' 'expander sda=8 scl=9 addr=0x21 chip=MCP23017 pin=9 level=1' >/dev/null || fail
$B console exp_ch422g '"chip":"CH422G","pin":3,"level":1|"kept_before":[4],"kept_during":[5],"restored":true' 'expander sda=8 scl=9 addr=0x24 chip=CH422G pin=3 level=1 pairs=8/9' >/dev/null || fail
$B console exp_pi4ioe '"chip":"PI4IOE5V6408","pin":5,"level":1|"kept_before":[1],"kept_during":[2],"restored":true|reading high against its pull-down' 'expander sda=8 scl=9 addr=0x43 chip=PI4IOE5V6408 pin=5 level=1 pairs=8/9' 'expander sda=8 scl=9 addr=0x43 chip=PI4IOE5V6408 pin=6 level=1' >/dev/null || fail
$B console exp_tca9554 'not a chip this probe has a register map for' 'expander sda=8 scl=9 addr=0x20 chip=PCF8574 pin=2 level=1' >/dev/null || fail
echo "layout cases: ok"
