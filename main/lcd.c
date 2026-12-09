/**
 * lcd.c - see lcd.h. The init sequence comes from ESR's st7789.c.
 */
#include "lcd.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "lcd";

#define STRIPE_PIXELS (LCD_WIDTH * LCD_STRIPE_ROWS)

static spi_device_handle_t s_spi;
static uint16_t* s_buf[2];
static spi_transaction_t s_trans[2];
static int s_next = 0;    /* buffer handed out next */
static int s_pending = 0; /* queued, not yet reaped (completes in order) */

void lcd_wait_idle(void) {
    while (s_pending > 0) {
        spi_transaction_t* done;
        if (spi_device_get_trans_result(s_spi, &done, portMAX_DELAY) != ESP_OK) {
            s_pending = 0;
            return;
        }
        --s_pending;
    }
}

static void lcd_cmd(uint8_t cmd) {
    lcd_wait_idle(); /* polling transfers are not allowed while DMA is queued */
    gpio_set_level((gpio_num_t)LCD_PIN_DC, 0);
    spi_transaction_t t = {.length = 8, .tx_buffer = &cmd};
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_data(const void* data, size_t len) {
    if (len == 0) return;
    lcd_wait_idle();
    gpio_set_level((gpio_num_t)LCD_PIN_DC, 1);
    spi_transaction_t t = {.length = len * 8, .tx_buffer = data};
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_byte(uint8_t b) { lcd_data(&b, 1); }

static void set_window(int x0, int y0, int x1, int y1) {
    uint8_t d[4];
    lcd_cmd(0x2A); /* CASET */
    d[0] = (uint8_t)(x0 >> 8); d[1] = (uint8_t)x0; d[2] = (uint8_t)(x1 >> 8); d[3] = (uint8_t)x1;
    lcd_data(d, 4);
    lcd_cmd(0x2B); /* RASET */
    d[0] = (uint8_t)(y0 >> 8); d[1] = (uint8_t)y0; d[2] = (uint8_t)(y1 >> 8); d[3] = (uint8_t)y1;
    lcd_data(d, 4);
    lcd_cmd(0x2C); /* RAMWR */
    gpio_set_level((gpio_num_t)LCD_PIN_DC, 1); /* everything queued after this is pixel data */
}

esp_err_t lcd_init(void) {
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << LCD_PIN_DC) | (1ULL << LCD_PIN_RST),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level((gpio_num_t)LCD_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level((gpio_num_t)LCD_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    spi_bus_config_t bus = {
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = LCD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = STRIPE_PIXELS * 2,
    };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;
    spi_device_interface_config_t dev = {
        .clock_speed_hz = LCD_SPI_MHZ * 1000 * 1000,
        .mode = 0,
        .spics_io_num = LCD_PIN_CS,
        .queue_size = 2,
    };
    err = spi_bus_add_device(SPI2_HOST, &dev, &s_spi);
    if (err != ESP_OK) return err;

    for (int i = 0; i < 2; ++i) {
        s_buf[i] = heap_caps_malloc(STRIPE_PIXELS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_buf[i]) return ESP_ERR_NO_MEM;
    }

    lcd_cmd(0x01); /* software reset */
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_cmd(0x11); /* sleep out */
    vTaskDelay(pdMS_TO_TICKS(120));
    lcd_cmd(0x3A); /* 16-bit RGB565 */
    lcd_byte(0x55);
    lcd_cmd(0x36); /* MADCTL: portrait, RGB */
    lcd_byte(0x00);
    lcd_cmd(0x21); /* inversion on (needed by most ST7789 panels) */
    vTaskDelay(pdMS_TO_TICKS(10));
    lcd_cmd(0x13); /* normal display mode */
    vTaskDelay(pdMS_TO_TICKS(10));
    lcd_cmd(0x29); /* display on */
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "ST7789 %dx%d, SPI %d MHz", LCD_WIDTH, LCD_HEIGHT, LCD_SPI_MHZ);
    return ESP_OK;
}

void lcd_begin(int x, int y, int w, int h) {
    set_window(x, y, x + w - 1, y + h - 1); /* waits for the previous frame */
}

uint16_t* lcd_stripe_buffer(void) {
    if (s_pending == 2) { /* both in flight: the older one finishes first */
        spi_transaction_t* done;
        spi_device_get_trans_result(s_spi, &done, portMAX_DELAY);
        --s_pending;
    }
    return s_buf[s_next];
}

void lcd_stripe_push(uint16_t* buf, int pixels) {
    const int i = (buf == s_buf[0]) ? 0 : 1;
    spi_transaction_t* t = &s_trans[i];
    memset(t, 0, sizeof(*t));
    t->length = (size_t)pixels * 16;
    t->tx_buffer = buf;
    if (spi_device_queue_trans(s_spi, t, portMAX_DELAY) == ESP_OK) ++s_pending;
    s_next = i ^ 1;
}

void lcd_fill(uint16_t rgb565) {
    const uint16_t be = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));
    lcd_begin(0, 0, LCD_WIDTH, LCD_HEIGHT);
    for (int y = 0; y < LCD_HEIGHT; y += LCD_STRIPE_ROWS) {
        uint16_t* buf = lcd_stripe_buffer();
        for (int k = 0; k < STRIPE_PIXELS; ++k) buf[k] = be;
        lcd_stripe_push(buf, STRIPE_PIXELS);
    }
    lcd_wait_idle();
}
