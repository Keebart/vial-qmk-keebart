// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"
#include "synchronization_util.h"
#include "studio_rgb.h"

// Persistent-buffer effects may not repaint a key when a lock changes. Retain
// their current output independently so lock release restores it immediately,
// without restarting the animation or writing anything to flash.
static uint8_t base_colors[RGB_MATRIX_LED_COUNT][3];
static bool painting_overlay;
void ksr_capture_base_color(int index, uint8_t red, uint8_t green, uint8_t blue) {
    if (painting_overlay || index < 0 || index >= RGB_MATRIX_LED_COUNT) return;
    base_colors[index][0] = red;
    base_colors[index][1] = green;
    base_colors[index][2] = blue;
}

static void ksr_scale_rgb(const uint8_t rgb[3], uint8_t brightness, uint8_t factor, uint8_t out[3]) {
    if (!brightness || !factor || (!rgb[0] && !rgb[1] && !rgb[2])) {
        out[0] = out[1] = out[2] = 0;
        return;
    }
    uint32_t scale = (uint32_t)brightness * factor;
    for (unsigned c = 0; c < 3; c++)
        out[c] = (uint8_t)(((uint32_t)rgb[c] * scale + 32512u) / 65025u);
    if (!out[0] && !out[1] && !out[2]) {
        uint8_t peak = rgb[0];
        if (rgb[1] > peak) peak = rgb[1];
        if (rgb[2] > peak) peak = rgb[2];
        for (unsigned c = 0; c < 3; c++)
            out[c] = rgb[c] == peak ? 1u : 0u;
    }
}

static uint8_t ksr_scale_rounded(uint8_t c, uint8_t factor) {
    return (uint8_t)(((uint16_t)c * factor + 127u) / 255u);
}

static void ksr_render_indicator(const uint8_t rule[4], uint16_t locks, uint8_t brightness, uint8_t factor, uint8_t out[3]) {
    if (rule[0] == 134u) {
        uint8_t peak = rule[1];
        if (rule[2] > peak) peak = rule[2];
        if (rule[3] > peak) peak = rule[3];
        if (!peak) peak = 255u;
        if (locks & 0x4000u) {
            const uint8_t ok[3] = {0u, peak, 0u};
            ksr_scale_rgb(ok, brightness, factor, out);
        } else if (locks & 0x8000u) {
            const uint8_t fail[3] = {peak, 0u, 0u};
            ksr_scale_rgb(fail, brightness, factor, out);
        } else if (locks & 0x2000u) {
            ksr_scale_rgb(rule + 1, brightness, factor, out);
        }
        return;
    }
    if (locks & ksr_indicator_bit(rule[0]))
        ksr_scale_rgb(rule + 1, brightness, factor, out);
}

void ksr_platform_mode_changed(uint8_t previous, uint8_t current) {
    // May run in the serial thread. Only queue a request; the RGB main task
    // discards its pending frame before flushing on either mode transition.
    // On exit this also reinitializes persistent global-effect buffers.
    (void)previous; (void)current;
    // An assignment can be removed while staying in animation mode. Clear its
    // previous overlay before a persistent-buffer effect may flush again.
    rgb_matrix_request_reinit();
}

