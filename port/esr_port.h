/**
 * esr_port.h - board-independent glue between doomgeneric and the
 * two-joystick ESP32-S3 console (also used by the desktop test harness).
 *
 *   - input: maps two analog sticks + two buttons to Doom controls
 *   - video: scales Doom's 320x200 palettized frame to 240x180 RGB565
 *            (4:3, the aspect ratio Doom was drawn for), bilinear filtered
 *   - wad:   parses the header written by tools/pack_wad.py
 */
#ifndef ESR_PORT_H
#define ESR_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- input */

/** One reading of the controls. Axes in [-1, 1], +y = stick pushed up (away). */
typedef struct {
    float lx, ly, rx, ry;
    bool  l_down, r_down;
} port_pad_t;

/** Implemented by the platform: read the sticks now. */
void port_read_pad(port_pad_t* out);

/** Implemented by the platform: milliseconds since start. */
uint32_t port_ticks_ms(void);

/** doomgeneric's DG_GetKey: polls the pad once per engine tic, posts the
 *  analog controls as joystick/mouse events, then returns queued key events. */
int port_get_key(int* pressed, unsigned char* key);

/* ---------------------------------------------------------------- video */

#define PORT_SRC_W 320
#define PORT_SRC_H 200
#define PORT_OUT_W 240
#define PORT_OUT_H 180

/** Take a new 256-entry palette (doomgeneric's `colors`, 4 bytes per entry:
 *  b, g, r, a). */
void port_set_palette(const void* colors);

/** ESR layer for the next port_scale_rows() calls: wherever the indexed frame
 *  holds `marker`, the pixel comes from `rgb565` (PORT_OUT_W x PORT_OUT_H,
 *  native RGB565, same output coordinates). marker < 0 = no layer. */
void port_set_layer(const uint16_t* rgb565, int marker);

/** Scale output rows [y0, y1) of the 320x200 indexed frame into `dst`
 *  (PORT_OUT_W pixels per row). `big_endian` = byte-swapped for SPI panels. */
void port_scale_rows(const uint8_t* src, uint16_t* dst, int y0, int y1, bool big_endian);

/* ------------------------------------------------------------------ wad */

#define PORT_WAD_HEADER_SIZE 64

typedef struct {
    uint32_t length;   /* WAD bytes after the header */
    char     name[32]; /* original file name, e.g. "freedoom1.wad" */
} port_wad_info_t;

/** Check a packed-WAD header. Returns false if `hdr` is not one. */
bool port_parse_wad_header(const uint8_t* hdr, size_t avail, port_wad_info_t* out);

/** Hand the WAD to the engine (sets DG_wad_data / _length / _name). */
void port_use_wad(const uint8_t* wad, const port_wad_info_t* info);

#ifdef __cplusplus
}
#endif

#endif /* ESR_PORT_H */
