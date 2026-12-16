<img src="docs/assets/pilot-banner.jpg" alt="Pilot" width="100%" />

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Platform: BIONZ XR](https://img.shields.io/badge/Platform-BIONZ%20XR-blue)](docs/USAGE.md)
[![Sony α6700](https://img.shields.io/badge/Sony-%CE%B16700-EA5B0C)](docs/USAGE.md)
[![Firmware 2.00](https://img.shields.io/badge/Firmware-2.00-555555)](docs/USAGE.md)
[![Downloads](https://img.shields.io/github/downloads/Himpq/Pilot/total)](https://github.com/Himpq/Pilot/releases) &nbsp; · &nbsp; English · [中文](README.zh-CN.md)

Pilot is a modular extension framework for Sony cameras. It supports runtime access to AP / CP memory, writing to code regions, and loading feature modules from the SD card.

> **A7 C II fork note**: this branch additionally supports Sony ILCE-7CM2 (A7 C II, firmware 2.01). The `/modules` tree is kept from this fork, so some upstream module links above may point to modules not shipped here. A7 C II adaptation records live separately under [docs/a7c2/](docs/a7c2/README.md).

**[Usage](docs/USAGE.md) · [Development](docs/DEVELOPMENT.md) · [Research Credits](NOTICE.md)**

<table>
  <tr>
    <td width="50%"><img width="100%" alt="Pilot Manager Module Marketplace" src="gui/assets/market.png" /></td>
    <td width="50%"><img width="100%" alt="Pilot Manager Filter Marketplace" src="gui/assets/filters.png" /></td>
  </tr>
</table>

## Features

- **Video** — [2K / 4K / 5.76K OpenGate, 6K recording and oversampled 1080p](modules/video_modes) · [Shutter angle control](modules/shutter_angle)
- **Monitoring** — [Anamorphic de-squeeze](modules/desqueeze) · [Live waveform](modules/pilot_canvas) · [Handheld stability indicator](modules/handheld_assist)
- **Photography** — [Picture Profile LUTs (PPLUT1–4) for stills](modules/pplut_still)
- **Pilot Utils** — [FL2 / FL3 Creative Looks, SD card speed check bypass and shutter closing at power-off](modules/utils) · [Browse and contribute filters](filters)
- **Extensions** — [Manage modules in the camera menu](modules/menu_ui) · [Wireless debugging](modules/sdb)

[All modules](modules/README.md) · [Community modules](community.json) · [Downloads](https://github.com/Himpq/Pilot/releases)

## Discussion
Feel free to open an issue to report bugs, suggest new ideas, or share your success stories. See [docs/CONTRIBUTING.md](docs/CONTRIBUTING.md) for PRs and adding your plugin to [community.json](community.json).

## Develop

- **Module loading**: SD-card manifest (`/pilot/modules.json`) with dependency ordering.
- **Memory ops**: AP/CP read/write via `PilotApi`, async UIPC v4 batching, CP alloc helpers.
- **Hook SDK**: `sdk/pilot_general_hook.h` & `sdk/pilot_mod_util.h` for zero-boilerplate patching.
- **Logging**: SD-card I/O plus isolated framework (`log`) and per-module (`mlog`) logs.
- **SD-card loaded & crash-safe**: Only a minimal boot hook lives on the AP. Modules and `/pilot/modules.json` stay on the SD card—if a module misbehaves, pull the card or disable it in `modules.json` to recover without touching internal flash.
- **RAM-only patching**: Modules patch AP/CP memory at runtime instead of baking feature changes into persistent firmware binaries, keeping installs clean and reversible.
- **Wireless debugging (`sdb`)**: Run shell commands, push/pull SD card files, inspect logs, and access CP memory over Wi-Fi via `pilot_sdb` without repeated card swaps and cold reboots.  
---
- [Porting to a new camera / firmware](docs/PORTING.md) (中文)
- [General patch tools](tools/README.md) (中文)

## Sponsors

Thank you to our supporters — see [SPONSORS.md](SPONSORS.md).
