#include "joystick.h"

#ifdef ESP_PLATFORM

#include <string.h>
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "JOYSTICK";

enum {
    AXIS_LX = 0,
    AXIS_LY = 1,
    AXIS_RX = 2,
    AXIS_RY = 3,
    AXIS_COUNT = 4
};

static const int s_axis_gpios[AXIS_COUNT] = {
    JOYSTICK_L_VRX_PIN,
    JOYSTICK_L_VRY_PIN,
    JOYSTICK_R_VRX_PIN,
    JOYSTICK_R_VRY_PIN,
};

static const bool s_axis_invert[AXIS_COUNT] = {
    (JOYSTICK_L_INVERT_X != 0),
    (JOYSTICK_L_INVERT_Y != 0),
    (JOYSTICK_R_INVERT_X != 0),
    (JOYSTICK_R_INVERT_Y != 0),
};

static adc_oneshot_unit_handle_t s_adc_handle = NULL;
static adc_channel_t s_channels[AXIS_COUNT];
static int   s_center[AXIS_COUNT]   = {2048, 2048, 2048, 2048};
static float s_smoothed[AXIS_COUNT] = {0.0f, 0.0f, 0.0f, 0.0f};
static bool  s_initialized          = false;

typedef struct {
    gpio_num_t pin;
    bool       stable_down;
    bool       last_raw_down;
    int64_t    last_change_us;
} button_debounce_t;

static button_debounce_t s_btn_l = {(gpio_num_t)JOYSTICK_L_SW_PIN, false, false, 0};
static button_debounce_t s_btn_r = {(gpio_num_t)JOYSTICK_R_SW_PIN, false, false, 0};

/** Read 4x oversampled 12-bit ADC value [0..4095] to suppress SAR spike noise. */
static int read_axis_raw(int axis)
{
    int sum = 0;
    int valid = 0;
    for (int i = 0; i < 4; ++i) {
        int val = 0;
        if (adc_oneshot_read(s_adc_handle, s_channels[axis], &val) == ESP_OK) {
            sum += val;
            ++valid;
        }
    }
    return (valid > 0) ? (sum / valid) : s_center[axis];
}

/**
 * Normalize raw 12-bit reading [0..4095] around calibrated `center` to [-1.0, +1.0],
 * applying a smooth radial/axial deadzone with no step jump at the threshold.
 */
static float normalize_axis(int raw, int center, bool invert)
{
    float norm = 0.0f;
    if (raw >= center) {
        int span = 4095 - center;
        if (span < 256) span = 256;
        norm = (float)(raw - center) / (float)span;
    } else {
        int span = center;
        if (span < 256) span = 256;
        norm = -(float)(center - raw) / (float)span;
    }

    if (norm >  1.0f) norm =  1.0f;
    if (norm < -1.0f) norm = -1.0f;
    if (invert) norm = -norm;

    /* Remap [DEADZONE .. 1.0] -> [0.0 .. 1.0] smoothly */
    if (norm > JOYSTICK_DEADZONE) {
        return (norm - JOYSTICK_DEADZONE) / (1.0f - JOYSTICK_DEADZONE);
    }
    if (norm < -JOYSTICK_DEADZONE) {
        return (norm + JOYSTICK_DEADZONE) / (1.0f - JOYSTICK_DEADZONE);
    }
    return 0.0f;
}

/** Update debounced active-LOW button state; returns true on rising-edge press. */
static bool poll_button(button_debounce_t *btn, int64_t now_us, bool *out_down)
{
    /* Switch shorts to GND when pressed (active-LOW) */
    const bool raw_down = (gpio_get_level(btn->pin) == 0);
    if (raw_down != btn->last_raw_down) {
        btn->last_raw_down = raw_down;
        btn->last_change_us = now_us;
    }

    bool just_pressed = false;
    if ((now_us - btn->last_change_us) >= JOYSTICK_DEBOUNCE_US) {
        if (raw_down != btn->stable_down) {
            btn->stable_down = raw_down;
            if (raw_down) {
                just_pressed = true;
            }
        }
    }

    *out_down = btn->stable_down;
    return just_pressed;
}

