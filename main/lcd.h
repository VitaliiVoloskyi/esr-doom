/**
 * lcd.h - lean ST7789 (240x320, SPI) driver for esr-doom.
 *
 * Same wiring and init sequence as ESR's platform/esp32/st7789.c, but frames
 * are streamed in small DMA stripes (2 x 9.6 KB of internal RAM) instead of
 * whole-frame buffers, leaving internal SRAM to the game.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#define LCD_WIDTH  240
#define LCD_HEIGHT 320

#define LCD_PIN_MOSI 11
#define LCD_PIN_SCLK 12
#define LCD_PIN_CS   10
#define LCD_PIN_DC   13
#define LCD_PIN_RST  14

#ifndef LCD_SPI_MHZ
#define LCD_SPI_MHZ 40 /* ESR's proven clock; many ST7789 panels also run at 80 */
#endif

/** Rows per DMA stripe (stripe = LCD_WIDTH * LCD_STRIPE_ROWS pixels). */
#define LCD_STRIPE_ROWS 20

esp_err_t lcd_init(void);

/** Fill the whole panel with one RGB565 color (blocking). */
void lcd_fill(uint16_t rgb565);

/** Start a frame: waits for the previous one, then sets the target window. */
void lcd_begin(int x, int y, int w, int h);

/** A free stripe buffer to fill with big-endian RGB565 (may wait for DMA). */
uint16_t* lcd_stripe_buffer(void);

/** Queue `pixels` pixels of the buffer from lcd_stripe_buffer(); returns at once. */
void lcd_stripe_push(uint16_t* buf, int pixels);

/** Wait until every queued stripe has been sent. */
void lcd_wait_idle(void);
