// Override QMK's weak direct-pin hooks only for the Studio Corne Choc Pro.
// The display replaces two switches. On the right, GP25 is also the OLED
// power enable and stays low if the controller does not answer at startup.
// Reserve the pins before bootmagic and debounce, regardless of OLED init.
_Static_assert(MATRIX_ROWS == 8 && MATRIX_COLS == 7, "Corne OLED switch positions");
static pin_t local_pins[MATRIX_ROWS / 2][MATRIX_COLS];

void matrix_init_pins(void) {
    static const pin_t left[][MATRIX_COLS] = DIRECT_PINS;
    static const pin_t right[][MATRIX_COLS] = DIRECT_PINS_RIGHT;
    memcpy(local_pins, is_keyboard_left() ? left : right, sizeof(local_pins));
    if (display_present()) {
        local_pins[0][6] = NO_PIN;
        local_pins[1][6] = NO_PIN;
    }
    for (unsigned row = 0; row < MATRIX_ROWS / 2; ++row) {
        for (unsigned col = 0; col < MATRIX_COLS; ++col) {
            pin_t pin = local_pins[row][col];
            if (pin != NO_PIN) gpio_set_pin_input_high(pin);
        }
    }
}

void matrix_read_cols_on_row(matrix_row_t current[], uint8_t row) {
    matrix_row_t pressed = 0;
    for (unsigned col = 0; col < MATRIX_COLS; ++col) {
        pin_t pin = local_pins[row][col];
        if (pin != NO_PIN && !gpio_read_pin(pin)) pressed |= 1u << col;
    }
    current[row] = pressed;
}