bool rgb_matrix_indicators_advanced_kb(uint8_t led_min, uint8_t led_max) {
    // Underlying effects need not iterate (Digital Rain finishes at iter=0).
    // Their advanced-indicator range can even be empty on the right half.
    // Overwrite our entire physical half on every call, hence before any flush.
    const uint8_t split[] = RGB_MATRIX_SPLIT;
    uint8_t first = is_keyboard_left() ? 0 : split[0];
    uint8_t end = is_keyboard_left() ? split[0] : RGB_MATRIX_LED_COUNT;
#ifdef KEEBART_STUDIO_TEST_ENABLE
    // Acquire/release the non-recursive split mutex inside ksr_led_test_channel()
    // before locking it for ksr.active below; nesting would deadlock the slave half.
    extern uint8_t ksr_led_test_channel(void);
    uint8_t test_channel = ksr_led_test_channel();
    if (test_channel) {
        uint8_t r = test_channel == 1 ? RGB_MATRIX_MAXIMUM_BRIGHTNESS : 0;
        uint8_t g = test_channel == 2 ? RGB_MATRIX_MAXIMUM_BRIGHTNESS : 0;
        uint8_t b = test_channel == 3 ? RGB_MATRIX_MAXIMUM_BRIGHTNESS : 0;
        painting_overlay = true;
        for (uint8_t led = first; led < end; led++) rgb_matrix_set_color(led, r, g, b);
        painting_overlay = false;
        return false;
    }
#endif
    bool slave = !is_keyboard_master();
    if (slave) split_shared_memory_lock();
    uint8_t layer = ksr_layer(layer_state, default_layer_state);
#ifdef KEEBART_STUDIO_LAYER_LIGHTING
    bool per_key = ksr.mode && (layer >= KSR_LAYERS ||
        !(ksr_get16(ksr.active + KSR_LENGTH(ksr.leds) - 2) & (1u << layer)));
    static bool previous_per_key;
    if (per_key != previous_per_key) {
        rgb_matrix_request_reinit();
        previous_per_key = per_key;
    }
#else
    bool per_key = ksr.mode;
#endif
    bool user_result = true;
    if (!per_key) user_result = rgb_matrix_indicators_advanced_user(led_min, led_max);
    bool enabled = rgb_matrix_is_enabled() && !rgb_matrix_get_suspend_state();
#ifdef KEEBART_STUDIO_LOCALES
    extern bool ksl_qmk_lighting_awake(void);
    enabled = enabled && ksl_qmk_lighting_awake();
    extern uint8_t ksl_qmk_lighting_factor(void);
    uint8_t factor=ksl_qmk_lighting_factor();
    extern uint16_t ksl_qmk_extra_indicators(void);
    uint16_t locks = (uint16_t)host_keyboard_leds() | ksl_qmk_extra_indicators();
#else
    uint8_t factor=255;
    uint16_t locks = (uint16_t)host_keyboard_leds();
#endif
    bool palette_enabled = enabled && layer < KSR_LAYERS;
    bool indicators = false;
    uint8_t brightness = rgb_matrix_get_val();
    if (brightness > RGB_MATRIX_MAXIMUM_BRIGHTNESS) brightness = RGB_MATRIX_MAXIMUM_BRIGHTNESS;
    for (uint8_t led = first; led < end; led++) {
        uint8_t out[3] = {0, 0, 0};
        const uint8_t *rgb = ksr.active + ((unsigned)(layer < KSR_LAYERS ? layer : 0) * RGB_MATRIX_LED_COUNT + led) * 3;
        if (per_key) {
            if (palette_enabled) ksr_scale_rgb(rgb, brightness, factor, out);
        } else if (enabled && brightness) {
            out[0] = factor == 255 ? base_colors[led][0] : ksr_scale_rounded(base_colors[led][0], factor);
            out[1] = factor == 255 ? base_colors[led][1] : ksr_scale_rounded(base_colors[led][1], factor);
            out[2] = factor == 255 ? base_colors[led][2] : ksr_scale_rounded(base_colors[led][2], factor);
        }
        const uint8_t *indicator = ksr.active + KSR_RGB_LENGTH(RGB_MATRIX_LED_COUNT) + ((unsigned)(layer < KSR_LAYERS ? layer : 0) * RGB_MATRIX_LED_COUNT + led) * 4;
        if (layer < KSR_LAYERS && indicator[0]) {
            indicators = true;
            if (enabled)
                ksr_render_indicator(indicator, locks, brightness, factor, out);
        }
        painting_overlay = true;
        rgb_matrix_set_color(led, out[0], out[1], out[2]);
        painting_overlay = false;
    }
    if (slave) split_shared_memory_unlock();
    return per_key || indicators ? false : user_result;
}
