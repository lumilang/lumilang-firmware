# Developing without a board

You can change a screen, an app or the panel itself, and press the result with your mouse, without a board and without ESP-IDF.
Pick the lightest way that shows what you are changing.

| Way | Good for | Cannot show | Downloads | First start | After an edit |
|---|---|---|---|---|---|
| **[Native Linux](#the-panel-on-linux)**: the panel's own C code as a Linux process | apps, settings, navigation, pairing, anything in `panel/` and `plugin/` | a chip's memory limits and speed, the display and touch drivers, real Wi-Fi, a firmware update | 110 MB | 70 s | 1 to 2 s; 17 s in the engine's main file |
| **[Browser](#a-screen-in-the-browser)**: the engine as WebAssembly in a page | designing a screen: a LumiLang document, its layout, touch and animation | the panel around the document: apps, settings, the server; round glass | 300 MB | 60 s | under a second |
| **[Windows](#windows)**: both of the above inside WSL 2 | the same | the same | the same, and WSL's Ubuntu | not tried | not tried |
| **[Full ESP-IDF](#when-you-need-the-full-stack)**: the image a board runs | drivers, memory, flash size, Wi-Fi, updates, a release | nothing, once it runs on a board | 4.2 GB | 4 min | 25 s |

The panel's firmware does not run in the browser, only the engine that draws its screens.
Measured in clean containers with 4 cores of a server processor and a fast connection. The tools and sources of the first step
below are a further 190 MB, once. Both light ways together use about 2 GB of disk; the ESP-IDF container unpacks to more than 7 GB.

## Once: tools and sources

On Ubuntu 24.04 or a similar Linux (x86-64):

```sh
sudo apt update && sudo apt install -y git python3 python3-yaml build-essential
git clone --filter=blob:none https://github.com/lumilang/lumilang-firmware.git && cd lumilang-firmware
git submodule update --init --depth 1 lumilang-engine lumilang-tools lumilang-interfaces boards
```

Name the four submodules as shown: they are all these builds need (boards holds the board files the panel headers come from). The commands below fetch the libraries they build with
into `~/.cache/fetchdep`, once.

## The panel on Linux

```sh
python3 tools/light_build.py panel
```

Open <http://localhost:8765/>. The panel starts as a new one does and looks for Home Assistant on your network. To look around
without one, press **Not now** (an X on a round screen), then **OK**. The list of apps opens, with a calculator to try. Drag down
from the top edge for the settings; **Home** there leads back to the apps. Without a server the panel does not know the time.

Ctrl-C in the terminal stops it. Its next start takes a second.

**Edit and see.** Leave it running and change a source, for example `"title"` in `plugin/plugins/calculator/plugin.json`.
When you save, the panel is built again and starts from its first screen, in the same page. Drag down there and press **Home** to go
straight back to the apps. If the build fails, the terminal has the compiler's
message and the page keeps the last good panel. Compiler warnings on the first build are normal.

`--size 320x240` or `--size 466x466 --shape round` is another screen, `--with clock-faces` adds an app from `plugin/plugins/`,
and `--port` moves the page.

## A screen in the browser

```sh
python3 tools/light_build.py browser
```

Open <http://localhost:8765/>. It shows the thermostat example: drag its ring, press its buttons, and the action the panel
would send to the server appears below. The lists at the top choose another example and screen size.

**Edit and see.** Copy an example and open the copy; the page follows every save, and shows the fault when the JSON is broken:

```sh
cp lumilang/examples/thermostat/thermostat.lumi.json ~/my-screen.lumi.json
cp lumilang/examples/thermostat/thermostat.state.json ~/my-screen.state.json
python3 tools/light_build.py browser ~/my-screen.lumi.json
```

The second file holds the values the document shows, as a server would send them. The language is in
[`lumilang/SPEC.md`](lumilang/SPEC.md). The page draws a document with a misspelt property and says nothing; the document
checker below names it.

Some examples use the shared library and the document checker is a Node program. Both need Node. Ubuntu 24.04's version 18.19
works, although `npm ci` warns that one package asks for 18.20:

```sh
sudo apt install -y nodejs npm
npm ci --prefix lumilang-tools && npm ci
node lumilang-tools/packages/lumilangcheck/cli.js ~/my-screen.lumi.json
```

## Tests

```sh
python3 tools/light_build.py test calculator    # one plugin, seconds
python3 tools/light_build.py test               # every plugin, about two minutes
```

`run` starts any other host tool with the same libraries. This one boots the panel, presses through a first start and writes a
picture of each step to `/tmp/first-run`:

```sh
python3 tools/light_build.py run python3 plugin/host/harness.py os \
  --scenario plugin/host/scenarios/first-run.yml --out /tmp/first-run
```

[`plugin/host/README.md`](plugin/host/README.md) says what these tests can and cannot prove. The checks a pull request has to
pass are in [`CONTRIBUTING.md`](CONTRIBUTING.md); CI runs those that need ESP-IDF, so you do not have to.

## Windows

The builds need Linux, so on Windows they run inside WSL 2; they do not run in PowerShell or the Windows command line. **These steps
have not been tried yet**; please report what differs.

1. In PowerShell: `wsl --install -d Ubuntu-24.04`, restart if asked, and open **Ubuntu** from the Start menu.
2. In that Ubuntu window, follow this page from [the top](#once-tools-and-sources). Clone into your Linux home folder (`~`),
   not under `/mnt/c`: the repository uses symbolic links.
3. Open the same address, <http://localhost:8765/>, in your Windows browser.

The search for Home Assistant may find nothing from inside WSL, because WSL's network is separate from yours by default.

## When you need the full stack

Install ESP-IDF, or use its container, when you change a driver, need to know whether something fits a chip's memory or flash,
or want the image on a board:

```sh
docker run --rm -it -v "$PWD":/w -w /w -e PANEL_STORE_ORIGIN=https://example.com/ \
  -e PANEL_FIRMWARE_ORIGIN=https://example.com/ espressif/idf:v6.1.1 \
  python3 plugin/plugc.py --target esp32s3 build launcher calculator lumilang-remote mqtt-link --name dev
```

The two addresses are where the panel looks for its app store and its updates. The image is
`panel/sets/esp32s3/dev/build/flash_image.bin`; [`panel/README.md`](panel/README.md) covers boards and set-up.
The container writes as root, so deleting that `build` folder later needs `sudo`.
