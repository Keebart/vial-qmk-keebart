// SPDX-License-Identifier: GPL-2.0-or-later
#include "quantum.h"
#include "vial.h"
#include "via.h"
#include "qmk_settings.h"
#include "rgb_matrix.h"
#include "keycode_config.h"
#include "quantum/nvm/eeprom/nvm_eeprom_eeconfig_internal.h"
#include "quantum/nvm/eeprom/nvm_eeprom_via_internal.h"
#include "hardware/structs/sio.h"
#include "studio_rgb.h"
#include "studio_reset.h"
#include "studio_macro.h"
#include "macro_vm.h"
#include "peer_sync.h"
#include <string.h>

#define KSP_RGB_BYTES 8u
#define KSP_KEYMAP_CFG_BYTES 2u
#define KSP_EEPROM_HEAD (KSP_RGB_BYTES + KSP_KEYMAP_CFG_BYTES)
#define KSP_EEPROM_START ((uint16_t)VIA_EEPROM_CONFIG_END)
#define KSP_EEPROM_END ((uint16_t)KSR_EXPECTED_MACRO_BASE)
#define KSP_EEPROM_BODY ((uint16_t)(KSP_EEPROM_END - KSP_EEPROM_START))
#define KSP_EEPROM_BYTES ((uint16_t)(KSP_EEPROM_HEAD + KSP_EEPROM_BODY))

_Static_assert(sizeof(rgb_config_t) == KSP_RGB_BYTES, "rgb_config_t ABI changed");
_Static_assert(sizeof(keymap_config_t) == KSP_KEYMAP_CFG_BYTES, "keymap_config_t ABI changed");
_Static_assert(VIA_EEPROM_CONFIG_END == 41, "VIA_EEPROM_CONFIG_END changed");
_Static_assert(KSP_EEPROM_END > KSP_EEPROM_START, "Invalid Vial EEPROM bounds");
_Static_assert(KSP_EEPROM_BYTES <= KSP_MAX_BYTES, "Vial EEPROM snapshot exceeds peer sync buffer");
_Static_assert(KM_BYTES == KSP_MAX_BYTES, "Studio macro bank size mismatch");

static struct ksp_state peer_sync_state;

static uint16_t qmk_length(uint8_t kind) {
    if (kind == KSP_KIND_EEPROM) return KSP_EEPROM_BYTES;
    if (kind == KSP_KIND_MACROS) return KM_BYTES;
    return 0;
}

static uint32_t qmk_digest(uint8_t kind) {
    if (kind == KSP_KIND_MACROS) {
        return ksp_crc32(ksm_active_bytes(), KM_BYTES);
    }
    if (kind != KSP_KIND_EEPROM) return 0;
    rgb_config_t rgb;
    keymap_config_t km;
    eeconfig_read_rgb_matrix(&rgb);
    eeconfig_read_keymap(&km);
    uint32_t crc = ksp_crc32_update(0u, (const uint8_t *)&rgb, sizeof(rgb));
    crc = ksp_crc32_update(crc, (const uint8_t *)&km, sizeof(km));
    uint8_t chunk[64];
    for (uint16_t off = 0; off < KSP_EEPROM_BODY; off = (uint16_t)(off + sizeof(chunk))) {
        uint16_t n = (uint16_t)(KSP_EEPROM_BODY - off);
        if (n > sizeof(chunk)) n = sizeof(chunk);
        eeprom_read_block(chunk, (const void *)(uintptr_t)(KSP_EEPROM_START + off), n);
        crc = ksp_crc32_update(crc, chunk, n);
    }
    return crc;
}

static bool qmk_read(uint8_t kind, uint8_t *out, uint16_t len) {
    if (kind == KSP_KIND_MACROS) {
        if (len != KM_BYTES) return false;
        memcpy(out, ksm_active_bytes(), KM_BYTES);
        return true;
    }
    if (kind == KSP_KIND_EEPROM) {
        if (len != KSP_EEPROM_BYTES) return false;
        rgb_config_t rgb;
        keymap_config_t km;
        eeconfig_read_rgb_matrix(&rgb);
        eeconfig_read_keymap(&km);
        memcpy(out, &rgb, sizeof(rgb));
        memcpy(out + sizeof(rgb), &km, sizeof(km));
        eeprom_read_block(out + KSP_EEPROM_HEAD, (const void *)(uintptr_t)KSP_EEPROM_START, KSP_EEPROM_BODY);
        return true;
    }
    return false;
}

