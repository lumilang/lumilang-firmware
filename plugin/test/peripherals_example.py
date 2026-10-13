# The MicroPython half of the I2C/UART example (sensor-echo-wasm is the WebAssembly half): an SHT3x read over
# lumilang.i2c, one tick starting the measurement and the next reading it, and a ping sent and heard over lumilang.uart.
# Nothing here waits; no slices (the port's ROM level has none). Run by plugin/test/test_peripherals_python.py.
# @req PLG-104 @req PLG-105
import lumilang

SENSOR_ADDRESS = 0x44
i2c = lumilang.i2c.open()
uart = lumilang.uart.open(115200)
measuring = False


def say(port, code):
    module = lumilang.i2c if port == "I2C" else lumilang.uart
    lumilang.set(status=port + ": " + module.error_name(code))


def crc_ok(frame, at):
    crc = 0xFF
    for index in (at, at + 1):
        crc ^= frame[index]
        for _ in range(8):
            crc = (crc << 1) & 0x1FF
            if crc & 0x100:
                crc = (crc ^ 0x31) & 0xFF
    return crc == frame[at + 2]


def measure():
    global measuring
    if not measuring:
        sent = lumilang.i2c.write(i2c, SENSOR_ADDRESS, b"\x24\x00")
        measuring = sent == 2
        if sent < 0:
            say("I2C", sent)
        return
    measuring = False
    frame = lumilang.i2c.read(i2c, SENSOR_ADDRESS, 6)
    if isinstance(frame, int):
        say("I2C", frame)
    elif not crc_ok(frame, 0) or not crc_ok(frame, 3):
        lumilang.set(status="I2C: checksum")
    else:
        lumilang.set(temp_c100=-4500 + 17500 * (frame[0] << 8 | frame[1]) // 65535,
                  rh_c100=10000 * (frame[3] << 8 | frame[4]) // 65535, status="")


def listen():
    heard = lumilang.uart.read(uart)
    if isinstance(heard, int):
        say("UART", heard)
    elif len(heard):
        lumilang.set(uart="".join(chr(byte) for byte in heard if 32 <= byte < 127))


def tick():
    if i2c > 0:
        measure()
    if uart > 0:
        listen()


def ping():
    sent = lumilang.uart.write(uart, b"ping\n")
    if sent != 5:
        say("UART", sent)


lumilang.on("ping", ping)
lumilang.every(1000, tick)
if i2c < 0:
    say("I2C", i2c)
elif uart < 0:
    say("UART", uart)