void joystick_calibrate(void)
{
    if (!s_adc_handle) return;

    const int samples = 16;
    int sums[AXIS_COUNT] = {0, 0, 0, 0};

    for (int s = 0; s < samples; ++s) {
        for (int a = 0; a < AXIS_COUNT; ++a) {
            sums[a] += read_axis_raw(a);
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }

    for (int a = 0; a < AXIS_COUNT; ++a) {
        int avg = sums[a] / samples;
        /* Guard against a stick being held sideways during power-on */
        if (avg < 800 || avg > 3300) {
            ESP_LOGW(TAG, "Axis %d (GPIO %d) boot reading %d out of center bounds; falling back to 2048",
                     a, s_axis_gpios[a], avg);
            avg = 2048;
        }
        s_center[a] = avg;
        s_smoothed[a] = 0.0f;
    }

    ESP_LOGI(TAG, "Calibrated centers -> LX:%d LY:%d | RX:%d RY:%d",
             s_center[AXIS_LX], s_center[AXIS_LY],
             s_center[AXIS_RX], s_center[AXIS_RY]);
}

esp_err_t joystick_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Initializing Dual Joysticks: L(VRx:%d VRy:%d SW:%d) R(VRx:%d VRy:%d SW:%d)",
             JOYSTICK_L_VRX_PIN, JOYSTICK_L_VRY_PIN, JOYSTICK_L_SW_PIN,
             JOYSTICK_R_VRX_PIN, JOYSTICK_R_VRY_PIN, JOYSTICK_R_SW_PIN);

    /* 1. Configure SW push-buttons with internal pull-up resistors (active-LOW) */
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << JOYSTICK_L_SW_PIN) | (1ULL << JOYSTICK_R_SW_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&btn_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 2. Resolve GPIO -> ADC1 channels and verify all 4 pins reside on ADC_UNIT_1 */
    for (int a = 0; a < AXIS_COUNT; ++a) {
        adc_unit_t unit = ADC_UNIT_1;
        ret = adc_oneshot_io_to_channel(s_axis_gpios[a], &unit, &s_channels[a]);
        if (ret != ESP_OK || unit != ADC_UNIT_1) {
            ESP_LOGE(TAG, "GPIO %d is not a valid ADC1 pin (err=%s, unit=%d)",
                     s_axis_gpios[a], esp_err_to_name(ret), (int)unit);
            return (ret != ESP_OK) ? ret : ESP_ERR_INVALID_ARG;
        }
    }

    /* 3. Create ADC1 oneshot unit & configure 12-bit 0..3.3V */
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ret = adc_oneshot_new_unit(&unit_cfg, &s_adc_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(ret));
        return ret;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    for (int a = 0; a < AXIS_COUNT; ++a) {
        ret = adc_oneshot_config_channel(s_adc_handle, s_channels[a], &chan_cfg);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "adc_oneshot_config_channel failed on GPIO %d: %s",
                     s_axis_gpios[a], esp_err_to_name(ret));
            adc_oneshot_del_unit(s_adc_handle);
            s_adc_handle = NULL;
            return ret;
        }
    }

    /* 4. Seed button states & sample resting stick centers */
    int64_t now = esp_timer_get_time();
    s_btn_l.stable_down = s_btn_l.last_raw_down = (gpio_get_level(s_btn_l.pin) == 0);
    s_btn_r.stable_down = s_btn_r.last_raw_down = (gpio_get_level(s_btn_r.pin) == 0);
    s_btn_l.last_change_us = s_btn_r.last_change_us = now;

    joystick_calibrate();
    s_initialized = true;
    return ESP_OK;
}

void joystick_poll(joystick_state_t *out_state)
{
    if (!out_state) return;
    memset(out_state, 0, sizeof(*out_state));
    if (!s_initialized || !s_adc_handle) return;

    int raw[AXIS_COUNT];
    for (int a = 0; a < AXIS_COUNT; ++a) {
        raw[a] = read_axis_raw(a);
        float target = normalize_axis(raw[a], s_center[a], s_axis_invert[a]);

        /* Snap cleanly to 0 when inside deadzone and nearly settled */
        s_smoothed[a] += JOYSTICK_EMA_ALPHA * (target - s_smoothed[a]);
        if (target == 0.0f && s_smoothed[a] > -0.01f && s_smoothed[a] < 0.01f) {
            s_smoothed[a] = 0.0f;
        }
    }

    out_state->raw_lx = raw[AXIS_LX];
    out_state->raw_ly = raw[AXIS_LY];
    out_state->raw_rx = raw[AXIS_RX];
    out_state->raw_ry = raw[AXIS_RY];

    out_state->lx = s_smoothed[AXIS_LX];
    out_state->ly = s_smoothed[AXIS_LY];
    out_state->rx = s_smoothed[AXIS_RX];
    out_state->ry = s_smoothed[AXIS_RY];

    int64_t now_us = esp_timer_get_time();
    out_state->l_pressed = poll_button(&s_btn_l, now_us, &out_state->l_down);
    out_state->r_pressed = poll_button(&s_btn_r, now_us, &out_state->r_down);
}

void joystick_deinit(void)
{
    if (s_adc_handle) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
    }
    s_initialized = false;
}

#endif /* ESP_PLATFORM */
