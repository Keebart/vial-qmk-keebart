// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// The ROM USB boot path leaves main SRAM intact. Only hand off a fresh
// challenge, never a persistent unlock or a command to write flash.
typedef struct {
    uint8_t token[16];
    uint32_t poll, start, reboot;
    bool armed, released, holding, confirmed;
} ks_boot_t;

static inline bool ks_boot_active(ks_boot_t *s, uint32_t now) {
    if (s->armed && !s->confirmed && now - s->poll > 700) *s = (ks_boot_t){0};
    return s->armed;
}

static inline void ks_boot_sample(ks_boot_t *s, uint32_t now, bool down, bool blocked) {
    if (!ks_boot_active(s, now) || s->confirmed) return;
    if (blocked) {
        *s = (ks_boot_t){0};
    } else if (!down) {
        s->released = true;
        s->holding = false;
    } else if (s->released && !s->holding) {
        s->holding = true;
        s->start = now;
    }
}

static inline void ks_boot_request(ks_boot_t *s, uint8_t *p, uint32_t now, uint8_t side, bool blocked) {
    uint8_t request[32];
    memcpy(request, p, 32);
    memset(p + 6, 0, 26);
    p[6] = 0xff;
    if (blocked || s->confirmed || memcmp(request, "\xcaKB\x01\xf2", 5) ||
        request[6] != side || request[7] > 1 || !memcmp(request + 8, (uint8_t[16]){0}, 16) ||
        memcmp(request + 24, (uint8_t[8]){0}, 8)) return;
    if (!ks_boot_active(s, now)) {
        if (request[7]) return;
        s->armed = true;
        memcpy(s->token, request + 8, 16);
    }
    if (memcmp(s->token, request + 8, 16)) return;
    bool ready = s->holding && now - s->start >= 2500;
    if (request[7] && !ready) return;
    s->poll = now;
    p[6] = ready ? 2 : 1;
    p[7] = side;
    memcpy(p + 8, s->token, 16);
    if (request[7]) {
        s->confirmed = true;
        s->reboot = now;
        p[6] = 3;
        uint32_t address = (uint32_t)(uintptr_t)s->token;
        memcpy(p + 24, &address, 4);
    } else {
        // Polls only. The final handoff still returns the SRAM address.
        uint16_t ms = ready ? 2500 : s->holding ? (uint16_t)(now - s->start) : 0;
        p[24] = (uint8_t)ms;
        p[25] = (uint8_t)(ms >> 8);
        p[26] = 'H';
        p[27] = 1;
    }
}
