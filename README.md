<p align="center">
  <a href="https://lumilang.ai">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/lumilang/.github/main/profile/images/logo-dark.svg">
      <img src="https://raw.githubusercontent.com/lumilang/.github/main/profile/images/logo-light.svg" width="320" alt="LumiLang">
    </picture>
  </a>
</p>

<h1 align="center">LumiLang firmware</h1>

<p align="center">Turn an ESP32 board with a display into a panel whose screens you change without reflashing.</p>

<p align="center"><a href="https://lumilang.ai">lumilang.ai</a> · <a href="https://lumilang.ai/docs/">Docs</a> · <a href="https://github.com/lumilang/lumilang-engine">Engine</a> · <a href="https://github.com/lumilang/lumilang-tools">Tools</a> · <a href="https://github.com/lumilang/lumilang-interfaces">Interfaces</a> · <strong>Firmware</strong> · <a href="https://github.com/lumilang/lumilang-homeassistant">Home Assistant</a></p>

<p align="center">
  <a href="https://lumilang.ai/gallery/#controls"><img src="https://raw.githubusercontent.com/lumilang/.github/main/profile/images/screens/controls-day.webp" width="32%" alt="A living room's controls: the ceiling light, a floor lamp, blinds, a fan, a television and two scenes"></a>
  <a href="https://lumilang.ai/gallery/#washer"><img src="https://raw.githubusercontent.com/lumilang/.github/main/profile/images/screens/washer.webp" width="32%" alt="A washing machine in the dark theme, ready to start a cotton wash"></a>
  <a href="https://lumilang.ai/gallery/#espresso"><img src="https://raw.githubusercontent.com/lumilang/.github/main/profile/images/screens/espresso.webp" width="32%" alt="An espresso machine cut open, its boiler at 93 degrees"></a>
</p>

<p align="center"><sub>Real renders by the LumiLang engine. Tap one to try it in your browser.</sub></p>

> LumiLang is growing fast, and your feedback shapes it: [tell us](https://github.com/lumilang/lumilang-firmware/issues) what works and what you would like next.
>
> The [releases](https://github.com/lumilang/lumilang-firmware/releases) hold firmware
> images built by CI; they are not signed for release, and the files inside carry build provenance. To put LumiLang on a board, use
> [lumilang.ai/install](https://lumilang.ai/install/).

## What it is

The firmware for a LumiLang panel. It holds none of your screens: a server sends each one as a small document, the panel
draws it, keeps the values it shows and reports every touch back. So a screen changes centrally, with no new firmware.
Apps such as a calculator or a media remote can be built in as plugins.

| Part | What it does |
|---|---|
| [`panel/`](panel/README.md) | The application a board runs: display, touch, Wi-Fi, updates, settings. |
| [`probe/`](probe/CAPABILITIES.md) | Works out what an unknown board is. |
| [`plugin/`](plugin) | Apps and capabilities composed into an image, and the harness that tests them on your computer. |
| [`boards/`](boards) | The supported boards, one file each. |
| [engine](https://github.com/lumilang/lumilang-engine) | Draws the documents; included as a submodule. LumiLang's own renderer; [LVGL](https://lvgl.io) still draws some parts. |

## Quick start: no board needed

On Ubuntu 24.04 or similar, run the panel's own code as a Linux program and click it in your browser:

```sh
sudo apt update && sudo apt install -y git python3 python3-yaml build-essential
git clone --filter=blob:none https://github.com/lumilang/lumilang-firmware.git && cd lumilang-firmware
git submodule update --init --depth 1 lumilang-engine lumilang-tools lumilang-interfaces
python3 tools/light_build.py panel       # then open http://localhost:8765/
```

`python3 tools/light_build.py browser` instead draws one document in the page and follows every save. Building the image a
real board runs needs ESP-IDF: [DEVELOPING.md](DEVELOPING.md) has each way, and Windows.

To put LumiLang on a board without building it, [lumilang.ai/install](https://lumilang.ai/install/) does that from Chrome
or Edge on a computer.

## Read more

| To | Read |
|---|---|
| Change a screen, an app or the panel and try it | [DEVELOPING.md](DEVELOPING.md) |
| See how the running firmware fits together | [ARCHITECTURE.md](ARCHITECTURE.md) |
| Drive a panel over its control channel | [panel/CONTROL.md](panel/CONTROL.md) |
| Add a knob to a board, or design for one | [docs/knob.md](docs/knob.md) |
| Understand how a change is specified and traced | [REGISTER.md](REGISTER.md) |
| Know what a pull request has to pass | [TESTING.md](TESTING.md), [QUALITY-GATES.md](QUALITY-GATES.md) |

## The LumiLang family

**A document** says what a screen shows. The **tools** check it, the **engine** draws it, the **firmware** puts it on a
board, and a server such as **Home Assistant** sends it there together with the values it shows.

| Repository | Its part |
|---|---|
| [lumilang-engine](https://github.com/lumilang/lumilang-engine) | The LumiLang language, and the engine that draws it. |
| [lumilang-tools](https://github.com/lumilang/lumilang-tools) | Checks and formats a document before a panel gets it. |
| **lumilang-firmware** (you are here) | Turns an ESP32 board with a display into a panel. |
| [lumilang-homeassistant](https://github.com/lumilang/lumilang-homeassistant) | Puts your Home Assistant devices on panels. |
| [lumilang-interfaces](https://github.com/lumilang/lumilang-interfaces) | What the repositories agree on: requirements, ids, test vectors. |
| [.github](https://github.com/lumilang/.github) | Shared workflows, the contributor agreement, the organisation page. |

## Contributing and licence

Pull requests are welcome, see [CONTRIBUTING.md](CONTRIBUTING.md). Report a security problem as [SECURITY.md](https://github.com/lumilang/.github/blob/main/SECURITY.md) says.

AGPL-3.0-only, see [LICENSE](LICENSE). [NOTICE](NOTICE) lists third-party inputs, [docs/licences.md](docs/licences.md) which image and board uses which licence. The licence does not grant the LumiLang name or logo.
