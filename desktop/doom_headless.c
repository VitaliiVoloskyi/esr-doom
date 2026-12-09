/**
 * doom_headless.c - run esr-doom on a PC without a window, for testing.
 *
 *   ./doom_headless ../wad/packed.bin [out_dir] [script]
 *
 * Same engine, same port layer (input mapping, 240x180 scaler, packed WAD)
 * as the ESP32 build. The WAD is mapped read-only, like flash, so any engine
 * write into lump data crashes here instead of on the device. Time is
 * virtual (deterministic). The stick input follows a script; the panel image
 * (240x320, frame centred like on the device) is saved as PPM screenshots.
 *
 * Scripts: "tour" (menus, walk, fight, automap, save) and "soak" (minutes of
 * random input).
 */
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "doomgeneric.h"
#include "doomstat.h"
#include "i_video.h"
#include "esr_port.h"
#include "r_esr.h"

#define PANEL_W 240
#define PANEL_H 320
#define OUT_Y   ((PANEL_H - PORT_OUT_H) / 2)

static uint16_t s_panel[PANEL_H][PANEL_W];
static uint16_t s_esr_color[PORT_OUT_H * PORT_OUT_W], s_esr_depth[PORT_OUT_H * PORT_OUT_W];
static uint32_t s_now_ms = 0;
static const char* s_out_dir = ".";
static const char* s_script = "tour";
static int s_frames = 0;
static unsigned s_rng = 12345;

/* ------------------------------------------------------------ platform */

void DG_Init(void) {}

void DG_SleepMs(uint32_t ms) { s_now_ms += ms ? ms : 1; }

uint32_t DG_GetTicksMs(void) { return s_now_ms; }

uint32_t port_ticks_ms(void) { return s_now_ms; }

void DG_SetWindowTitle(const char* title) { (void)title; }

void* DG_AllocFast(size_t size) { return malloc(size); }

int DG_GetKey(int* pressed, unsigned char* key) { return port_get_key(pressed, key); }

