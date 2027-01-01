# Licences of what an image contains

What the published images of LumiLang contain besides our own code, under which licence, and which boards need it. Read
from the link maps of the panel images released on 2026-12-30 and of a probe build of the same week, for the experimental
images from their build configuration, and from each item's own licence file. A description, not legal advice.

- Each item's licence, source and version: [`dependencies.yml`](../dependencies.yml). `python3 tools/depinventory.py list`
  prints it, `built` compares it with what a build resolved.
- Notices and copyright lines: [`NOTICE`](../NOTICE), the engine's `NOTICE`, and the texts in `LICENSES/`, among
  them [`third-party.txt`](../LICENSES/third-party.txt) with every linked library's. A release carries them all.

Images: `panel` is the proven firmware, `experimental` the panel with drivers not yet proven on a board, `probe` the test
firmware. All are offered for esp32, esp32c3, esp32s3 and esp32p4, except that esp32p4 has no experimental image.

## Start-up tables

A display controller needs a list of register values before it shows a picture. Some lists here are those of another
project; `holds` in `dependencies.yml` names every one.

| Table | Licence | In | Boards |
|---|---|---|---|
| `HX8357D` | BSD, version not stated | all | Adafruit 3.5" FeatherWing |
| `SSD1963`, `SSD1351` | BSD-2-Clause; see the note below | all | parallel SSD1963 and SPI SSD1351 modules |
| `GC9107` | Apache-2.0 | all | M5Stack AtomS3, LilyGO T-QT Pro, Waveshare ESP32-S3-LCD-0.85 |
| `BOARD_IO_ST7701_INIT` | BSD-2-Clause | esp32s3, esp32p4 | RGB ST7701 boards without a table of their own: Guition 4848S040, Waveshare ESP32-S3-Touch-LCD-4, LilyGO T-RGB, Elecrow CrowPanel 2.1 and others |
| `SMART_86_BOX` | Apache-2.0 | esp32s3, esp32p4 | Waveshare ESP32-S3-Touch-LCD-4B |
| `SENSECAP_INDICATOR` | Apache-2.0 | esp32s3 (4 MB panel, probe), esp32p4 (probe) | Seeed SenseCAP Indicator D1 |
| `TAB5_ILI9881C`, `TAB5_ST7123` | Apache-2.0 | esp32p4 | M5Stack Tab5 |
| `SEEED_RETERMINAL_D1001` | Apache-2.0 | esp32p4 | Seeed reTerminal D1001 |
| `WAVESHARE_86_ST7703`, `WAVESHARE_86_JD9365` | Apache-2.0 | esp32p4 | Waveshare ESP32-P4-WIFI6-Touch-LCD-4B |
| `WAVESHARE_P4_7B` | our own | esp32p4 | Waveshare ESP32-P4-WIFI6-Touch-LCD-7B |
| `ED2208_SEEED` | MIT AND BSD-2-Clause | experimental, probe | Seeed reTerminal E1002 and EE04 7.3"; second version for OpenPaper 7 |
| `T133A01_SEEED` | MIT AND BSD-2-Clause | experimental, probe | Seeed reTerminal E1004, EE02 |
| `T133_WAVESHARE` | Apache-2.0 | experimental, probe | Waveshare ESP32-S3-ePaper-13.3E6 |
| `ACEP73_WAVESHARE` | MIT | experimental, probe | Waveshare 7.3" e-Paper (F) |
| `PHOTOPAINTER` | MIT | experimental, probe | Waveshare PhotoPainter |
| `UC8159_ACEP` | our own | experimental, probe | second version for the Soldered Inkplate 6COLOR |
| `UC8159_INKPLATE` | LGPL-3.0 | experimental, probe; esp32 only | Soldered Inkplate 6COLOR |
| `T133_INKPLATE` | LGPL-3.0 | experimental, probe; esp32s3 only | Soldered Inkplate 13SPECTRA |
| `T133_GOODDISPLAY` | none stated, see the note below | experimental, probe; esp32s3 only | Good Display ESP32-133C02 |
| `OPENPAPER7`, `T133_OPENPAPER` | GPL-3.0 | none: no image for esp32c6 | OpenPaper 7, OpenPaper L |
| touch bar `SETTINGS` | GPL-3.0 | none; own builds only | TRMNL X |
| `epd_uc8179.h`, four greys | MIT AND BSD-2-Clause | experimental, probe | Seeed reTerminal E1001 |
| `epd_jd79676.h` | MIT | experimental, probe | Seeed EE05 2.13" |
| `epd_ssd2677.h` | MIT | experimental, probe | Seeed reTerminal Sticky |
| `epd_waveform.h` | Apache-2.0 | none; own builds only | raw parallel e-paper: LilyGO T5 4.7", M5Stack PaperS3, Inkplate 10 |

TFT_eSPI publishes the `SSD1963` list under its own licence and notes that the list comes from Buy Display's example code,
for which we found no licence.

`T133_GOODDISPLAY` holds the values of the maker's sample code for its own board. That code states no licence. I use the
values on the assumption that a maker's sample code for its own display may be reused to drive that display.

