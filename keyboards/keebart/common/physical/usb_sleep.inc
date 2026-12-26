// Studio wired boards only. QMK polls the debounced split matrix even inside
// USB suspend. Keep its existing RGB suspend bit set on a host-only resume:
// the normal split transaction mirrors that bit to the other half.
extern void last_matrix_activity_trigger(void); // quantum/keyboard.c
static enum { ATTACHING, INTERACTIVE, USB_ASLEEP, WAITING_FOR_INPUT } light_state;
static matrix_row_t held_at_suspend[MATRIX_ROWS];
static bool wake_press;
#ifdef ENCODER_ENABLE
static uint32_t encoder_at_suspend;
#endif

void suspend_power_down_user(void) {
    if (!is_keyboard_master()) return;
    // Allow brief enumeration suspends during the 2.5 s startup splash.
    // A keyboard plugged into a sleeping host may never get configured
    // during startup, so a sustained suspend must still leave it dark.
    if (light_state == ATTACHING && timer_read32() < 2500u) return;
    if (light_state != USB_ASLEEP) {
        for (uint8_t row = 0; row < MATRIX_ROWS; ++row)
            held_at_suspend[row] = matrix_get_row(row);
#ifdef ENCODER_ENABLE
        encoder_at_suspend = last_encoder_activity_time();
#endif
        light_state = USB_ASLEEP;
    }
    // Each suspend tick is followed by QMK's physical wake scan. A key
    // ignored by a sleeping host shouldn't authorize an unrelated later wake.
    wake_press = false;
}

void matrix_scan_user(void) {
    // Called on the USB half after both local and remote rows have been read.
    if (light_state == INTERACTIVE) return;
    if (light_state == ATTACHING) {
        if (usb_device_state_get_configure_state() == USB_DEVICE_STATE_CONFIGURED)
            light_state = INTERACTIVE;
        return;
    }
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        matrix_row_t down = matrix_get_row(row);
        held_at_suspend[row] &= down;
        if (down & ~held_at_suspend[row]) wake_press = true;
    }
    if (light_state == USB_ASLEEP) return;
#ifdef ENCODER_ENABLE
    if (!wake_press && last_encoder_activity_time() == encoder_at_suspend) return;
#else
    if (!wake_press) return;
#endif
    light_state = INTERACTIVE;
    rgb_matrix_set_suspend_state(false);
}

void suspend_wakeup_init_user(void) {
    // QMK has just cleared suspend_state, even for USB reconfiguration.
    if (light_state == USB_ASLEEP && wake_press) {
        // A short wake tap can end during USB_SUSPEND_WAKEUP_DELAY, before
        // keyboard_task sees it. Refresh idle timers without replaying a key.
        last_matrix_activity_trigger();
        light_state = INTERACTIVE;
    } else if (light_state == USB_ASLEEP || light_state == WAITING_FOR_INPUT) {
        light_state = WAITING_FOR_INPUT;
        rgb_matrix_set_suspend_state(true);
    }
}
