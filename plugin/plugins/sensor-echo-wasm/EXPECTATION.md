# sensor-echo-wasm

Not yet approved by the owner; written with the example, for review.

## Reading

The temperature dominates the screen, large and centred, in degrees Celsius with two decimals ("23.41 C").
Below it, smaller and muted, the relative humidity ("45.20 %RH"), then the last line received on the UART.
A "Send ping" button sits under them. The bottom line is empty while everything works.

## Before the first reading

Both values read "--" for about a second, until the sensor has measured once.

## Something refused

The bottom line names the port and the reason in a few words ("I2C: no sensor at 0x44", "I2C: timeout",
"UART: 2 overflows"), and the values keep their last reading or "--". A board that lends plugins no bus shows
"I2C: no port".
