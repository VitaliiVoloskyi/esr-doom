/**
 * esr_port.c - see esr_port.h.
 *
 * Part of esr-doom, which is licensed under the GNU GPL v2 or later
 * (it links with the doomgeneric engine).
 *
 * Controls
 *   In game                              In menus
 *   Left stick   walk / strafe           Either stick   move the cursor
 *                (pushed far = run)
 *   Right stick  left/right = turn       Right button   select (yes)
 *                up   = next weapon      Left button    back (no)
 *                down = automap
 *   Right button fire                    Both buttons   close the menu
 *   Left button  use (doors, switches)
 *   Both buttons menu
 */
#include "esr_port.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "d_event.h"
#include "doomkeys.h"
#include "doomstat.h"
#include "m_controls.h"

/* m_menu.c state (not in a header). */
extern int     messageToPrint;
extern boolean messageNeedsInput;

/* w_file_memory.c */
extern const byte*  DG_wad_data;
extern unsigned int DG_wad_length;
extern const char*  DG_wad_name;

/* ================================================================ input */

#define STICK_MOVE   0.30f  /* walk / strafe threshold          */
#define STICK_RUN    0.80f  /* stick pushed this far = run      */
#define STICK_FLICK  0.70f  /* right stick up/down actions      */
#define STICK_NAV    0.60f  /* menu cursor                      */
#define TURN_MAX     190.0f /* mouse units per tic at full tilt */
#define TURN_CURVE   1.6f   /* >1 = finer aim near the centre   */
#define NAV_DELAY_MS 350
#define NAV_REPEAT_MS 110

/* Joystick button bits, matching the engine's joyb_* bindings below. */
enum { JB_FIRE = 0, JB_STRAFE = 1, JB_SPEED = 2, JB_USE = 3, JB_NEXTWEAPON = 4 };

#define KEYQ_SIZE 32
static struct {
    unsigned char key[KEYQ_SIZE];
    unsigned char pressed[KEYQ_SIZE];
    int head, tail;
} s_q;

static void key_push(int pressed, unsigned char key) {
    const int next = (s_q.tail + 1) % KEYQ_SIZE;
    if (next == s_q.head) return; /* full: drop */
    s_q.key[s_q.tail] = key;
    s_q.pressed[s_q.tail] = (unsigned char)pressed;
    s_q.tail = next;
}

static void key_tap(unsigned char key) {
    key_push(1, key);
    key_push(0, key);
}

static struct {
    bool l_prev, r_prev;
    bool latch;        /* both buttons went down: ignore buttons until both are up */
    bool rdown_prev;   /* right stick down (automap) */
    int  nav_key;      /* menu cursor key held, 0 = none */
    uint32_t nav_next; /* next auto-repeat time */
    bool was_menu;
} s_in;

static void post_event(evtype_t type, int d1, int d2, int d3, int d4) {
    event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.data1 = d1;
    ev.data2 = d2;
    ev.data3 = d3;
    ev.data4 = d4;
    D_PostEvent(&ev);
}

static int axis_dir(float v, float threshold) {
    return v > threshold ? 1 : (v < -threshold ? -1 : 0);
}

static void poll_menu(const port_pad_t* p, bool l_edge, bool r_edge, uint32_t now) {
    /* Cursor: whichever stick is pushed further. */
    const float x = fabsf(p->lx) > fabsf(p->rx) ? p->lx : p->rx;
    const float y = fabsf(p->ly) > fabsf(p->ry) ? p->ly : p->ry;
    int key = 0;
    if (fabsf(y) >= fabsf(x)) {
        if (y > STICK_NAV) key = KEY_UPARROW;
        else if (y < -STICK_NAV) key = KEY_DOWNARROW;
    } else {
        if (x > STICK_NAV) key = KEY_RIGHTARROW;
        else if (x < -STICK_NAV) key = KEY_LEFTARROW;
    }
    if (key != s_in.nav_key) {
        if (key) key_tap((unsigned char)key);
        s_in.nav_next = now + NAV_DELAY_MS;
    } else if (key && (int32_t)(now - s_in.nav_next) >= 0) {
        key_tap((unsigned char)key);
        s_in.nav_next = now + NAV_REPEAT_MS;
    }
    s_in.nav_key = key;

    const bool question = messageToPrint && messageNeedsInput;
    if (r_edge) key_tap(question ? 'y' : KEY_ENTER);
    if (l_edge) key_tap(question ? 'n' : KEY_BACKSPACE);
}

