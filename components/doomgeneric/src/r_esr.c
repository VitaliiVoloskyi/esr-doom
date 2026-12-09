//
// esr-doom: r_esr.c - the Doom 3D view drawn by the ESR rasterizer.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// Doom's own renderer draws walls as screen columns and floors as spans.
// Here the same map is drawn as real 3D triangles through esr.h:
//
//   * every frame the BSP is walked front to back (like Doom) with frustum
//     and occlusion culling: a 1D "solid columns" buffer filled by one-sided
//     walls and closed doors, so hidden parts of the map are never submitted
//   * walls become textured quads (upper / middle / lower parts with Doom's
//     pegging rules), floors and ceilings become the subsector polygons,
//     carved from the BSP when a level loads; heights are read every frame,
//     so doors, lifts and crushers move
//   * things are camera-facing quads with their rotation frames, see-through
//     texels discarded with ESR's color-key discard (esr_set_discard_key)
//   * a pixel shader samples Doom's textures and flats, applies its light
//     tables (COLORMAP) by sector light and distance, and the current palette
//     (so damage / pickup flashes work)
//   * the sky is drawn behind everything as Doom does it (by view angle)
//
// The result goes to a 240x180 RGB565 buffer (the console's output size).
// Doom still draws the weapon, status bar, messages, menus and automap into
// its 320x200 palette screen; inside the view window that screen is filled
// with a marker color, and the compositor (port/esr_port.c) shows the ESR
// image wherever the marker is.
//

#ifdef DG_ESR_RENDER

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esr/esr.h"

#include "doomdef.h"
#include "doomstat.h"
#include "d_loop.h"
#include "i_swap.h"
#include "i_video.h"
#include "m_bbox.h"
#include "p_local.h"
#include "r_esr.h"
#include "r_local.h"
#include "r_sky.h"
#include "tables.h"
#include "v_patch.h"
#include "w_wad.h"
#include "z_zone.h"

// r_data.c (esr-doom additions)
void R_ComposeTexture(int texnum, byte *texels, byte *opaque);
int R_TextureWidth(int texnum);
int R_TextureHeight(int texnum);
extern byte *I_VideoBuffer;
void R_SetupFrame(player_t *player);   // r_main.c
void R_DrawPlayerSprites(void);        // r_things.c
extern int numtextures;

#define FX(x) ((float)(x) * (1.0f / 65536.0f))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#define NEAR_Z      4.0f
#define FAR_Z       8192.0f
#define MAX_POLY    64       // vertices of one carved floor polygon
#define MAX_VERTS   (MAX_POLY + 4)
#define DISCARD_KEY 0x0821   // RGB565 value no palette color maps to
#define LIGHT_LUT   1024     // distance light table, 4 map units per entry

// ------------------------------------------------------------------ target

static uint16_t *esr_color, *esr_depth;
static int esr_w, esr_h;
static boolean esr_ready = false;
static boolean esr_enabled = true;
static boolean frame_has_view = false;
static int view_x, view_y, view_w, view_h; // output pixels

// Marker: a palette index whose color is duplicated by another index and
// that the menu / HUD graphics never use (247 in Doom and Freedoom).
static int marker = -1, marker_twin = -1;

void R_ESR_SetTarget(uint16_t *color, uint16_t *depth, int width, int height)
{
    esr_color = color;
    esr_depth = depth;
    esr_w = width;
    esr_h = height;
    esr_ready = false;
}

void R_ESR_SetEnabled(boolean enabled)
{
    esr_enabled = enabled;
}

int R_ESR_FrameLayer(const uint16_t **color, int *marker_index)
{
    const int active = frame_has_view;

    frame_has_view = false;
    *color = esr_color;
    *marker_index = marker;
    return active;
}

// ------------------------------------------------------------------ palette

static uint16_t pal565[256];

static void UpdatePalette(void)
{
    int i;

    for (i = 0; i < 256; ++i)
    {
        uint16_t c = (uint16_t) (((colors[i].r & 0xF8) << 8) | ((colors[i].g & 0xFC) << 3)
                                 | (colors[i].b >> 3));
        if (c == DISCARD_KEY)
        {
            c ^= 0x0020; // keep the discard key unique
        }
        pal565[i] = c;
    }
}

// Indices used by one patch lump (menu / HUD graphics).
static void MarkPatchIndices(int lump, byte *used)
{
    const patch_t *patch = W_CacheLumpNum(lump, PU_CACHE);
    int length = W_LumpLength(lump);
    int width = SHORT(patch->width);
    int x;

    if (length < 8 || width <= 0 || width > 1024 || 8 + 4 * width > length)
    {
        return;
    }
    for (x = 0; x < width; ++x)
    {
        int ofs = LONG(patch->columnofs[x]);
        const byte *p = (const byte *) patch + ofs;

        if (ofs < 0 || ofs >= length)
        {
            return;
        }
        while (p < (const byte *) patch + length && p[0] != 0xff)
        {
            int k;

            for (k = 0; k < p[1] && p + 3 + k < (const byte *) patch + length; ++k)
            {
                used[p[3 + k]] = 1;
            }
            p += p[1] + 4;
        }
    }
}