static bool qmk_validate(uint8_t kind, const uint8_t *data, uint16_t len) {
    if (kind == KSP_KIND_EEPROM) return len == KSP_EEPROM_BYTES;
    if (kind == KSP_KIND_MACROS) return len == KM_BYTES && km_valid(data, KM_BYTES, KM_COUNT);
    return false;
}

static void update_eeprom_diff(uint16_t base, const uint8_t *src, uint16_t len) {
    uint8_t cur[64];
    for (uint16_t off = 0; off < len; off = (uint16_t)(off + sizeof(cur))) {
        uint16_t n = (uint16_t)(len - off);
        if (n > sizeof(cur)) n = sizeof(cur);
        eeprom_read_block(cur, (const void *)(uintptr_t)(base + off), n);
        uint16_t i = 0;
        while (i < n) {
            while (i < n && cur[i] == src[off + i]) i++;
            uint16_t start = i;
            while (i < n && cur[i] != src[off + i]) i++;
            if (i > start) {
                eeprom_write_block(src + off + start, (void *)(uintptr_t)(base + off + start), (size_t)(i - start));
            }
        }
    }
}

static enum ksp_status qmk_commit(uint8_t kind, const uint8_t *data, uint16_t len) {
    if (is_keyboard_master() || sio_hw->cpuid != 0) return KSP_IO;
    if (kind == KSP_KIND_MACROS) {
        if (len != KM_BYTES) return KSP_BOUNDS;
        return ksm_commit_peer(data) ? KSP_OK : KSP_IO;
    }
    if (kind == KSP_KIND_EEPROM) {
        if (len != KSP_EEPROM_BYTES) return KSP_BOUNDS;
        rgb_config_t cur_rgb, next_rgb;
        eeconfig_read_rgb_matrix(&cur_rgb);
        memcpy(&next_rgb, data, sizeof(next_rgb));
        if (memcmp(&cur_rgb, &next_rgb, sizeof(next_rgb)) != 0) {
            eeconfig_update_rgb_matrix(&next_rgb);
            rgb_matrix_reload_from_eeprom();
        }
        keymap_config_t cur_km, next_km;
        eeconfig_read_keymap(&cur_km);
        memcpy(&next_km, data + KSP_RGB_BYTES, sizeof(next_km));
        if (cur_km.raw != next_km.raw) {
            eeconfig_update_keymap(&next_km);
            eeconfig_read_keymap(&keymap_config);
        }
        update_eeprom_diff(KSP_EEPROM_START, data + KSP_EEPROM_HEAD, KSP_EEPROM_BODY);
        qmk_settings_init();
        vial_init();
        return KSP_OK;
    }
    return KSP_BAD_PACKET;
}

static bool qmk_rpc(const uint8_t in[32], uint8_t out[32]) {
    return ksr_platform_rpc(in, out);
}

static const struct ksp_platform qmk_platform = {
    .length = qmk_length,
    .digest = qmk_digest,
    .read = qmk_read,
    .validate = qmk_validate,
    .commit = qmk_commit,
    .rpc = qmk_rpc,
};

static bool sync_blocked(void) {
    return vial_unlock_in_progress || ksr_reset_busy() || ksm_busy();
}

void ksp_qmk_reset(void) {
    ksp_reset(&peer_sync_state);
}

void ksp_qmk_handle(uint8_t data[32], bool internal) {
    ksp_handle(&peer_sync_state, &qmk_platform, data, is_keyboard_master(), internal, sync_blocked(), timer_read32());
}

void ksp_qmk_task(uint32_t now) {
    ksp_task(&peer_sync_state, &qmk_platform, is_keyboard_master(), sync_blocked(), now);
}