static void poll_game(const port_pad_t* p, bool buttons_ok) {
    int buttons = 0;
    if (buttons_ok && p->r_down) buttons |= 1 << JB_FIRE;
    if (buttons_ok && p->l_down) buttons |= 1 << JB_USE;
    if (sqrtf(p->lx * p->lx + p->ly * p->ly) > STICK_RUN) buttons |= 1 << JB_SPEED;
    if (p->ry > STICK_FLICK) buttons |= 1 << JB_NEXTWEAPON; /* engine acts on the press */

    const bool rdown = p->ry < -STICK_FLICK;
    if (rdown && !s_in.rdown_prev) key_tap((unsigned char)key_map_toggle);
    s_in.rdown_prev = rdown;

    /* joyymove < 0 = forward; joystrafemove > 0 = right. */
    post_event(ev_joystick, buttons, 0, -axis_dir(p->ly, STICK_MOVE), axis_dir(p->lx, STICK_MOVE));

    /* Turning as mouse motion: analog, with a curve for fine aiming. */
    const float a = fabsf(p->rx);
    int turn = (int)(powf(a, TURN_CURVE) * TURN_MAX + 0.5f);
    if (p->rx < 0) turn = -turn;
    post_event(ev_mouse, 0, turn, 0, 0);
}

static void port_poll(void) {
    port_pad_t p;
    memset(&p, 0, sizeof(p));
    port_read_pad(&p);
    const uint32_t now = port_ticks_ms();

    /* Our button layout (config files may hold other values). */
    joybfire = JB_FIRE;
    joybstrafe = JB_STRAFE;
    joybspeed = JB_SPEED;
    joybuse = JB_USE;
    joybnextweapon = JB_NEXTWEAPON;
    joybprevweapon = -1;

    const bool both = p.l_down && p.r_down;
    if (both && !s_in.latch) {
        s_in.latch = true;
        key_tap(KEY_ESCAPE); /* open / close the menu */
    }
    if (!p.l_down && !p.r_down) s_in.latch = false;
    const bool l_edge = p.l_down && !s_in.l_prev && !s_in.latch;
    const bool r_edge = p.r_down && !s_in.r_prev && !s_in.latch;
    s_in.l_prev = p.l_down;
    s_in.r_prev = p.r_down;

    if (menuactive) {
        if (!s_in.was_menu) post_event(ev_joystick, 0, 0, 0, 0); /* release everything */
        poll_menu(&p, l_edge, r_edge, now);
    } else {
        s_in.nav_key = 0;
        poll_game(&p, !s_in.latch);
    }
    s_in.was_menu = menuactive;
}

int port_get_key(int* pressed, unsigned char* key) {
    /* The engine calls this in a loop once per tic until it returns 0 (or
     * after a key release); poll the pad at the start of each round. */
    static bool polled = false;
    if (!polled) {
        polled = true;
        port_poll();
    }
    if (s_q.head != s_q.tail) {
        *key = s_q.key[s_q.head];
        *pressed = s_q.pressed[s_q.head];
#ifdef PORT_DEBUG
        printf("[port] t=%u key %d %s menu=%d\n", (unsigned)port_ticks_ms(), *key, *pressed ? "down" : "up", menuactive);
#endif
        s_q.head = (s_q.head + 1) % KEYQ_SIZE;
        return 1;
    }
    polled = false;
    return 0;
}

/* ================================================================ video */

/* Palette split for SWAR blending: R and B in one word, G in another. */
static uint32_t s_pal_rb[256], s_pal_g[256];

/* Source sample positions, 8.8 fixed point, per output column / row. */
static uint16_t s_x0[PORT_OUT_W], s_y0[PORT_OUT_H];
static uint8_t  s_xw[PORT_OUT_W], s_yw[PORT_OUT_H];
static bool     s_maps_ready = false;

static void build_maps(void) {
    for (int x = 0; x < PORT_OUT_W; ++x) {
        int f = ((2 * x + 1) * PORT_SRC_W * 256) / (2 * PORT_OUT_W) - 128;
        if (f < 0) f = 0;
        int i = f >> 8;
        if (i >= PORT_SRC_W - 1) i = PORT_SRC_W - 2, f = (i << 8) | 255;
        s_x0[x] = (uint16_t)i;
        s_xw[x] = (uint8_t)(f & 255);
    }
    for (int y = 0; y < PORT_OUT_H; ++y) {
        int f = ((2 * y + 1) * PORT_SRC_H * 256) / (2 * PORT_OUT_H) - 128;
        if (f < 0) f = 0;
        int i = f >> 8;
        if (i >= PORT_SRC_H - 1) i = PORT_SRC_H - 2, f = (i << 8) | 255;
        s_y0[y] = (uint16_t)i;
        s_yw[y] = (uint8_t)(f & 255);
    }
    s_maps_ready = true;
}

void port_set_palette(const void* colors) {
    const uint8_t* c = (const uint8_t*)colors; /* b, g, r, a */
    for (int i = 0; i < 256; ++i) {
        const uint32_t b = c[4 * i + 0], g = c[4 * i + 1], r = c[4 * i + 2];
        s_pal_rb[i] = (r << 16) | b;
        s_pal_g[i] = g << 8;
    }
}

