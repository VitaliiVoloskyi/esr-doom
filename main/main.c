/**
 * main.c - esr-doom on the ESP32-S3 + ST7789 + two-joystick console.
 *
 *   core 1: the Doom engine (doomgeneric_Tick in a loop)
 *   core 0: display task - scales each finished frame to 240x180 and
 *           streams it to the panel by SPI DMA while the engine draws the next
 *
 * The IWAD lives in its own flash partition ("wad", written once with
 * `pio run -t upload_wad`) and is memory-mapped, so lumps are read straight
 * from flash. Saves and the config file go to a small FAT partition at /data.
 */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "doomgeneric.h"
#include "esr_port.h"
#include "i_video.h"
#include "joystick.h"
#include "lcd.h"

static const char* TAG = "doom";

/* The ADC reports +Y when a stick is pushed down (towards the player);
 * the port wants +Y = up. Same convention as ESR's GAME_INVERT_Y. */
#ifndef DOOM_INVERT_Y
#define DOOM_INVERT_Y 1
#endif

#define OUT_X ((LCD_WIDTH - PORT_OUT_W) / 2)
#define OUT_Y ((LCD_HEIGHT - PORT_OUT_H) / 2)
#define FRAME_BYTES (PORT_SRC_W * PORT_SRC_H)

extern byte* I_VideoBuffer;

/* Frame handoff: the engine copies its frame here, the display task scales it. */
static uint8_t* s_frame;
static uint8_t s_palette[256 * 4];
static volatile bool s_palette_new = false;
static SemaphoreHandle_t s_frame_ready, s_frame_free;

/* Stats, printed every few seconds. */
static uint32_t s_frames = 0;
static int64_t s_present_us = 0;

/* ----------------------------------------------------- doomgeneric hooks */

void DG_Init(void) {}

void DG_DrawFrame(void) {
    xSemaphoreTake(s_frame_free, portMAX_DELAY); /* display done reading the last one */
    memcpy(s_frame, I_VideoBuffer, FRAME_BYTES);
    if (palette_changed) {
        memcpy(s_palette, colors, sizeof(s_palette));
        s_palette_new = true;
        palette_changed = false;
    }
    xSemaphoreGive(s_frame_ready);
}

void DG_SleepMs(uint32_t ms) {
    const TickType_t t = pdMS_TO_TICKS(ms);
    if (t) vTaskDelay(t);
    else taskYIELD();
}

uint32_t DG_GetTicksMs(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

uint32_t port_ticks_ms(void) { return DG_GetTicksMs(); }

int DG_GetKey(int* pressed, unsigned char* key) { return port_get_key(pressed, key); }

void DG_SetWindowTitle(const char* title) { ESP_LOGI(TAG, "%s", title); }

/** Doom's screen buffer: written for every pixel, so keep it in internal SRAM. */
void* DG_AllocFast(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void port_read_pad(port_pad_t* p) {
    joystick_state_t js;
    memset(&js, 0, sizeof(js));
    joystick_poll(&js);
    const float ys = DOOM_INVERT_Y ? -1.0f : 1.0f;
    p->lx = js.lx;
    p->ly = js.ly * ys;
    p->rx = js.rx;
    p->ry = js.ry * ys;
    p->l_down = js.l_down;
    p->r_down = js.r_down;
}

/* ----------------------------------------------------------------- tasks */

static void display_task(void* arg) {
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_frame_ready, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        if (s_palette_new) {
            port_set_palette(s_palette);
            s_palette_new = false;
        }
        lcd_begin(OUT_X, OUT_Y, PORT_OUT_W, PORT_OUT_H);
        for (int y = 0; y < PORT_OUT_H; y += LCD_STRIPE_ROWS) {
            const int y1 = (y + LCD_STRIPE_ROWS < PORT_OUT_H) ? y + LCD_STRIPE_ROWS : PORT_OUT_H;
            uint16_t* buf = lcd_stripe_buffer();
            port_scale_rows(s_frame, buf, y, y1, true);
            lcd_stripe_push(buf, (y1 - y) * PORT_OUT_W);
        }
        xSemaphoreGive(s_frame_free); /* the engine may overwrite s_frame now */
        s_present_us += esp_timer_get_time() - t0;
        ++s_frames;
    }
}

static void doom_task(void* arg) {
    static char* argv[] = {"doom", "-iwad", NULL, NULL};
    argv[2] = (char*)arg;
    doomgeneric_Create(3, argv);
    int64_t last = esp_timer_get_time();
    uint32_t last_frames = 0;
    for (;;) {
        doomgeneric_Tick();
        const int64_t now = esp_timer_get_time();
        if (now - last >= 5000000) {
            const uint32_t n = s_frames - last_frames;
            ESP_LOGI(TAG, "%.1f fps, display %.1f ms/frame (core 0), free: %u KB internal, %u KB PSRAM",
                     n * 1e6 / (double)(now - last), n ? s_present_us / 1000.0 / n : 0.0,
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
            s_present_us = 0;
            last_frames = s_frames;
            last = now;
        }
    }
}

/* ------------------------------------------------------------------ boot */

static void halt(const char* why, uint16_t color) {
    ESP_LOGE(TAG, "%s", why);
    lcd_fill(color);
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

static void mount_data(void) {
    static wl_handle_t wl = WL_INVALID_HANDLE;
    const esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = true,
        .max_files = 4,
        .allocation_unit_size = 4096,
    };
    const esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl("/data", "storage", &cfg, &wl);
    if (err != ESP_OK) ESP_LOGW(TAG, "no /data (%s): saving will not work", esp_err_to_name(err));
}

void app_main(void) {
    if (lcd_init() != ESP_OK) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }
    lcd_fill(0x0000);
    if (joystick_init() != ESP_OK) ESP_LOGW(TAG, "joystick init failed");

    /* The packed IWAD (tools/pack_wad.py): 64-byte header, then the WAD. */
    const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "wad");
    if (!part) halt("no 'wad' partition: flash with the partitions.csv of this project", 0xF800);
    uint8_t hdr[PORT_WAD_HEADER_SIZE];
    port_wad_info_t info;
    if (esp_partition_read(part, 0, hdr, sizeof(hdr)) != ESP_OK ||
        !port_parse_wad_header(hdr, part->size, &info)) {
        halt("no WAD in flash: run tools/pack_wad.py, then `pio run -t upload_wad`", 0x001F);
    }
    const void* map = NULL;
    esp_partition_mmap_handle_t map_handle;
    const esp_err_t err = esp_partition_mmap(part, 0, PORT_WAD_HEADER_SIZE + info.length,
                                             ESP_PARTITION_MMAP_DATA, &map, &map_handle);
    if (err != ESP_OK) halt("could not memory-map the WAD partition", 0xF81F);
    static port_wad_info_t s_info;
    s_info = info;
    port_use_wad((const uint8_t*)map + PORT_WAD_HEADER_SIZE, &s_info);
    ESP_LOGI(TAG, "WAD %s, %u bytes, mapped at %p", s_info.name, (unsigned)s_info.length, map);

    mount_data();

    s_frame = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_frame) s_frame = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    s_frame_ready = xSemaphoreCreateBinary();
    s_frame_free = xSemaphoreCreateBinary();
    xSemaphoreGive(s_frame_free);
    if (!s_frame || !s_frame_ready || !s_frame_free) halt("out of memory", 0xF800);

    xTaskCreatePinnedToCore(display_task, "display", 4096, NULL, 6, NULL, 0);
    xTaskCreatePinnedToCore(doom_task, "doom", 48 * 1024, s_info.name, 5, NULL, 1);
}
