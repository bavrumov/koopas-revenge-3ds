# A Koopa's Revenge 3DS

A native Nintendo 3DS port of **A Koopa's Revenge**, the Flash platformer by
**Lambta** in which you play one of Bowser's koopas and fight your way through the
Mushroom Kingdom to Mario's castle.

This is not an emulator. The game's SWF is recompiled ahead of time:
its vector art is rasterized into textures, its timelines become C tables, and its
ActionScript becomes C functions. A small runtime then plays all of that the way
Flash Player 6 did, drawing on the 3DS GPU at the original 20 fps.

**Status: 1.1, complete; 1.1 adds save states, 1.1.2 makes the `.cia` start from the HOME Menu, 1.1.3 opens the pause menu with L + R too, 1.1.4 fixes the `.cia`'s music (stutter, silence after sleep, a freeze on quit) and the seams between tiles, 1.1.5 removes the background's seams and ignores the press that closes the pause menu.** The whole game plays on hardware at 19–20 fps. Its
logic matches the original frame for frame: checked against Ruffle on every tick
of the training level and Bowser's Castle 1 (`docs/reference-traces.md`).

<p align="center">
  <img src="meta/banner.png" alt="banner" width="384">
</p>

## Features

- All 15 levels across five worlds, plus the pipe levels, the secret level and practice, with the original music and sounds
- **Widescreen top screen.** The level is drawn at 0.6x, so the full height fits and you see more of the level to each side than Flash showed
- **A bottom screen that adds to the game:**
  - in levels: lives, coins, babies, your shell and a progress bar
  - on the world map: a touch list of every level (locked ones greyed out, as on the map) and Save / Load
  - in menus: a touch copy of the screen, so you can tap the buttons
  - START (or L + R) pauses: resume, save / load state, music on/off, the game's own quit menu, exit
- The game's three save slots, kept on the SD card
- **Save state (suspend), new in this port.** One slot, anywhere, even mid-level: START → Save state, and Load state later, also after restarting the game. It never touches the game's own save slots.
- Runs on Old and New 3DS

## Install

### `.cia` (HOME Menu)

Scan this with FBI (*Remote Install → Scan QR Code*) to download and install the latest release:

<p align="center">
  <img src="meta/qr_cia.png" alt="QR code for the latest .cia" width="200">
</p>

Or download `koopas_revenge_3ds.cia` from the [releases](../../releases) page and install it with FBI.

The QR code links to the latest release, so scanning it again always gets the newest version.
FBI downloads without signing in to GitHub, so this only works while the repository is public.
For a private copy, put the `.cia` in `/cias/` on the SD card and install it from FBI's *SD* browser.

**Updating:** an installed `.cia` doesn't update itself. Install the new one over it, either by scanning
the QR code again or from `/cias/`. It has the same title ID, so it replaces the old version.
Saves live in `sdmc:/3ds/koopas_revenge_3ds/`, so updating keeps them, and the `.3dsx` and the
`.cia` share them.

### `.3dsx` (Homebrew Launcher)

Copy `koopas_revenge_3ds.3dsx` to `/3ds/` on your SD card and start it from the Homebrew Launcher.

Saves and a log are written to `sdmc:/3ds/koopas_revenge_3ds/`.

## Controls

| 3DS | Game |
|---|---|
| D-Pad / Circle Pad | Move; Up enters doors and pipes |
| A / B | Jump, flutter |
| X / Y | Run, fire |
| SELECT | The game's "quit level" menu |
| START, or L + R | Pause menu (bottom screen) |
| Touch | Menu buttons, the level list and Save / Load |
| Circle Pad / A (in menus) | Move the cursor and click |
| L + R + START | Quit to the Homebrew Launcher |

On the world map, L + R + SELECT is the original game's X + Y cheat (+100 lives, once).

## Building

You need [devkitPro](https://devkitpro.org/wiki/Getting_Started) with `3ds-dev`. The
converted assets are committed, so the game builds without the SWF:

```sh
make            # koopas_revenge_3ds.3dsx
make cia        # koopas_revenge_3ds.cia (needs makerom and bannertool on PATH)
```

To regenerate the assets from the original movie, you need Python 3, cairo, ffmpeg and
vorbis-tools:

```sh
python3 -m venv tools/.venv && tools/.venv/bin/pip install -r tools/requirements.txt
make assets     # downloads the SWF from lambta.co, checks its hash, converts it
```

`make host` builds a desktop version of the runtime (no window: it writes PNG frames).
It is used to test the recompiled game quickly:

```sh
build/host/koopa --frames 300 --click "20:70;145" --dump build/frames --every 10
```

## How it works

| Stage | Tool | Output |
|---|---|---|
| Parse the SWF (Flash 6, 550x400, 20 fps) | `tools/swf.py` | characters, timelines, clip events |
| Disassemble ActionScript 1 | `tools/avm1.py` | 1,373 scripts |
| Rasterize shapes and morphs at the largest size each is drawn | `tools/shapes.py` (cairo) | `romfs/shapes.pak` |
| Bake device fonts (Liberation, metric-compatible with Arial/Times/Courier) | `tools/fonts.py` | glyph atlases |
| Convert sounds (MP3 → Ogg Vorbis, Nellymoser → PCM) | `tools/audio.py` | `romfs/sounds.pak` |
| Write timelines as C tables and each script as a C function | `tools/gen.py` | `source/gen/` |

At run time, `source/runtime/` implements the Flash 6 display list, `gotoAndPlay`/`gotoAndStop`
with correct object reuse, SWF 6 value semantics, `hitTest`, buttons, `SharedObject`
and text fields. `source/3ds/` draws with citro3d, applies Flash colour transforms in
the texture combiners, uses the stencil buffer for masks, and plays audio with NDSP.

Diagnostics: the log in `sdmc:/3ds/koopas_revenge_3ds/log.txt` notes the frame rate every
200 frames and any frame over 70 ms, with where the time went. Holding L while the game
starts first times the upload of the ten largest images. On an Old 3DS, a 2 MB boss
animation frame takes about 31 ms.

## Credits

- **A Koopa's Revenge** © Lambta. The original game is free to play at [lambta.co](https://lambta.co/)
- Port structure inspired by Rena-Studios' Flash-to-3DS ports
- [stb_image, stb_vorbis](https://github.com/nothings/stb) by Sean Barrett (public domain)
- [Liberation Fonts](https://github.com/liberationfonts/liberation-fonts) (SIL Open Font License)
- [libctru](https://github.com/devkitPro/libctru) and [citro3d](https://github.com/devkitPro/citro3d)

This is a fan project and is not affiliated with Lambta or Nintendo. Mario and related
characters are trademarks of Nintendo.
