#include "quantum.h"
#include "vial.h"
#include "usb_device_state.h"
#include "studio_reset.h"
#include "studio_rgb.h"
#include "live_state/live_state.h"

#ifdef KEEBART_STUDIO_LOCALES
extern unsigned ksl_qmk_display_computer(void);
extern bool ksl_qmk_macro_playing(void);
extern bool ksl_qmk_macro_recording(void);
extern bool ksl_qmk_leader_live(uint8_t *count, uint32_t *match_mask);
extern uint8_t ksl_qmk_leader_feedback(uint8_t *matched_index);
extern void ksl_qmk_repeat_last(uint16_t *code, uint8_t *mods);
#endif

static struct ksls_overlay ksr_overlay;

static bool ksr_live_usb_ready(void) {
    return is_keyboard_master() &&
           usb_device_state_get_configure_state() == USB_DEVICE_STATE_CONFIGURED &&
           !vial_unlock_in_progress && !ksr_reset_busy();
}

void ksr_live_state_overlay_toggle(bool down) {
    if (!down) {
        return;
    }
    ksls_overlay_press(&ksr_overlay, timer_read32(), ksr_live_usb_ready());
}

void ksr_live_state_tick(void) {
    ksls_overlay_tick(&ksr_overlay, timer_read32(), ksr_live_usb_ready());
}

void ksr_live_state_disarm(void) {
    ksls_overlay_disarm(&ksr_overlay);
}

void ksr_live_state_handle(uint8_t data[32]) {
    uint8_t in[32];
    memcpy(in, data, 32);
    memset(data + 6, 0, 26);
    data[6] = KSR_BAD_PACKET;
    if (in[0] != KSR_COMMAND || in[1] != 'K' || in[2] != 'B' || in[3] != KSR_VERSION || in[4] != 0xe4) {
        return;
    }
    uint8_t op = in[6];
    if (op > KSLS_OP_DISARM) {
        return;
    }
    for (unsigned i = 7; i < 32; i++) {
        if (in[i]) {
            return;
        }
    }
    if (!is_keyboard_master()) {
        data[6] = KSR_LOCKED;
        return;
    }
    bool usb_ready = ksr_live_usb_ready();
    bool overlay_matrix = ksls_overlay_request(&ksr_overlay, op, timer_read32(), usb_ready);
    struct ksls_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    layer_state_t combined = layer_state | default_layer_state;
    snap.active_layer = get_highest_layer(combined);
    snap.default_layer = get_highest_layer(default_layer_state);
    snap.layer_mask = (uint16_t)(combined & 0xffffu);
    uint8_t mods = get_mods();
#ifndef NO_ACTION_ONESHOT
    mods |= get_oneshot_mods();
#endif
    snap.modifiers = mods;
    led_t led = host_keyboard_led_state();
    if (led.caps_lock) snap.flags |= KSLS_FLAG_CAPS_LOCK;
    if (led.num_lock) snap.flags |= KSLS_FLAG_NUM_LOCK;
    if (led.scroll_lock) snap.flags |= KSLS_FLAG_SCROLL_LOCK;
#ifdef CAPS_WORD_ENABLE
    if (is_caps_word_on()) snap.flags |= KSLS_FLAG_CAPS_WORD;
#endif
    if (ksr_overlay.armed) snap.flags |= KSLS_FLAG_OVERLAY_ARMED;
#ifdef KEEBART_STUDIO_LOCALES
    if (ksl_qmk_macro_playing()) snap.flags |= KSLS_FLAG_MACRO_PLAYING;
    if (ksl_qmk_macro_recording()) snap.flags2 |= KSLS_FLAG2_MACRO_RECORDING;
#endif
#ifdef KEY_OVERRIDE_ENABLE
    if (!key_override_is_enabled()) snap.flags2 |= KSLS_FLAG2_KEY_OVERRIDES_OFF;
#endif
    snap.toggle_seq = ksr_overlay.toggle_seq;
#ifdef KEEBART_STUDIO_LOCALES
    snap.computer = (uint8_t)ksl_qmk_display_computer();
#endif
    bool unlocked = (op == KSLS_OP_ACTIVE) &&
                    ((vial_unlocked && !vial_unlock_in_progress) || overlay_matrix);
    if (unlocked) {
        uint8_t rows = MATRIX_ROWS;
        if (rows > KSLS_MAX_MATRIX_BYTES) {
            rows = KSLS_MAX_MATRIX_BYTES;
        }
        snap.matrix_len = rows;
        for (uint8_t r = 0; r < rows; r++) {
            snap.matrix[r] = (uint8_t)(matrix_get_row(r) & ((1u << MATRIX_COLS) - 1u));
        }
#ifdef KEEBART_STUDIO_LOCALES
        snap.leader_active = ksl_qmk_leader_live(&snap.leader_count, &snap.leader_match_mask);
        if (!snap.leader_active) {
            snap.leader_result = ksl_qmk_leader_feedback(&snap.leader_result_index);
            ksl_qmk_repeat_last(&snap.last_repeat_code, &snap.last_repeat_mods);
        }
#endif
    }
    data[6] = KSR_OK;
    ksls_pack(data + 7, &snap, unlocked, false);
}