static void ChooseMarker(void)
{
    const byte *playpal = W_CacheLumpName("PLAYPAL", PU_CACHE);
    byte used[256];
    int i, j, k;

    memset(used, 0, sizeof(used));
    for (i = 0; i < numlumps; ++i)
    {
        const char *n = lumpinfo[i].name;

        if (!strncasecmp(n, "M_", 2) || !strncasecmp(n, "STCFN", 5) || !strncasecmp(n, "WI", 2)
            || !strncasecmp(n, "PAUSE", 5))
        {
            MarkPatchIndices(i, used);
        }
    }
    // Prefer 247 (Doom's spare black), else any unused duplicate color.
    for (k = 0; k < 257 && marker < 0; ++k)
    {
        i = (k == 0) ? 247 : k - 1;
        if (used[i])
        {
            continue;
        }
        for (j = 0; j < 256; ++j)
        {
            if (j != i && !memcmp(playpal + 3 * i, playpal + 3 * j, 3))
            {
                marker = i;
                marker_twin = j;
                break;
            }
        }
    }
    if (marker < 0)
    {
        marker = 247; // no spare color: a rare wrong pixel is the only cost
        marker_twin = 0;
    }
    // The light tables must never produce the marker (the weapon sprite is
    // drawn by Doom into the marked view): use its twin instead.
    for (i = 0; i < NUMCOLORMAPS * 256; ++i)
    {
        if (colormaps[i] == marker)
        {
            colormaps[i] = (lighttable_t) marker_twin;
        }
    }
    printf("R_ESR: marker color %d (twin %d)\n", marker, marker_twin);
}

// ------------------------------------------------------------------ caches
//
// Textures and sprites are decoded into column-major images (texels, then a
// coverage map) in purgeable zone memory: Z_Malloc frees them when it needs
// room, so the cache never runs the game out of memory. ESR draws are
// immediate, so an image only has to live until its own draw returns.

typedef struct
{
    short width, height;
    byte data[1]; // texels[width * height], then opaque[width * height]
} image_t;

static image_t **texture_cache; // [numtextures]
static image_t **sprite_cache;  // [numspritelumps]

static image_t *NewImage(int width, int height, image_t **user)
{
    image_t *img = Z_Malloc(sizeof(image_t) + 2 * width * height, PU_CACHE, (void **) user);

    img->width = (short) width;
    img->height = (short) height;
    return img;
}

static image_t *TextureImage(int tex)
{
    if (texture_cache[tex] == NULL)
    {
        int w = R_TextureWidth(tex), h = R_TextureHeight(tex);
        image_t *img = NewImage(w, h, &texture_cache[tex]);

        R_ComposeTexture(tex, img->data, img->data + w * h);
    }
    return texture_cache[tex];
}

static image_t *SpriteImage(int lump)
{
    if (sprite_cache[lump] == NULL)
    {
        const patch_t *patch = W_CacheLumpNum(firstspritelump + lump, PU_CACHE);
        int w = SHORT(patch->width), h = SHORT(patch->height);
        image_t *img = NewImage(w, h, &sprite_cache[lump]);
        byte *texels = img->data, *opaque = img->data + w * h;
        int x;

        memset(texels, 0, 2 * w * h);
        for (x = 0; x < w; ++x)
        {
            const column_t *col = (const column_t *) ((const byte *) patch + LONG(patch->columnofs[x]));

            while (col->topdelta != 0xff)
            {
                const byte *src = (const byte *) col + 3;
                int k;

                for (k = 0; k < col->length; ++k)
                {
                    int y = col->topdelta + k;

                    if (y < h)
                    {
                        texels[x * h + y] = src[k];
                        opaque[x * h + y] = 1;
                    }
                }
                col = (const column_t *) ((const byte *) col + col->length + 4);
            }
        }
    }
    return sprite_cache[lump];
}

// ------------------------------------------------------------------ level
//
// Floor polygons: each subsector is a convex region, but Doom stores only
// the segs along its walls. The full polygon is "carved" by clipping a big
// square with every BSP partition on the way down, then with the subsector's
// own segs (the subsector is on their right side).

typedef struct
{
    float x, y;
} pt_t;

static pt_t *poly_points;  // all polygons
static int *poly_first;    // [numsubsectors]
static int *poly_count;    // [numsubsectors]
static int poly_used, poly_cap;
static int *sector_frame;  // [numsectors]: frame a sector was last visited
static int frame_count = 0;

// Keep the part of `in` on the right of the line through (x, y) along
// (dx, dy) (cross(d, p - o) <= 0), or the left part when keep_left is set.
static int ClipPoly(const pt_t *in, int n, pt_t *out, float x, float y, float dx, float dy,
                    boolean keep_left)
{
    int count = 0, i;
    const float eps = 0.01f;

    for (i = 0; i < n; ++i)
    {
        const pt_t a = in[i], b = in[(i + 1) % n];
        float da = dx * (a.y - y) - dy * (a.x - x);
        float db = dx * (b.y - y) - dy * (b.x - x);

        if (keep_left)
        {
            da = -da;
            db = -db;
        }
        if (da <= eps && count < MAX_POLY)
        {
            out[count++] = a;
        }
        if (((da < -eps) && (db > eps)) || ((da > eps) && (db < -eps)))
        {
            const float t = da / (da - db);

            if (count < MAX_POLY)
            {
                out[count].x = a.x + (b.x - a.x) * t;
                out[count].y = a.y + (b.y - a.y) * t;
                ++count;
            }
        }
    }
    return count;
}

static void StorePoly(int ss, const pt_t *p, int n)
{
    if (poly_used + n > poly_cap)
    {
        n = 0; // out of room: no floor for this one (never seen in practice)
    }
    memcpy(&poly_points[poly_used], p, n * sizeof(pt_t));
    poly_first[ss] = poly_used;
    poly_count[ss] = n;
    poly_used += n;
}

static void CarveSubsector(int ss, const pt_t *in, int n)
{
    static pt_t a[MAX_POLY], b[MAX_POLY];
    const subsector_t *sub = &subsectors[ss];
    int i;

    memcpy(a, in, n * sizeof(pt_t));
    for (i = 0; i < sub->numlines && n >= 3; ++i)
    {
        const seg_t *seg = &segs[sub->firstline + i];
        const float x1 = FX(seg->v1->x), y1 = FX(seg->v1->y);
        const float x2 = FX(seg->v2->x), y2 = FX(seg->v2->y);

        n = ClipPoly(a, n, b, x1, y1, x2 - x1, y2 - y1, false);
        memcpy(a, b, n * sizeof(pt_t));
    }
    StorePoly(ss, a, n >= 3 ? n : 0);
}

