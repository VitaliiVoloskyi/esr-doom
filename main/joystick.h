#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_err.h"
#endif

/* ------------------------------------------------------------------ */
/* Hardware Pinout (ESP32-S3 Perfboard Wiring)                         */
/* ------------------------------------------------------------------ */

/* Left Joystick (L) */
#define JOYSTICK_L_VRX_PIN      4   /* ADC1_CH3 */
#define JOYSTICK_L_VRY_PIN      5   /* ADC1_CH4 */
#define JOYSTICK_L_SW_PIN       16  /* Digital input, internal pull-up (active-LOW) */

/* Right Joystick (R) */
#define JOYSTICK_R_VRX_PIN      6   /* ADC1_CH5 */
#define JOYSTICK_R_VRY_PIN      7   /* ADC1_CH6 */
#define JOYSTICK_R_SW_PIN       15  /* Digital input, internal pull-up (active-LOW) */

/* Optional axis polarity flips (set to 1 if physical mounting inverts an axis) */
#ifndef JOYSTICK_L_INVERT_X
#define JOYSTICK_L_INVERT_X     0
#endif
#ifndef JOYSTICK_L_INVERT_Y
#define JOYSTICK_L_INVERT_Y     0
#endif
#ifndef JOYSTICK_R_INVERT_X
#define JOYSTICK_R_INVERT_X     0
#endif
#ifndef JOYSTICK_R_INVERT_Y
#define JOYSTICK_R_INVERT_Y     0
#endif

/* Filtering & debounce tuning */
#define JOYSTICK_DEADZONE       0.12f   /* 12% normalized center deadzone */
#define JOYSTICK_EMA_ALPHA      0.45f   /* Low-pass smoothing factor (0..1, higher = snappier) */
#define JOYSTICK_DEBOUNCE_US    40000   /* 40 ms push-button debounce window */

#ifdef __cplusplus
extern "C" {
#endif


typedef struct {
    float lx;           /* Left stick X  in [-1.0f, +1.0f], 0.0f inside deadzone */
    float ly;           /* Left stick Y  in [-1.0f, +1.0f], 0.0f inside deadzone */
    float rx;           /* Right stick X in [-1.0f, +1.0f], 0.0f inside deadzone */
    float ry;           /* Right stick Y in [-1.0f, +1.0f], 0.0f inside deadzone */

    bool  l_down;       /* True while Left stick push-button (SW) is held */
    bool  r_down;       /* True while Right stick push-button (SW) is held */
    bool  l_pressed;    /* True ONLY on the single frame Left SW transitions up -> down */
    bool  r_pressed;    /* True ONLY on the single frame Right SW transitions up -> down */

    int   raw_lx;       /* Raw 12-bit ADC readings [0..4095] for diagnostics */
    int   raw_ly;
    int   raw_rx;
    int   raw_ry;
} joystick_state_t;

#ifdef ESP_PLATFORM
/**
 * Initialize ADC1 channels (GPIO 4, 5, 6, 7), pull-up button GPIOs (GPIO 15, 16),
 * and sample resting stick centers for calibration.
 */
esp_err_t joystick_init(void);

/**
 * Re-sample resting center positions for all 4 analog axes (keep sticks untouched).
 */
void joystick_calibrate(void);

/**
 * Poll both joysticks, apply deadzone + EMA smoothing + button debouncing,
 * and populate `out_state`.
 */
void joystick_poll(joystick_state_t *out_state);

/**
 * Release ADC1 handle.
 */
void joystick_deinit(void);
#endif

#ifdef __cplusplus
}
#endif
