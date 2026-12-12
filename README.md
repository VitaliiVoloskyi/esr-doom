# esr-doom

The real Doom engine on the ESR console: ESP32-S3 (N16R8), ST7789 240x320
display, two analog joysticks with push buttons.

It is a port of **[doomgeneric](https://github.com/ozkl/doomgeneric)**, the
portable version of the Doom source code that id Software released under the
GNU GPL. This repository contains **no game data**. You supply the WAD:

| WAD | What it is | Fits? |
|---|---|---|
| `freedoom1.wad` from [Freedoom](https://freedoom.github.io) | Free replacement game data (BSD licence), Doom 1 style | Episode 1 (the packer picks it automatically) |
| `doom1.wad` | Doom shareware episode, freely distributable | Yes, whole |
| `doom.wad` / `doom2.wad` | Your own copy of Doom / Doom II (Steam, GOG) | Probably (sound and music are removed first) |

The project is GPL v2 or later (see `LICENSE`), separate from ESR's own code.
Engine changes are listed in `PATCHES.md`.

## Controls

| In game | | In menus | |
|---|---|---|---|
| Left stick | walk / strafe (push far = run) | Either stick | move the cursor |
| Right stick left / right | turn (analog, fine near the centre) | Right button | select / yes |
| Right stick up | next weapon | Left button | back / no |
| Right stick down | automap on / off | Both buttons | close the menu |
| Right button | fire | | |
| Left button | use (doors, switches, respawn) | | |
| Both buttons | menu (save, load, options, ...) | | |

At the title screen any button opens the menu. Save slots get the name
"SAVE n" automatically.

## Build and flash

Needs [PlatformIO](https://platformio.org) (CLI or the VS Code extension).

```bash
# 0. Get the code with the ESR rasterizer (a git submodule)
git clone --recursive https://github.com/VitaliiVoloskyi/esr-doom
cd esr-doom          # (already cloned? run: git submodule update --init)

# 1. Pack the WAD for the flash partition (removes sound/music, aligns lumps)
python3 tools/pack_wad.py ~/Downloads/freedoom-0.13.0/freedoom1.wad

# 2. Flash the WAD once (about 10 MB, takes a minute)
pio run -t upload_wad

# 3. Build and flash the firmware, watch the log (prints FPS every 5 s)
pio run -t upload -t monitor
```

Re-flashing the firmware does not erase the WAD or your saves. To play a
different WAD, repeat steps 1 and 2.

If the screen turns **blue** at boot, no WAD is in flash yet (step 2).
**Red** means the partition table is wrong; build and upload again with this
project's `partitions.csv`.

If a stick works the wrong way up, build with `-DDOOM_INVERT_Y=0` (add
`build_flags = -DDOOM_INVERT_Y=0` to `platformio.ini`).

## How it works

```
 core 1                                       core 0
 Doom engine (doomgeneric_Tick)               display task
   game logic, menus, status bar, weapon        bilinear scale of the 320x200
     -> 320x200, 8-bit palette        --->        screen to 240x180 (4:3)
   3D view -> ESR rasterizer                    ESR image where the screen
     -> 240x180 RGB565 + depth        --->        holds the view marker
                                                SPI DMA to the ST7789 (40 MHz)
```

### The 3D view is drawn by ESR

Doom's own renderer (screen columns and spans) is replaced by the ESR
triangle rasterizer (`components/doomgeneric/src/r_esr.c`, using `esr.h`):

* **Walls** are textured quads, upper / middle / lower parts with Doom's
  texture pegging rules.
* **Floors and ceilings** are the polygons of the map's subsectors, carved
  from the BSP tree when a level loads. Heights are read every frame, so
  doors, lifts and crushers move.
* **Things** are camera-facing quads with their 8 rotation frames;
  see-through pixels are dropped with ESR's color-key discard.
* **Light**: the pixel shader uses Doom's COLORMAP tables by sector light and
  distance, and the current palette, so damage and pickup flashes,
  light goggles and invulnerability look as in Doom.
* **Sky**: drawn by view angle behind everything, as Doom does.
* **Culling**: the BSP is walked front to back. Walls nothing can be seen
  past fill a screen-column buffer, and map nodes hidden behind it are
  skipped, so the hidden parts of a level cost nothing.

Doom still draws the status bar, weapon, messages, menus and automap into its
320x200 screen. In the view window that screen is filled with a spare palette
color (the "marker"), and the display task shows the ESR image wherever it
finds it. The ESR image is drawn straight at the output size (240x180), so no
3D pixel is scaled.

ESR comes from the [ESR repository](https://github.com/MaksIMMum/ESR), a git
submodule in `ESR/` pinned to a tested commit (set `ESR_DIR` to build against
another checkout).

* **WAD in flash.** `tools/pack_wad.py` writes a 64-byte header plus the WAD,
  every lump 4-byte aligned (the Xtensa CPU faults on unaligned 32-bit reads).
  The firmware memory-maps the `wad` partition, and the engine reads lumps
  straight from flash; nothing is copied into RAM.
* **Memory.** The engine's zone heap (6 MB) is in PSRAM. The engine task's
  stack (48 KB, static), ESR's color buffer (86 KB) and the DMA stripes are in
  internal SRAM. ESR's depth buffer (86 KB) goes there too if it fits, else to
  PSRAM (the boot log says which). Doom's screen and the frame handed to the
  display are in PSRAM.
* **Picture.** 320x200 is scaled to 240x180, Doom's intended 4:3 shape,
  centred on the panel.
* **Saves** and the config file live on a 1 MB FAT partition (`/data`).
* **Packing Freedoom.** `freedoom1.wad` is 28.8 MB and flash has room for
  13.6 MB, so the packer keeps episode 1, removes sound and music, and blanks
  wall graphics no episode-1 texture uses. Demos of removed maps are replaced
  by an episode-1 demo. The other episodes show "not in the packed WAD" in
  the menu.

Flash layout (`partitions.csv`, 16 MB):

| Partition | Offset | Size | |
|---|---|---|---|
| factory | 0x10000 | 2 MB | firmware |
| wad | 0x210000 | 13.6 MB | packed WAD |
| storage | 0xF00000 | 1 MB | FAT: saves, config |

## Desktop test

The same engine and port code run on a PC without a window. Input comes from
a script, and screenshots show exactly what the 240x320 panel shows. The WAD
is mapped read-only, like flash.

```bash
cd desktop
make run    # tour: menus, new game, walk, fire, automap, save, load -> out/*.ppm
make soak   # 4 minutes of random play

# Same tour with Doom's original renderer, to compare against ESR
DOOM_RENDERER=classic ./doom_headless ../wad/packed.bin out_classic tour
```

## Limits

* No sound (the console has no speaker).
* "Quit Game" restarts the board.
* Only Doom 1 style episodes are trimmed to fit. `freedoom2.wad` (Doom II
  maps, 24 MB without audio) does not fit.