static void CarveNode(int bspnum, const pt_t *in, int n)
{
    pt_t part[MAX_POLY];
    const node_t *node;
    int side;

    if (bspnum & NF_SUBSECTOR)
    {
        CarveSubsector(bspnum == -1 ? 0 : (bspnum & ~NF_SUBSECTOR), in, n);
        return;
    }
    node = &nodes[bspnum];
    for (side = 0; side < 2; ++side)
    {
        // Child 0 is the front (right) side of the partition.
        const int m = ClipPoly(in, n, part, FX(node->x), FX(node->y), FX(node->dx), FX(node->dy),
                               side == 1);

        if (m >= 3)
        {
            CarveNode(node->children[side], part, m);
        }
        else
        {
            // Nothing left on this side: leaves below get no polygon.
            CarveNode(node->children[side], part, 0);
        }
    }
}

void R_ESR_NewLevel(void)
{
    pt_t box[4];
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    int i;

    for (i = 0; i < numvertexes; ++i)
    {
        const float x = FX(vertexes[i].x), y = FX(vertexes[i].y);

        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    minx -= 64; miny -= 64; maxx += 64; maxy += 64;
    box[0].x = minx; box[0].y = maxy; // clockwise, like Doom's right-hand rule
    box[1].x = maxx; box[1].y = maxy;
    box[2].x = maxx; box[2].y = miny;
    box[3].x = minx; box[3].y = miny;

    poly_cap = numsubsectors * 16 + 256;
    poly_points = Z_Malloc(poly_cap * sizeof(pt_t), PU_LEVEL, NULL);
    poly_first = Z_Malloc(numsubsectors * sizeof(int), PU_LEVEL, NULL);
    poly_count = Z_Malloc(numsubsectors * sizeof(int), PU_LEVEL, NULL);
    sector_frame = Z_Malloc(numsectors * sizeof(int), PU_LEVEL, NULL);
    memset(sector_frame, 0, numsectors * sizeof(int));
    for (i = 0; i < numsubsectors; ++i)
    {
        poly_first[i] = 0;
        poly_count[i] = 0;
    }
    poly_used = 0;

    if (numnodes == 0)
    {
        CarveSubsector(0, box, 4);
    }
    else
    {
        CarveNode(numnodes - 1, box, 4);
    }
    printf("R_ESR: level carved, %d subsectors, %d polygon points\n", numsubsectors, poly_used);
}

// ------------------------------------------------------------------ frame state

typedef struct
{
    float x, y, z, u, v;
} vtx_t;

typedef struct
{
    // view
    float ex, ey, ez;          // eye
    float rx, ry, fx, fy;      // right / forward (map xy)
    float sy;                  // vertical projection scale
    float za, zb;              // depth mapping
    // texture
    const byte *texels;
    const byte *opaque;
    int w, h;                  // texture size
    int wmask, hmask;          // power-of-two masks, or -1
    // light
    const lighttable_t *fixed; // fixed colormap (invulnerability, ...) or NULL
    int startmap;              // sector light: colormap at distance 0
    int fullbright;
    int shadow;                // spectre: dithered and dark
} uniforms_t;

static uniforms_t U;
static int light_lut[LIGHT_LUT];

static void VS(const void *vertex, esr_vertex_out_t *out, const void *uniforms)
{
    const vtx_t *v = (const vtx_t *) vertex;
    const uniforms_t *u = (const uniforms_t *) uniforms;
    const float dx = v->x - u->ex, dy = v->y - u->ey;
    const float xv = dx * u->rx + dy * u->ry;
    const float zv = dx * u->fx + dy * u->fy;

    out->clip_pos.x = xv;
    out->clip_pos.y = (v->z - u->ez) * u->sy;
    out->clip_pos.z = u->za * zv + u->zb;
    out->clip_pos.w = zv;
    out->varyings[0] = v->u;
    out->varyings[1] = v->v;
    out->varyings[2] = zv;
    out->varying_count = 3;
}

static inline int FloorInt(float f)
{
    return (int) (f + 32768.0f) - 32768;
}

static inline const lighttable_t *LightTable(const uniforms_t *u, float dist)
{
    int d, level;

    if (u->fixed)
    {
        return u->fixed;
    }
    if (u->fullbright)
    {
        return colormaps;
    }
    d = (int) dist >> 2;
    if (d >= LIGHT_LUT) d = LIGHT_LUT - 1;
    if (d < 0) d = 0;
    level = u->startmap - light_lut[d];
    if (level < 0) level = 0;
    if (level >= NUMCOLORMAPS) level = NUMCOLORMAPS - 1;
    return colormaps + level * 256;
}

static inline int WrapU(const uniforms_t *u, int x)
{
    return u->wmask >= 0 ? (x & u->wmask) : ((x % u->w) + u->w) % u->w;
}

static inline int WrapV(const uniforms_t *u, int y)
{
    return u->hmask >= 0 ? (y & u->hmask) : ((y % u->h) + u->h) % u->h;
}

// Walls: repeat both ways.
static uint16_t PS_Wall(const float *v, const void *uniforms)
{
    const uniforms_t *u = (const uniforms_t *) uniforms;
    const int x = WrapU(u, FloorInt(v[0])), y = WrapV(u, FloorInt(v[1]));

    return pal565[LightTable(u, v[2])[u->texels[x * u->h + y]]];
}

// Flats: 64x64, row-major.
static uint16_t PS_Flat(const float *v, const void *uniforms)
{
    const uniforms_t *u = (const uniforms_t *) uniforms;
    const int x = FloorInt(v[0]) & 63, y = FloorInt(v[1]) & 63;

    return pal565[LightTable(u, v[2])[u->texels[y * 64 + x]]];
}

// Sprites and masked walls: see-through where the image has no texel.
static uint16_t PS_Masked(const float *v, const void *uniforms)
{
    const uniforms_t *u = (const uniforms_t *) uniforms;
    int x = FloorInt(v[0]), y = FloorInt(v[1]);
    int i;

    x = u->wmask == -2 ? (x < 0 ? 0 : (x >= u->w ? u->w - 1 : x)) : WrapU(u, x);
    if (y < 0 || y >= u->h)
    {
        return DISCARD_KEY;
    }
    i = x * u->h + y;
    if (!u->opaque[i])
    {
        return DISCARD_KEY;
    }
    if (u->shadow)
    {
        // Spectres: every other texel, darkened.
        if ((x + y) & 1)
        {
            return DISCARD_KEY;
        }
        return pal565[colormaps[24 * 256 + u->texels[i]]];
    }
    return pal565[LightTable(u, v[2])[u->texels[i]]];
}

// Sky surfaces (sky ceilings, and the walls between two sky ceilings): they
// hide what is behind them, like Doom's sky, and show the sky image that
// DrawSky() put in the color buffer before anything else. The shader finds
// its own pixel from the interpolated view-space position.
static void VS_Sky(const void *vertex, esr_vertex_out_t *out, const void *uniforms)
{
    VS(vertex, out, uniforms);
    {
        const vtx_t *v = (const vtx_t *) vertex;
        const uniforms_t *u = (const uniforms_t *) uniforms;
        const float dx = v->x - u->ex, dy = v->y - u->ey;

        out->varyings[0] = dx * u->rx + dy * u->ry;   // xv
        out->varyings[1] = (v->z - u->ez) * u->sy;    // yv, scaled
    }
}

static uint16_t PS_Sky(const float *v, const void *uniforms)
{
    const float inv = 1.0f / v[2];
    int x = view_x + (int) (view_w * 0.5f * (1.0f + v[0] * inv));
    int y = view_y + (int) (view_h * 0.5f * (1.0f - v[1] * inv));

    (void) uniforms;
    if (x < view_x) x = view_x;
    if (x >= view_x + view_w) x = view_x + view_w - 1;
    if (y < view_y) y = view_y;
    if (y >= view_y + view_h) y = view_y + view_h - 1;
    return esr_color[y * esr_w + x];
}

// ------------------------------------------------------------------ helpers

static int Pow2Mask(int n)
{
    return (n > 0 && (n & (n - 1)) == 0) ? n - 1 : -1;
}

static void BindImage(const byte *texels, const byte *opaque, int w, int h)
{
    U.texels = texels;
    U.opaque = opaque;
    U.w = w;
    U.h = h;
    U.wmask = Pow2Mask(w);
    U.hmask = Pow2Mask(h);
}

static void SetSectorLight(const sector_t *sec, int contrast)
{
    int lightnum = (sec->lightlevel >> LIGHTSEGSHIFT) + extralight + contrast;

    if (lightnum < 0) lightnum = 0;
    if (lightnum >= LIGHTLEVELS) lightnum = LIGHTLEVELS - 1;
    U.startmap = ((LIGHTLEVELS - 1 - lightnum) * 2) * NUMCOLORMAPS / LIGHTLEVELS;
    U.fullbright = 0;
    U.shadow = 0;
}

static const uint16_t QUAD_IDX[6] = {0, 1, 2, 0, 2, 3};

static uint32_t DrawQuad(const vtx_t *q)
{
    esr_bind_vertex_buffer(q, 4, sizeof(vtx_t));
    return esr_draw_indexed(QUAD_IDX, 6); // pixels written
}

// ------------------------------------------------------------------ culling
//
// solid[x] = 1 once a column of the view is hidden by a wall that nothing
// can be seen past (one-sided wall or closed door). Filled front to back.

static byte solid[SCREENWIDTH];
static int solid_left; // number of columns not yet solid

static void ToView(float x, float y, float *xv, float *zv)
{
    const float dx = x - U.ex, dy = y - U.ey;

    *xv = dx * U.rx + dy * U.ry;
    *zv = dx * U.fx + dy * U.fy;
}

static float ScreenX(float xv, float zv)
{
    return view_w * 0.5f * (1.0f + xv / zv);
}

// Screen columns [*x0, *x1) covered by the 2D segment, or 0 if off screen.
static int SegRange(float x1, float y1, float x2, float y2, int *c0, int *c1)
{
    float ax, az, bx, bz, sa, sb;

    ToView(x1, y1, &ax, &az);
    ToView(x2, y2, &bx, &bz);
    // Clip to the near plane.
    if (az < NEAR_Z && bz < NEAR_Z) return 0;
    if (az < NEAR_Z)
    {
        const float t = (NEAR_Z - az) / (bz - az);
        ax += (bx - ax) * t;
        az = NEAR_Z;
    }
    else if (bz < NEAR_Z)
    {
        const float t = (NEAR_Z - bz) / (az - bz);
        bx += (ax - bx) * t;
        bz = NEAR_Z;
    }
    // Entirely beside the 90 degree frustum.
    if ((ax > az && bx > bz) || (ax < -az && bx < -bz)) return 0;
    sa = ScreenX(ax, az);
    sb = ScreenX(bx, bz);
    if (sa > sb) { const float t = sa; sa = sb; sb = t; }
    if (sa < 0) sa = 0;
    if (sb > view_w) sb = (float) view_w;
    *c0 = (int) sa;
    *c1 = (int) ceilf(sb);
    return *c1 > *c0;
}

static boolean RangeHidden(int c0, int c1)
{
    int x;

    for (x = c0; x < c1; ++x)
    {
        if (!solid[x]) return false;
    }
    return true;
}

static void MarkSolid(float x1, float y1, float x2, float y2)
{
    float ax, az, bx, bz, sa, sb;
    int x, c0, c1;

    ToView(x1, y1, &ax, &az);
    ToView(x2, y2, &bx, &bz);
    if (az < NEAR_Z && bz < NEAR_Z) return;
    if (az < NEAR_Z) { const float t = (NEAR_Z - az) / (bz - az); ax += (bx - ax) * t; az = NEAR_Z; }
    else if (bz < NEAR_Z) { const float t = (NEAR_Z - bz) / (az - bz); bx += (ax - bx) * t; bz = NEAR_Z; }
    sa = ScreenX(ax, az);
    sb = ScreenX(bx, bz);
    if (sa > sb) { const float t = sa; sa = sb; sb = t; }
    // Columns whose centers it covers, the rasterizer's own rule: walls
    // that meet at a vertex leave no column between them.
    c0 = (int) ceilf(sa - 0.5f);
    c1 = (int) ceilf(sb - 0.5f);
    if (c0 < 0) c0 = 0;
    if (c1 > view_w) c1 = view_w;
    for (x = c0; x < c1; ++x)
    {
        if (!solid[x])
        {
            solid[x] = 1;
            --solid_left;
        }
    }
}

// Is any part of a node's bounding box visible?
static boolean BoxVisible(const fixed_t *bbox)
{
    const float l = FX(bbox[BOXLEFT]), r = FX(bbox[BOXRIGHT]);
    const float b = FX(bbox[BOXBOTTOM]), t = FX(bbox[BOXTOP]);
    const float cx[4] = {l, r, r, l}, cy[4] = {b, b, t, t};
    float minx = 1e9f, maxx = -1e9f;
    int i, behind = 0, left = 0, right = 0, c0, c1;

    if (U.ex >= l && U.ex <= r && U.ey >= b && U.ey <= t)
    {
        return true; // the viewer is inside
    }
    for (i = 0; i < 4; ++i)
    {
        float xv, zv;

        ToView(cx[i], cy[i], &xv, &zv);
        if (zv < NEAR_Z) { ++behind; continue; }
        if (xv < -zv) ++left;
        if (xv > zv) ++right;
        {
            const float sx = ScreenX(xv, zv);
            if (sx < minx) minx = sx;
            if (sx > maxx) maxx = sx;
        }
    }
    if (behind == 4 || left == 4 || right == 4)
    {
        return false;
    }
    if (behind > 0)
    {
        return solid_left > 0; // crosses the near plane: can't narrow it down
    }
    c0 = minx < 0 ? 0 : (int) minx;
    c1 = maxx > view_w ? view_w : (int) ceilf(maxx);
    if (c1 <= c0) return false;
    return !RangeHidden(c0, c1);
}

// ------------------------------------------------------------------ walls

#define MAX_MASKED 256
static const seg_t *masked_segs[MAX_MASKED];
static int masked_count;

#define MAX_SPRITE_SECTORS 512
static const sector_t *sprite_sectors[MAX_SPRITE_SECTORS];
static int sprite_sector_count;

// Returns the number of pixels written (0 = hidden or nothing to draw).
static uint32_t WallQuad(const seg_t *seg, int texnum, float zbot, float ztop, float vtop,
                         float u0, float u1)
{
    vtx_t q[4];
    image_t *img;
    const float x1 = FX(seg->v1->x), y1 = FX(seg->v1->y);
    const float x2 = FX(seg->v2->x), y2 = FX(seg->v2->y);
    const float rowoff = FX(seg->sidedef->rowoffset);

    if (texnum <= 0 || ztop <= zbot)
    {
        return 0;
    }
    img = TextureImage(texnum);
    BindImage(img->data, img->data + img->width * img->height, img->width, img->height);
    q[0].x = x1; q[0].y = y1; q[0].z = zbot; q[0].u = u0; q[0].v = vtop - zbot + rowoff;
    q[1].x = x2; q[1].y = y2; q[1].z = zbot; q[1].u = u1; q[1].v = vtop - zbot + rowoff;
    q[2].x = x2; q[2].y = y2; q[2].z = ztop; q[2].u = u1; q[2].v = vtop - ztop + rowoff;
    q[3].x = x1; q[3].y = y1; q[3].z = ztop; q[3].u = u0; q[3].v = vtop - ztop + rowoff;
    return DrawQuad(q);
}

static void DrawSeg(const seg_t *seg)
{
    const line_t *line = seg->linedef;
    const side_t *side = seg->sidedef;
    const sector_t *front = seg->frontsector, *back = seg->backsector;
    const float x1 = FX(seg->v1->x), y1 = FX(seg->v1->y);
    const float x2 = FX(seg->v2->x), y2 = FX(seg->v2->y);
    const float ff = FX(front->floorheight), fc = FX(front->ceilingheight);
    const float len = sqrtf((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1));
    const float u0 = FX(seg->offset) + FX(side->textureoffset), u1 = u0 + len;
    int c0, c1, contrast = 0;

    // Back side: Doom draws walls only from their front.
    if ((x2 - x1) * (U.ey - y1) - (y2 - y1) * (U.ex - x1) >= 0)
    {
        return;
    }
    if (!SegRange(x1, y1, x2, y2, &c0, &c1) || RangeHidden(c0, c1))
    {
        return;
    }
    // Doom's "fake contrast": walls along the map axes are a bit lighter or darker.
    if (seg->v1->y == seg->v2->y) contrast = -1;
    else if (seg->v1->x == seg->v2->x) contrast = 1;
    SetSectorLight(front, contrast);

    if (back == NULL)
    {
        const int tex = texturetranslation[side->midtexture];
        const float vtop = (line->flags & ML_DONTPEGBOTTOM) ? ff + R_TextureHeight(tex) : fc;

        const uint32_t pixels = WallQuad(seg, tex, ff, fc, vtop, u0, u1);
        if (pixels > 0)
        {
            seg->linedef->flags |= ML_MAPPED; // seen: show it on the automap
        }
        MarkSolid(x1, y1, x2, y2);
        return;
    }
    {
        const float bf = FX(back->floorheight), bc = FX(back->ceilingheight);
        float worldtop = fc;
        uint32_t pixels = 0;
        boolean parts = false;

        if (front->ceilingpic == skyflatnum && back->ceilingpic == skyflatnum)
        {
            // Sky above both: no upper wall, the sky continues there.
            if (bc < fc)
            {
                vtx_t q[4];

                q[0].x = x1; q[0].y = y1; q[0].z = bc;
                q[1].x = x2; q[1].y = y2; q[1].z = bc;
                q[2].x = x2; q[2].y = y2; q[2].z = fc;
                q[3].x = x1; q[3].y = y1; q[3].z = fc;
                esr_bind_shaders(VS_Sky, PS_Sky, &U);
                DrawQuad(q);
                esr_bind_shaders(VS, PS_Wall, &U);
            }
            worldtop = bc;
        }
        if (bc < worldtop)
        {
            const int tex = texturetranslation[side->toptexture];
            const float vtop = (line->flags & ML_DONTPEGTOP) ? fc : bc + R_TextureHeight(tex);

            pixels += WallQuad(seg, tex, bc, worldtop, vtop, u0, u1);
            parts = true;
        }
        if (bf > ff)
        {
            const int tex = texturetranslation[side->bottomtexture];
            const float vtop = (line->flags & ML_DONTPEGBOTTOM) ? worldtop : bf;

            pixels += WallQuad(seg, tex, ff, bf, vtop, u0, u1);
            parts = true;
        }
        // Automap, as Doom's R_AddLine: a seen two-sided line is mapped
        // unless it is "empty" (both sides alike, nothing drawn on it).
        if (pixels > 0
            || (!parts
                && !(back->ceilingpic == front->ceilingpic && back->floorpic == front->floorpic
                     && back->lightlevel == front->lightlevel && side->midtexture == 0
                     && back->ceilingheight == front->ceilingheight
                     && back->floorheight == front->floorheight)))
        {
            seg->linedef->flags |= ML_MAPPED;
        }
        if (side->midtexture && masked_count < MAX_MASKED)
        {
            masked_segs[masked_count++] = seg;
        }
        if (bc <= ff || bf >= fc)
        {
            MarkSolid(x1, y1, x2, y2); // closed door / lift
        }
    }
}

static void DrawMaskedSeg(const seg_t *seg)
{
    const sector_t *front = seg->frontsector, *back = seg->backsector;
    const int tex = texturetranslation[seg->sidedef->midtexture];
    const float x1 = FX(seg->v1->x), y1 = FX(seg->v1->y);
    const float x2 = FX(seg->v2->x), y2 = FX(seg->v2->y);
    const float len = sqrtf((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1));
    const float u0 = FX(seg->offset) + FX(seg->sidedef->textureoffset);
    const float lo = FX(MAX(front->floorheight, back->floorheight));
    const float hi = FX(MIN(front->ceilingheight, back->ceilingheight));
    const float th = (float) R_TextureHeight(tex);
    const float rowoff = FX(seg->sidedef->rowoffset);
    float top, zb, zt;
    image_t *img;
    vtx_t q[4];

    if (tex <= 0)
    {
        return;
    }
    // Row 0 of the texture; masked middles do not repeat vertically.
    top = ((seg->linedef->flags & ML_DONTPEGBOTTOM) ? lo + th : hi) + rowoff;
    zb = MAX(top - th, lo);
    zt = MIN(top, hi);
    if (zt <= zb)
    {
        return;
    }
    SetSectorLight(front, 0);
    img = TextureImage(tex);
    BindImage(img->data, img->data + img->width * img->height, img->width, img->height);
    q[0].x = x1; q[0].y = y1; q[0].z = zb; q[0].u = u0;       q[0].v = top - zb;
    q[1].x = x2; q[1].y = y2; q[1].z = zb; q[1].u = u0 + len; q[1].v = top - zb;
    q[2].x = x2; q[2].y = y2; q[2].z = zt; q[2].u = u0 + len; q[2].v = top - zt;
    q[3].x = x1; q[3].y = y1; q[3].z = zt; q[3].u = u0;       q[3].v = top - zt;
    DrawQuad(q);
}

// ------------------------------------------------------------------ floors

static void DrawPlane(int ss, const sector_t *sec, boolean ceiling)
{
    static vtx_t v[MAX_POLY];
    static uint16_t idx[(MAX_POLY - 2) * 3];
    const int first = poly_first[ss], n = poly_count[ss];
    const float z = FX(ceiling ? sec->ceilingheight : sec->floorheight);
    const int pic = ceiling ? sec->ceilingpic : sec->floorpic;
    int i;

    if (n < 3 || (pic == skyflatnum && !ceiling))
    {
        return;
    }
    // Only the side facing the eye.
    if (ceiling ? (U.ez >= z) : (U.ez <= z))
    {
        return;
    }
    if (pic != skyflatnum)
    {
        BindImage(W_CacheLumpNum(firstflat + flattranslation[pic], PU_CACHE), NULL, 64, 64);
        SetSectorLight(sec, 0);
    }
    for (i = 0; i < n; ++i)
    {
        const pt_t p = poly_points[first + i];

        v[i].x = p.x;
        v[i].y = p.y;
        v[i].z = z;
        v[i].u = p.x;
        v[i].v = -p.y;
    }
    for (i = 0; i < n - 2; ++i)
    {
        idx[3 * i] = 0;
        idx[3 * i + 1] = (uint16_t) (i + 1);
        idx[3 * i + 2] = (uint16_t) (i + 2);
    }
    if (pic == skyflatnum)
    {
        esr_bind_shaders(VS_Sky, PS_Sky, &U);
    }
    esr_bind_vertex_buffer(v, n, sizeof(vtx_t));
    esr_draw_indexed(idx, (n - 2) * 3);
    if (pic == skyflatnum)
    {
        esr_bind_shaders(VS, PS_Flat, &U);
    }
}

// ------------------------------------------------------------------ BSP walk

static void DrawSubsector(int ss)
{
    const subsector_t *sub = &subsectors[ss];
    sector_t *sec = sub->sector;
    int i;

    if (sector_frame[sec - sectors] != frame_count)
    {
        sector_frame[sec - sectors] = frame_count;
        if (sprite_sector_count < MAX_SPRITE_SECTORS)
        {
            sprite_sectors[sprite_sector_count++] = sec;
        }
    }
    esr_bind_shaders(VS, PS_Flat, &U);
    DrawPlane(ss, sec, false);
    DrawPlane(ss, sec, true);
    esr_bind_shaders(VS, PS_Wall, &U);
    for (i = 0; i < sub->numlines; ++i)
    {
        DrawSeg(&segs[sub->firstline + i]);
    }
}

static void WalkBSP(int bspnum)
{
    while (!(bspnum & NF_SUBSECTOR))
    {
        const node_t *node = &nodes[bspnum];
        const int side = R_PointOnSide(viewx, viewy, (node_t *) node);

        // Near side first, then the far side if any of it can be seen.
        WalkBSP(node->children[side]);
        if (solid_left <= 0 || !BoxVisible(node->bbox[side ^ 1]))
        {
            return;
        }
        bspnum = node->children[side ^ 1];
    }
    DrawSubsector(bspnum == -1 ? 0 : (bspnum & ~NF_SUBSECTOR));
}

// ------------------------------------------------------------------ sprites

static void DrawThing(const mobj_t *thing)
{
    const spritedef_t *sprdef;
    const spriteframe_t *frame;
    int lump, rot = 0;
    boolean flip;
    float tx, ty, xv, zv, width, offset, top, left, ztop;
    image_t *img;
    vtx_t q[4];

    if (thing == viewplayer->mo || (unsigned) thing->sprite >= (unsigned) numsprites)
    {
        return;
    }
    tx = FX(thing->x);
    ty = FX(thing->y);
    ToView(tx, ty, &xv, &zv);
    if (zv < NEAR_Z || fabsf(xv) > zv + 128.0f)
    {
        return;
    }
    sprdef = &sprites[thing->sprite];
    if ((thing->frame & FF_FRAMEMASK) >= sprdef->numframes)
    {
        return;
    }
    frame = &sprdef->spriteframes[thing->frame & FF_FRAMEMASK];
    if (frame->rotate)
    {
        const angle_t ang = R_PointToAngle(thing->x, thing->y);

        rot = (ang - thing->angle + (unsigned) (ANG45 / 2) * 9) >> 29;
    }
    lump = frame->lump[rot];
    flip = (boolean) frame->flip[rot];
    img = SpriteImage(lump);
    width = FX(spritewidth[lump]);
    offset = FX(spriteoffset[lump]);
    top = FX(spritetopoffset[lump]);

    // Doom places the sprite's left edge `offset` pixels left of the thing
    // (mirrored when flipped), facing the screen.
    left = flip ? -(width - offset) : -offset;
    ztop = FX(thing->z) + top;
    {
        const float lx = tx + U.rx * left, ly = ty + U.ry * left;
        const float rx2 = lx + U.rx * width, ry2 = ly + U.ry * width;
        const float ua = flip ? (float) img->width : 0.0f, ub = flip ? 0.0f : (float) img->width;
        const float zb = ztop - img->height;

        q[0].x = lx;  q[0].y = ly;  q[0].z = zb;   q[0].u = ua; q[0].v = (float) img->height;
        q[1].x = rx2; q[1].y = ry2; q[1].z = zb;   q[1].u = ub; q[1].v = (float) img->height;
        q[2].x = rx2; q[2].y = ry2; q[2].z = ztop; q[2].u = ub; q[2].v = 0.0f;
        q[3].x = lx;  q[3].y = ly;  q[3].z = ztop; q[3].u = ua; q[3].v = 0.0f;
    }
    SetSectorLight(thing->subsector->sector, 0);
    U.fullbright = (thing->frame & FF_FULLBRIGHT) != 0;
    U.shadow = (thing->flags & MF_SHADOW) != 0;
    BindImage(img->data, img->data + img->width * img->height, img->width, img->height);
    U.wmask = -2; // clamp
    DrawQuad(q);
}

// ------------------------------------------------------------------ sky

static void DrawSky(void)
{
    static int column_of[SCREENWIDTH];
    const lighttable_t *cmap = fixedcolormap ? fixedcolormap : colormaps;
    image_t *img = TextureImage(texturetranslation[skytexture]);
    const int w = img->width, h = img->height;
    const float half = view_w * 0.5f;
    // Rows: Doom draws the sky 1:1 in its 200-line screen, centered on the
    // view's middle row at texture row 100.
    const float doom_rows_per_px = (float) viewheight / (float) view_h;
    int x, y;

    for (x = 0; x < view_w; ++x)
    {
        // Angle of this column; 1024 sky columns per full turn (Doom's
        // ANGLETOSKYSHIFT), the texture repeats as needed.
        const float a = atanf((half - (x + 0.5f)) / half); // left = positive
        const angle_t ang = viewangle + (angle_t) (int64_t) (a * (4294967296.0 / (2 * M_PI)));

        column_of[x] = (int) (ang >> ANGLETOSKYSHIFT) % w;
    }
    for (y = 0; y < view_h; ++y)
    {
        int row = (int) ((y + 0.5f) * doom_rows_per_px - viewheight / 2 + 100);
        uint16_t *dst = esr_color + (view_y + y) * esr_w + view_x;

        if (row < 0) row = 0;
        if (row >= h) row = h - 1;
        for (x = 0; x < view_w; ++x)
        {
            dst[x] = pal565[cmap[img->data[column_of[x] * h + row]]];
        }
    }
}

// ------------------------------------------------------------------ entry

static void InitOnce(void)
{
    esr_config_t cfg;
    int i;

    cfg.color_buffer = (uint8_t *) esr_color;
    cfg.depth_buffer = esr_depth;
    cfg.width = esr_w;
    cfg.height = esr_h;
    esr_init_ex(&cfg, ESR_FORMAT_RGB565);
    esr_set_cull_mode(ESR_CULL_NONE);
    esr_set_interp_mode(ESR_INTERP_PERSPECTIVE);
    esr_set_depth_test(1);
    esr_set_depth_func(ESR_DEPTH_LESS);

    if (texture_cache == NULL)
    {
        texture_cache = Z_Malloc(numtextures * sizeof(image_t *), PU_STATIC, NULL);
        memset(texture_cache, 0, numtextures * sizeof(image_t *));
        sprite_cache = Z_Malloc(numspritelumps * sizeof(image_t *), PU_STATIC, NULL);
        memset(sprite_cache, 0, numspritelumps * sizeof(image_t *));
        ChooseMarker();
    }
    // Doom's distance light (walls: scalelight, floors: zlight, both about
    // 1280 / distance colormap steps brighter than the sector's base).
    for (i = 0; i < LIGHT_LUT; ++i)
    {
        light_lut[i] = 1280 / (i * 4 + 2);
    }
    esr_ready = true;
}

boolean R_ESR_RenderPlayerView(player_t *player)
{
    int y, i;

    if (!esr_enabled || esr_color == NULL || poly_first == NULL)
    {
        return false;
    }
    if (!esr_ready)
    {
        InitOnce();
    }
    R_SetupFrame(player);
    UpdatePalette();
    ++frame_count;

    // View window in output pixels (320x200 -> esr_w x esr_h).
    view_x = viewwindowx * esr_w / SCREENWIDTH;
    view_y = viewwindowy * esr_h / SCREENHEIGHT;
    view_w = (viewwindowx + scaledviewwidth) * esr_w / SCREENWIDTH - view_x;
    view_h = (viewwindowy + viewheight) * esr_h / SCREENHEIGHT - view_y;

    // Doom's projection: 90 degrees across the view; its pixels are 1.2x
    // taller than wide on a 4:3 screen (320x200), and so is the vertical scale.
    {
        const float a = (float) viewangle * (float) (2.0 * M_PI / 4294967296.0);
        const float focal_y = view_w * 0.5f * ((float) esr_h / SCREENHEIGHT) / ((float) esr_w / SCREENWIDTH);

        U.ex = FX(viewx);
        U.ey = FX(viewy);
        U.ez = FX(viewz);
        U.fx = cosf(a);
        U.fy = sinf(a);
        U.rx = sinf(a);
        U.ry = -cosf(a);
        U.sy = focal_y / (view_h * 0.5f);
        U.za = (FAR_Z + NEAR_Z) / (FAR_Z - NEAR_Z);
        U.zb = -2.0f * FAR_Z * NEAR_Z / (FAR_Z - NEAR_Z);
        U.fixed = fixedcolormap;
    }

    esr_set_viewport(view_x, view_y, view_w, view_h);
    esr_clear_depth(1.0f);
    DrawSky();

    memset(solid, 0, sizeof(solid));
    solid_left = view_w;
    masked_count = 0;
    sprite_sector_count = 0;

    esr_set_discard_key(0, 0);
    WalkBSP(numnodes > 0 ? numnodes - 1 : (0 | NF_SUBSECTOR));
    NetUpdate();

    // See-through parts: masked middle textures and things.
    esr_set_discard_key(1, DISCARD_KEY);
    esr_bind_shaders(VS, PS_Masked, &U);
    for (i = 0; i < masked_count; ++i)
    {
        DrawMaskedSeg(masked_segs[i]);
    }
    for (i = 0; i < sprite_sector_count; ++i)
    {
        const mobj_t *thing;

        for (thing = sprite_sectors[i]->thinglist; thing != NULL; thing = thing->snext)
        {
            DrawThing(thing);
        }
    }
    esr_set_discard_key(0, 0);

    // Mark the view window in Doom's screen so the compositor shows ESR there,
    // then let Doom draw the weapon on top, as usual.
    for (y = 0; y < viewheight; ++y)
    {
        memset(I_VideoBuffer + (viewwindowy + y) * SCREENWIDTH + viewwindowx, marker, scaledviewwidth);
    }
    R_DrawPlayerSprites();
    NetUpdate();

    frame_has_view = true;
    return true;
}

// ------------------------------------------------------------------ melt

void R_ESR_ResolveScreen(byte *scr)
{
    static byte *inverse = NULL; // RGB444 -> palette index
    int x, y;

    if (marker < 0 || esr_color == NULL)
    {
        return;
    }
    if (inverse == NULL)
    {
        int c, i;

        inverse = Z_Malloc(4096, PU_STATIC, NULL);
        for (c = 0; c < 4096; ++c)
        {
            const int r = ((c >> 8) & 15) * 17, g = ((c >> 4) & 15) * 17, b = (c & 15) * 17;
            int best = 0, best_d = 1 << 30;

            for (i = 0; i < 256; ++i)
            {
                const int dr = colors[i].r - r, dg = colors[i].g - g, db = colors[i].b - b;
                const int d = dr * dr + dg * dg + db * db;

                if (i != marker && d < best_d)
                {
                    best_d = d;
                    best = i;
                }
            }
            inverse[c] = (byte) best;
        }
    }
    for (y = 0; y < SCREENHEIGHT; ++y)
    {
        for (x = 0; x < SCREENWIDTH; ++x)
        {
            byte *p = &scr[y * SCREENWIDTH + x];

            if (*p == marker)
            {
                const uint16_t c = esr_color[(y * esr_h / SCREENHEIGHT) * esr_w + x * esr_w / SCREENWIDTH];

                *p = inverse[((c >> 12) << 8) | (((c >> 7) & 15) << 4) | ((c >> 1) & 15)];
            }
        }
    }
}

#endif /* DG_ESR_RENDER */
