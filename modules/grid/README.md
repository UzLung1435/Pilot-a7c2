# Pilot: Composition Guides (`pilot_grid.so`)

[中文](README.zh-CN.md) · English

Applicable body: **Sony ILCE-6700 (firmware 2.00)**

Status: **host-tested (109 checks green) · cross-compiled, `-Werror` clean, release verifier passing · verified on hardware (ILCE-6700 firmware 2.00)**

Sony ships exactly one framing aid on this body: the rule-of-thirds grid. This
module adds the rest of what other bodies and other makers offer, drawn on Live
View as a `pilot_canvas` overlay:

| Guide | What it shows |
|---|---|
| Off | Nothing — the layer is released, not drawn blank |
| Thirds | Rule of thirds |
| Golden | Golden section (0.382 / 0.618) |
| Diagonal | Thirds plus both corner-to-corner diagonals |
| 1:1 Square | A square frame centred in the 3:2 live view |
| 2.39:1 Cinema | Scope letterbox band |
| 2.35:1 Cinema | CinemaScope letterbox band |
| Center Cross | Centre cross only, drawn 2 px so it survives a bright sky |

A separate **Guide Opacity** option offers 25 / 50 / 75 / 100 %.

## Safety

- **Patches nothing.** No RAM patch, no `mprotect`, no write to `appFw.so`,
  `/cp/`, WBI, `/setting/` or any flash location. The module's entire effect is
  the pixels it hands to `pilot_canvas`.
- **Battery-pull safe.** Because nothing outside RAM is ever touched, pulling
  the battery leaves no residue: the guide simply disappears with the process.
- **Ships off.** With no `config.txt`, or with the guide set to `Off`, no layer
  is claimed at all. The module is fully inert until you pick a guide.
- **Never steals SigmaUI's layer.** `pilot_canvas` offers two shared texture
  layers, one of which SigmaUI takes while its menu is open. The layer is
  claimed lazily inside `grid_render()`, never at module init, and released
  again as soon as the guide is switched off — so a loaded-but-disabled module
  costs SigmaUI nothing. If both layers happen to be taken, the module reports
  unavailable and retries on the next menu change instead of stealing one.
- **Inert without `pilot_canvas.so`.** Every canvas symbol is resolved with
  `dlsym` at call time and a failed lookup is *not* cached, because load order
  is the user's decision and the layer API may appear later. When the provider
  is missing the menu description says `Needs pilot_canvas.so 0.5.0+` and a
  one-line banner explains why the screen did not change.

## Requirements

`pilot_menu_ui.so` (menu entry) and `pilot_canvas.so` (the drawing surface).
List them **before** `pilot_grid.so` in `/pilot/modules.json`:

```json
{
  "modules": {
    "pilot_menu_ui.so": true,
    "pilot_canvas.so": true,
    "pilot_grid.so": true
  }
}
```

## How it draws

The overlay coordinate space is fixed by `pilot_canvas` at 640×480
(`CANVAS_SCREEN_W/H`, `TEX_OVERLAY_MAX_W/H`); Sony scales that to the actual
display, so LCD and EVF stay consistent and no per-output switch is needed.

Frames are `0xRGBA4444`, packed exactly like `sigma_argb_to_rgba4444()` — a
zero alpha writes a zero pixel, so the transparent parts of a frame cost the
compositor nothing. Each line is white with a one-pixel dark edge: a white
hairline vanishes against a bright sky and a black one against a night scene.
Every outline is written before any core, so one line's dark edge never paints
over its neighbour's white core.

## Layout

| File | Role |
|---|---|
| `pilot_grid_geom.c/.h` | Guide geometry + RGBA4444 rasteriser. No SDK dependency at all, so the whole file links into the host test. |
| `pilot_grid.c/.h` | `pilot_canvas` shared-layer plumbing: lazy acquire, draw, clear, release. |
| `pilot_grid_main.c` | Module entry, MenuUI registration, config persistence. No worker thread. |
| `localization.h` | EN/ZH/DE strings. `toast_*` stays ASCII in **all** languages — see below. |
| `tests/test_grid.c` | Host unit test, links the real geometry implementation. |

### Why the toast is ASCII in all languages

`toast_unavailable` goes through the MenuUI banner, which renders with Sony's
native recording-time font (RID `0x0207A018`). That font carries digits and
Latin only, so any CJK character there renders as a tofu box. The menu labels
and `desc_*` strings are safe to translate because SigmaUI draws its own
pre-rasterised YaHei glyphs for those.

## Build

```bash
bash build.sh                 # native cross toolchain
bash ../../toolchain/build_module.sh grid pilot_grid.so \
     pilot_grid_geom.c pilot_grid.c pilot_grid_main.c   # zig cc wrapper
```

Host test (no camera needed):

```bash
cc -std=c11 -O1 -Wall -Wextra -o test_grid tests/test_grid.c && ./test_grid
# 109 passed, 0 failed
```

## Hardware verification

Run on an ILCE-6700 (firmware 2.00): **all 8 guides and all 4 opacity levels
were exercised one by one, 13 `GRID_APPLY` calls all `ok=1`**, including one
`mode=off` that correctly released the layer (`layer=0`). The selection
survives reboots: `GRID_MENU_READY mode=diagonal alpha=1 provider=1 model=a6700`
→ `GRID_APPLY trigger=boot mode=diagonal alpha=1 ok=1 layer=1`.

Representative log (one full sweep):

```
GRID_APPLY trigger=menu mode=golden       alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=diagonal     alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=square_1_1   alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=cinema_2_39  alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=cinema_2_35  alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=center_cross alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=off          alpha=2 ok=1 layer=0   <- layer released
GRID_APPLY trigger=menu mode=diagonal     alpha=0 ok=1 layer=1
GRID_APPLY trigger=menu mode=diagonal     alpha=1 ok=1 layer=1
GRID_APPLY trigger=menu mode=diagonal     alpha=2 ok=1 layer=1
GRID_APPLY trigger=menu mode=diagonal     alpha=3 ok=1 layer=1
```

## Known limits

- Guides are drawn at 640×480 and stretched to the display, so a hairline is
  not exactly 1 LCD pixel wide.
- The 1:1 and letterbox guides mark a **frame inside the current live view**.
  They do not change the recording aspect ratio — use `video_modes` for that.
