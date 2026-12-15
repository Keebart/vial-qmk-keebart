// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Read-only fingerprints over the same byte streams exposed by VIA/Vial.
// Generations count observed changes within a boot. Never trust one without
// a fresh CRC and length. No persistent metadata or extra flash writes.
typedef struct {
    uint32_t crc;
    uint16_t length, used;
} ks_digest;

static void ks_accumulate(ks_digest *s, const uint8_t *bytes, uint16_t count) {
    for (uint16_t i = 0; i < count; ++i) {
        ++s->length;
        if (bytes[i]) s->used = s->length;
        s->crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            s->crc = (s->crc >> 1) ^ (0xedb88320u & (0u - (s->crc & 1u)));
    }
}

static bool ks_digest_section(uint8_t section, ks_digest *s) {
    if (section <= 1) {
        const unsigned size = section ? dynamic_keymap_macro_get_buffer_size()
                                      : DYNAMIC_KEYMAP_LAYER_COUNT * MATRIX_ROWS * MATRIX_COLS * 2u;
        if (!size || size > 16384) return false;
        uint8_t chunk[28];
        while (s->length < size) {
            unsigned n = size - s->length;
            if (n > sizeof(chunk)) n = sizeof(chunk);
            if (section) dynamic_keymap_macro_get_buffer(s->length, n, chunk);
            else dynamic_keymap_get_buffer(s->length, n, chunk);
            ks_accumulate(s, chunk, n);
        }
    } else if (section == 2) {
        for (unsigned i = 0; i < VIAL_TAP_DANCE_ENTRIES; ++i) {
            vial_tap_dance_entry_t td = {0};
            if (dynamic_keymap_get_tap_dance(i, &td)) return false;
            ks_accumulate(s, (const uint8_t *)&td, sizeof(td));
        }
    } else if (section == 3) {
        // Studio locales extend the Vial combo table to 64 entries.
        for (unsigned i = 0; i < 64; ++i) {
            vial_combo_entry_t combo = {0};
            if (dynamic_keymap_get_combo(i, &combo)) return false;
            ks_accumulate(s, (const uint8_t *)&combo, sizeof(combo));
        }
#ifdef ENCODER_MAP_ENABLE
    } else if (section == 4) {
        for (unsigned l = 0; l < DYNAMIC_KEYMAP_LAYER_COUNT; ++l)
            for (unsigned e = 0; e < NUM_ENCODERS; ++e)
                for (unsigned cw = 0; cw < 2; ++cw) {
                    uint16_t code = dynamic_keymap_get_encoder(l, e, cw);
                    const uint8_t bytes[] = {code >> 8, (uint8_t)code};
                    ks_accumulate(s, bytes, 2);
                }
#endif
    } else if (section >= 5 && section <= 7) {
        // Hash current bytes, not a cached status field. Never inspect a
        // legacy saved slot using the size of a current-format payload.
        if (ksr.job || ksr.remote_save || !ksr.length || ksr.length > KSR_MAX_BYTES) return false;
        const uint8_t *payload = ksr.active;
        if (section == 6) {
            const uint8_t *record = ksr_platform_saved();
            if (!record || record[4] != KSR_STORAGE_VERSION) return false;
            payload = record + KSR_HEADER_SIZE;
        } else if (section == 7) {
            if (!ksr.stage.valid || ksr.stage.length != ksr.length) return false;
            payload = ksr.stage.data;
        }
        ks_accumulate(s, payload, ksr.length);
    } else return false;
    s->crc = ~s->crc;
    return true;
}

static void ks_fingerprint(uint8_t data[32]) {
    static uint32_t last[8], generation[8];
    uint8_t section = data[6];
    bool valid = data[0] == KSR_COMMAND && data[1] == 'K' && data[2] == 'B' &&
                 data[3] == KSR_VERSION && data[4] == 0xf3 && section < 8;
    for (unsigned i = 11; i < 32; ++i) valid &= !data[i];
    // Echo sequence, section and a fresh 4-byte challenge.
    memset(data + 11, 0, 21);
    data[11] = KSR_BAD_PACKET;
    ks_digest s = {.crc = UINT32_MAX};
    if (!valid || !ks_digest_section(section, &s)) return;
    if (!generation[section] || last[section] != s.crc) {
        last[section] = s.crc;
        if (!++generation[section]) ++generation[section];
    }
    data[11] = 0;
    memcpy(data + 12, &s.length, 2);
    memcpy(data + 14, &s.used, 2);
    memcpy(data + 16, &s.crc, 4);
    memcpy(data + 20, &generation[section], 4);
}