static void save_panel(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", s_out_dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", PANEL_W, PANEL_H);
    for (int y = 0; y < PANEL_H; ++y)
        for (int x = 0; x < PANEL_W; ++x) {
            const uint16_t c = s_panel[y][x];
            const unsigned char rgb[3] = {(unsigned char)((c >> 11) << 3), (unsigned char)(((c >> 5) & 63) << 2),
                                          (unsigned char)((c & 31) << 3)};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

/* Screenshots: virtual time (ms) -> name. */
typedef struct { uint32_t t; const char* name; } shot_t;
static const shot_t TOUR_SHOTS[] = {
    {2500, "01_title"},       {3900, "02_menu"},          {5800, "03_skill"},
    {9300, "04_e1m1"},        {11300, "05_walked"},       {13500, "06_turned"},
    {14200, "07_firing"},     {16700, "08_weapon"},       {17600, "09_automap"},
    {19500, "10_menu_ingame"},{21500, "11_episode2"},     {24800, "12_save_slot"},
    {26300, "13_saved"},      {28500, "14_options"},      {32500, "15_walked_back"},
    {35600, "16_loaded"},
};
static size_t s_next_shot = 0;

void DG_DrawFrame(void) {
    if (palette_changed) {
        port_set_palette(colors);
        palette_changed = false;
    }
    const uint16_t* layer;
    int marker;
    if (R_ESR_FrameLayer(&layer, &marker)) port_set_layer(layer, marker);
    else port_set_layer(NULL, -1);
    port_scale_rows(I_VideoBuffer, &s_panel[OUT_Y][0], 0, PORT_OUT_H, false);
    ++s_frames;
    s_now_ms += 20; /* rendering is not free: ~50 fps worth of time */
    if (!strcmp(s_script, "tour") && s_next_shot < sizeof(TOUR_SHOTS) / sizeof(TOUR_SHOTS[0]) &&
        s_now_ms >= TOUR_SHOTS[s_next_shot].t) {
        save_panel(TOUR_SHOTS[s_next_shot].name);
        ++s_next_shot;
    }
}

/* -------------------------------------------------------------- scripts */

static bool between(double t, double a, double b) { return t >= a && t < b; }

/* Button presses last 0.15 s; stick flicks 0.2 s. The engine reads no input
 * during a screen melt, so menu steps avoid the title -> demo melt at ~5 s. */
static bool press(double t, double at) { return between(t, at, at + 0.15); }

#define G 9.0 /* the game is running from here */

static void tour_pad(port_pad_t* p, double t) {
    /* Title -> menu -> New Game -> episode 1 -> default skill. */
    if (press(t, 3.0)) p->r_down = true;          /* any button: menu */
    if (press(t, 3.6)) p->r_down = true;          /* New Game */
    if (press(t, 4.2)) p->r_down = true;          /* Episode 1 */
    if (press(t, 6.8)) p->r_down = true;          /* skill (demo plays behind the menu) */
    /* E1M1. */
    if (between(t, G + 0.0, G + 2.4)) p->ly = 1.0f;       /* run forward */
    if (between(t, G + 2.6, G + 4.0)) p->rx = 0.6f;       /* turn right */
    if (between(t, G + 4.0, G + 4.6)) p->rx = -1.0f;      /* turn left fast */
    if (between(t, G + 4.8, G + 5.6)) p->r_down = true;   /* fire */
    if (between(t, G + 5.6, G + 6.0)) p->l_down = true;   /* use */
    if (between(t, G + 6.0, G + 6.6)) { p->ly = 0.5f; p->lx = 0.5f; } /* walk diagonally */
    if (between(t, G + 7.0, G + 7.2)) p->ry = 1.0f;       /* next weapon */
    if (between(t, G + 8.0, G + 8.2)) p->ry = -1.0f;      /* automap on */
    if (between(t, G + 9.0, G + 9.2)) p->ry = -1.0f;      /* automap off */
    /* Menu in game, then try episode 2 (not in the packed WAD). */
    if (press(t, G + 10.0)) p->l_down = p->r_down = true;
    if (press(t, G + 11.0)) p->r_down = true;             /* New Game */
    if (between(t, G + 11.5, G + 11.7)) p->ly = -1.0f;    /* down to episode 2 */
    if (press(t, G + 12.0)) p->r_down = true;             /* select: message */
    if (press(t, G + 13.0)) p->l_down = true;             /* dismiss (closes the menu) */
    /* Save: menu -> Save Game -> slot 1 (prefilled name) -> confirm. */
    if (press(t, G + 14.0)) p->l_down = p->r_down = true;
    if (between(t, G + 14.5, G + 14.7)) p->ly = -1.0f;
    if (between(t, G + 14.8, G + 15.0)) p->ly = -1.0f;
    if (between(t, G + 15.1, G + 15.3)) p->ly = -1.0f;    /* cursor on Save Game */
    if (press(t, G + 15.6)) p->r_down = true;
    if (press(t, G + 16.2)) p->r_down = true;             /* slot 1 */
    if (press(t, G + 16.8)) p->r_down = true;             /* confirm name: saves, closes */
    /* Options (the main menu remembers its cursor: still on Save Game). */
    if (press(t, G + 18.0)) p->l_down = p->r_down = true;
    if (between(t, G + 18.3, G + 18.5)) p->ly = 1.0f;
    if (between(t, G + 18.6, G + 18.8)) p->ly = 1.0f;     /* up twice: Options */
    if (press(t, G + 19.0)) p->r_down = true;
    if (press(t, G + 20.0)) p->l_down = p->r_down = true; /* close */
    /* Load the save: menu -> Load Game -> slot 1. */
    if (between(t, G + 21.0, G + 23.0)) p->ly = -1.0f;    /* walk back first */
    if (press(t, G + 24.0)) p->l_down = p->r_down = true;
    if (between(t, G + 24.5, G + 24.7)) p->ly = -1.0f;    /* Options -> Load Game */
    if (press(t, G + 25.4)) p->r_down = true;
    if (press(t, G + 26.0)) p->r_down = true;             /* slot 1 */
}

static float frand(void) {
    s_rng = s_rng * 1103515245u + 12345u;
    return (float)((s_rng >> 8) & 0xFFFF) / 65535.0f;
}

static void soak_pad(port_pad_t* p, double t) {
    /* Start a game, then hold random stick positions for a second each. */
    if (t < G) { /* same start as the tour: menu, New Game, episode 1, skill */
        p->r_down = press(t, 3.0) || press(t, 3.6) || press(t, 4.2) || press(t, 6.8);
        return;
    }
    static int last_sec = -1;
    static port_pad_t hold;
    const int sec = (int)(t * 2.0);
    if (sec != last_sec) {
        last_sec = sec;
        hold.lx = frand() * 2 - 1;
        hold.ly = frand() * 2 - 0.6f; /* mostly forward */
        hold.rx = frand() * 2 - 1;
        hold.ry = frand() < 0.1f ? 1.0f : 0.0f;
        hold.r_down = frand() < 0.5f;
        hold.l_down = frand() < 0.3f && !hold.r_down; /* never both: no menu */
    }
    *p = hold;
}

void port_read_pad(port_pad_t* p) {
    const double t = s_now_ms / 1000.0;
    memset(p, 0, sizeof(*p));
    if (!strcmp(s_script, "soak")) soak_pad(p, t);
    else tour_pad(p, t);
}

/* ----------------------------------------------------------------- main */

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s packed.bin [out_dir] [tour|soak]\n", argv[0]);
        return 2;
    }
    if (argc > 2) s_out_dir = argv[2];
    if (argc > 3) s_script = argv[3];
    mkdir(s_out_dir, 0755);

    const int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        perror(argv[1]);
        return 2;
    }
    /* Read-only, like memory-mapped flash. */
    const uint8_t* mem = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    port_wad_info_t info;
    if (!port_parse_wad_header(mem, (size_t)st.st_size, &info)) {
        fprintf(stderr, "%s: not a packed WAD (run tools/pack_wad.py)\n", argv[1]);
        return 2;
    }
    port_use_wad(mem + PORT_WAD_HEADER_SIZE, &info);
    printf("WAD %s, %u bytes\n", info.name, info.length);

    R_ESR_SetTarget(s_esr_color, s_esr_depth, PORT_OUT_W, PORT_OUT_H);
    const char* renderer = getenv("DOOM_RENDERER");
    if (renderer && !strcmp(renderer, "classic")) R_ESR_SetEnabled(false);
    printf("renderer: %s\n", renderer && !strcmp(renderer, "classic") ? "Doom (classic)" : "ESR");

    static char* dargv[] = {"doom", "-iwad", NULL, NULL};
    dargv[2] = info.name;
    doomgeneric_Create(3, dargv);

    const uint32_t end_ms = !strcmp(s_script, "soak") ? 240000 : 37000;
    const bool trace = getenv("DOOM_TRACE") != NULL;
    uint32_t next_trace = 0;
    while (s_now_ms < end_ms) {
        doomgeneric_Tick();
        if (trace && s_now_ms >= next_trace) {
            next_trace += 250;
            const player_t* pl = &players[consoleplayer];
            printf("t=%5.2f state=%d menu=%d paused=%d demo=%d gametic=%d ammo=%d hp=%d x=%d y=%d\n",
                   s_now_ms / 1000.0, (int)gamestate, menuactive, paused, demoplayback, gametic,
                   pl->ammo[0], pl->health, pl->mo ? pl->mo->x >> 16 : 0, pl->mo ? pl->mo->y >> 16 : 0);
        }
    }

    printf("frames %d in %.1f s virtual, game state %d, health %d\n", s_frames, s_now_ms / 1000.0,
           (int)gamestate, players[consoleplayer].health);
    save_panel("99_end");
    return 0;
}