### Boards with two versions

I have not seen any of these six boards run LumiLang. Each starts with the values its own vendor uses, because the vendor
ships them for that screen. Where I also have values from another source, they stay as the second version.

| Board | First version: board id, source | Second version: board id, source | What speaks against the first |
|---|---|---|---|
| Soldered Inkplate 6COLOR | `soldered_inkplate_6color`, Soldered's library | `soldered_inkplate_6color_datasheet`, the UC8159 datasheet and Waveshare's 5.65" specification | Waveshare scans the same kind of screen the other way round, so the picture may stand upside down |
| OpenPaper 7 | `paperlesspaper_openpaper_7`, the vendor's GxEPD2 | `paperlesspaper_openpaper_7_datasheet`, Seeed's values for another 7.3" Spectra 6 board | nothing found |
| TRMNL X touch bar | `trmnl_x`, TRMNL's firmware | `trmnl_x_datasheet`, touch events only, the rest as the chip starts | nothing found |
| OpenPaper L | `paperlesspaper_openpaper_l`, the vendor's GxEPD2 | none | nothing found |
| Soldered Inkplate 13SPECTRA | `soldered_inkplate_13spectra`, Soldered's library | none | nothing found |
| Good Display ESP32-133C02 | `gooddisplay_esp32_133c02`, the maker's sample code | none | the other vendors of this screen size send 0x69 or 0x6b where the maker sends 0x09 (command 0x00, second byte) |

The firmware never changes from one version to the other by itself: no source says that one screen takes both, one after the
other. To try the second one, set the board up again with the second id and disconnect it from power in between.

If you have one of these boards, please [tell me](https://github.com/lumilang/lumilang-firmware/issues) the board, the id you
used and what the screen showed, best with a photo. "It stays blank" helps as well.

## Everything else

| What | Licence | In |
|---|---|---|
| Display, touch and port expander drivers of Espressif and Waveshare | Apache-2.0 | all; the MIPI-DSI ones esp32p4 only |
| ILI9488 and XPT2046 drivers (atanisoft) | MIT | ILI9488 all; XPT2046 the panel on esp32 and esp32s3, every probe |
| BMI270 configuration | BSD-3-Clause | panel on esp32p4 |
| ESP-IDF and its parts | Apache-2.0, BSD, MIT, MPL-2.0 (certificate list) | all |
| Compiler runtime (libgcc, libstdc++) | GPL-3.0-or-later WITH GCC-exception-3.1 | all |
| Wi-Fi and radio libraries of Espressif, published as binaries only | Apache-2.0 AND BSD-2-Clause | panel on esp32, esp32c3, esp32s3 |
| esp_hosted, NimBLE, protobuf-c (the link to a separate radio chip) | Apache-2.0, BSD-2-Clause | panel on esp32p4 |
| LVGL, lwJSON | MIT | panel |
| yxml | MIT | panel on esp32p4 and esp32s3 |
| MicroPython | MIT | panel on esp32p4 and esp32s3 |
| JPEGDEC | Apache-2.0 | panel on esp32s3 |
| Figtree, Young Serif and the other text faces | OFL-1.1 | panel |
| Phosphor icons | MIT | panel |

The wake word model and its libraries are in no published image.

## Building with fewer licences

There is no switch that builds by licence. These are the facts one would start from:

- The Free Software Foundation lists MIT, BSD-2-Clause, BSD-3-Clause, Apache-2.0 and MPL-2.0 as compatible with version 3
  of the GPL and the AGPL; OFL-1.1 lets a font be bundled with any software. `UC8159_INKPLATE`, `T133_INKPLATE`,
  `OPENPAPER7`, `T133_OPENPAPER` and the touch bar `SETTINGS` are under the GPL or LGPL, version 3; they go with our AGPL-3.0. A
  build that takes no table with an open question about its origin leaves out `SSD1963` and `T133_GOODDISPLAY`, and loses
  parallel SSD1963 modules and the Good Display ESP32-133C02.
- Leaving out a table loses the boards beside it, and leaving out a driver every board with that controller.
- Leaving out everything published only as a binary loses Wi-Fi, and with it every panel image on esp32, esp32c3 and
  esp32s3. The esp32p4 has no radio: its boards carry a second chip with firmware of its own, which is not in our image.

## Open points

Noted as read; none is settled here.

- Espressif publishes its Wi-Fi and radio libraries under Apache-2.0 as binaries, without source.
- picolibc, ESP-IDF's C library, has parts under older BSD-style texts. `getenv` and `setenv` carry one that asks for an
  acknowledgement in the documentation of a binary; `LICENSES/third-party.txt` holds picolibc's whole licence file.
- The HX8357D source file says "BSD license" without naming a version, and the library's README says MIT.

## Adding a driver or a table

Give it an entry in `dependencies.yml` with `license`, `source` and `why`; a start-up table goes in the entry's `holds`,
and its notice in `NOTICE`. `python3 tools/depinventory.py check` fails until the entry is there.
A new library also needs `python3 tools/thirdparty_notices.py write`, which puts its text into `LICENSES/third-party.txt`.
