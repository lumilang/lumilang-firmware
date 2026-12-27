# DEV-69 — A panel reads a light sensor on an ADC pin and reports it as lux or a light percent

## need

A user whose board carries a light sensor on an ADC pin (a photoresistor beside the screen of the Sunton 2.4", 2.8", 3.2"
and 3.5" boards, an ALS-PT19 phototransistor on the Adafruit FunHouse and MagTag) wants to know whether the room is dark
or bright, on the server and in automations, without adding a part.

## accepts

- the setup line's `light=pin,kind,load ohms,pull-up ohms,power pin,level` (NVS `lt0`..`lt5`, -1 for what a board lacks)
  names the sensor: kind 1 a phototransistor over its load to ground, kind 2 a photoresistor to ground under a 3.3 V pull-up
- a board file's `sensors:` entry with an `adc` pin, or a catalogue entry's cited `sensors[light]` circuit and a
  `power_enable` that powers `light`, composes it (`tools/test_boards.py`, `tools/test_experimental_boards.py`)
- a phototransistor reports `lux` (hundredths), from the volts over its load and ALS-PT19's typical 15 uA at 100 lx;
  a photoresistor reports `light_pct` 0-100, the sensor's resistance on a log scale from 1 MOhm (0) to 1 kOhm (100)
  (`panel/test/test_adc_light.c`)
- every 2 s, the mean of eight calibrated reads; with fewer than four good reads (an ADC2 pin while Wi-Fi holds ADC2)
  the last value stays; a switched sensor's power pin is on 5 ms before the reads and off after them, unless the line's
  `pwr=` holds it on (`panel/test/test_adc_light.c`)
- in an image with the driver, the sensor and the battery divider share one ADC unit handle (`panel/main/panel_adc.c`):
  ESP-IDF lets a unit be claimed once, so each user holds a count on it; an image without it claims the unit as before
- the driver has its own build switch (`CONFIG_PANEL_SENSOR_ADC_LIGHT`), on in exactly the image classes with a board whose
  line carries `light=` (`tools/test_experimental_boards.py` holds both ways); the pin and its power pin are owned pins the fingerprint
  never touches (HW-37)

## note

The lux scale is approximate: one ALS-PT19 may read up to 3x low, and LED light reads differently from the datasheet's
fluorescent test light. The photoresistor's own curve is unknown (no GT36516 datasheet), and the ESP32's ADC reads nothing
below about 100 mV, so a lit room reads near 50 % on a 1 MOhm divider. Not seen on glass.
