//
// esr-doom: r_esr.h - the ESR-rendered 3D view (see r_esr.c).
// GPL v2 or later.
//
#ifndef R_ESR_H
#define R_ESR_H

#include <stdint.h>

#include "doomtype.h"

// Output buffers for the 3D view: RGB565 color and 16-bit depth,
// width x height (the console's output size, 240x180).
void R_ESR_SetTarget(uint16_t *color, uint16_t *depth, int width, int height);

// false = use Doom's original renderer (for comparisons).
void R_ESR_SetEnabled(boolean enabled);

// After a frame: 1 if its view was drawn by ESR. Then *color is the ESR
// image and Doom's screen holds *marker_index wherever it shows through.
int R_ESR_FrameLayer(const uint16_t **color, int *marker_index);

#endif
