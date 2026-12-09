# Changes to doomgeneric

The engine in `components/doomgeneric/src` is
[doomgeneric](https://github.com/ozkl/doomgeneric) at commit `e257a09`
(GPL v2 or later; it is derived from Chocolate Doom and id Software's 1997
source release). The first commit of this repository imports it unchanged.
Every local change is marked `esr-doom` in the source and enabled only by the
defines below, so the desktop and SDL builds of upstream are unaffected.

| File | Define | Change |
|---|---|---|
| `w_file_memory.c` (new) | `DG_MEMORY_WAD` | WAD file class for an IWAD already in memory (memory-mapped flash). Lumps are returned as pointers into flash instead of being copied into the zone heap. |
| `w_file.c` | `DG_MEMORY_WAD` | Try the memory WAD class before stdio. |
| `d_iwad.c` | `DG_MEMORY_WAD` | `D_FindWADByName` finds the in-memory IWAD by name (there is no file system for it). |
| `m_menu.c` | `DG_MEMORY_WAD` | Choosing an episode whose first map is not in the (packed) IWAD shows a message instead of stopping with an error. |
| `m_menu.c` | `DG_MEMORY_WAD` | An empty save slot gets the name "SAVE n", so saving works without a keyboard. |
| `i_video.c` | `DG_FAST_VIDEOBUFFER` | The 320x200 screen buffer comes from `DG_AllocFast()` (internal SRAM on the ESP32) instead of the zone heap (PSRAM). |
| `m_config.c` | `DG_CONFIG_DIR` | Configuration and saves go to a directory set at build time (`/data/` on the device). |
| `m_config.c` | (none) | The save game directory path has no doubled `/` when the configuration directory ends with one. |

Everything outside `components/doomgeneric` (the port layer, the ESP32
board code, the WAD packer and the desktop test harness) is new code for
this project, under the same licence (GPL v2 or later, see `LICENSE`).
`main/joystick.c/.h` and the display init sequence in `main/lcd.c` come from
the ESR project's `platform/esp32` drivers.