static const uint16_t* s_layer = NULL;
static int s_marker = -1;

void port_set_layer(const uint16_t* rgb565, int marker) {
    s_layer = rgb565;
    s_marker = rgb565 ? marker : -1;
}

/* RGB565 -> the split SWAR form of the palette tables. */
static inline uint32_t rb_of(uint16_t c) {
    const uint32_t r = (uint32_t)(c >> 11) << 3, b = (uint32_t)(c & 31) << 3;
    return ((r | (r >> 5)) << 16) | (b | (b >> 5));
}
static inline uint32_t g_of(uint16_t c) {
    const uint32_t g = (uint32_t)((c >> 5) & 63) << 2;
    return (g | (g >> 6)) << 8;
}

void port_scale_rows(const uint8_t* src, uint16_t* dst, int y0, int y1, bool big_endian) {
    if (!s_maps_ready) build_maps();
    const int marker = s_marker;
    for (int y = y0; y < y1; ++y) {
        const uint8_t* ra = src + (size_t)s_y0[y] * PORT_SRC_W;
        const uint8_t* rb = ra + PORT_SRC_W;
        const uint32_t wy = s_yw[y], iy = 256 - wy;
        uint16_t* out = dst + (size_t)(y - y0) * PORT_OUT_W;
        const uint16_t* layer = s_layer ? s_layer + (size_t)y * PORT_OUT_W : NULL;
        for (int x = 0; x < PORT_OUT_W; ++x) {
            const int sx = s_x0[x];
            const uint32_t wx = s_xw[x], ix = 256 - wx;
            const uint8_t a0 = ra[sx], a1 = ra[sx + 1], b0 = rb[sx], b1 = rb[sx + 1];
            uint32_t p_rb[4] = {s_pal_rb[a0], s_pal_rb[a1], s_pal_rb[b0], s_pal_rb[b1]};
            uint32_t p_g[4] = {s_pal_g[a0], s_pal_g[a1], s_pal_g[b0], s_pal_g[b1]};
            if (marker >= 0) {
                /* The 3D view: ESR pixels where Doom's screen holds the marker. */
                const int m = (a0 == marker) + (a1 == marker) + (b0 == marker) + (b1 == marker);
                if (m == 4) {
                    const uint16_t c = layer[x];
                    out[x] = big_endian ? (uint16_t)((c >> 8) | (c << 8)) : c;
                    continue;
                }
                if (m) {
                    const uint16_t c = layer[x];
                    const uint32_t crb = rb_of(c), cg = g_of(c);
                    if (a0 == marker) p_rb[0] = crb, p_g[0] = cg;
                    if (a1 == marker) p_rb[1] = crb, p_g[1] = cg;
                    if (b0 == marker) p_rb[2] = crb, p_g[2] = cg;
                    if (b1 == marker) p_rb[3] = crb, p_g[3] = cg;
                }
            }
            /* Horizontal then vertical blend, two channels per multiply. */
            const uint32_t top_rb = ((p_rb[0] * ix + p_rb[1] * wx) >> 8) & 0x00FF00FF;
            const uint32_t bot_rb = ((p_rb[2] * ix + p_rb[3] * wx) >> 8) & 0x00FF00FF;
            const uint32_t top_g = ((p_g[0] * ix + p_g[1] * wx) >> 8) & 0x0000FF00;
            const uint32_t bot_g = ((p_g[2] * ix + p_g[3] * wx) >> 8) & 0x0000FF00;
            const uint32_t rbv = ((top_rb * iy + bot_rb * wy) >> 8) & 0x00FF00FF;
            const uint32_t gv = ((top_g * iy + bot_g * wy) >> 8) & 0x0000FF00;
            const uint32_t r = rbv >> 16, g = gv >> 8, b = rbv & 0xFF;
            const uint16_t px = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            out[x] = big_endian ? (uint16_t)((px >> 8) | (px << 8)) : px;
        }
    }
}

/* ================================================================== wad */

bool port_parse_wad_header(const uint8_t* hdr, size_t avail, port_wad_info_t* out) {
    if (avail < PORT_WAD_HEADER_SIZE || memcmp(hdr, "ESRDOOM1", 8) != 0) return false;
    uint32_t len, off;
    memcpy(&len, hdr + 8, 4);
    memcpy(&off, hdr + 12, 4);
    if (off != PORT_WAD_HEADER_SIZE || len < 12 || len > avail - PORT_WAD_HEADER_SIZE) return false;
    out->length = len;
    memcpy(out->name, hdr + 16, sizeof(out->name));
    out->name[sizeof(out->name) - 1] = '\0';
    return out->name[0] != '\0';
}

void port_use_wad(const uint8_t* wad, const port_wad_info_t* info) {
    DG_wad_data = wad;
    DG_wad_length = info->length;
    DG_wad_name = info->name;
}
