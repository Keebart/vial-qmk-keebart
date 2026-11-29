// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KSP_OP 0xE5u
#define KSP_MAX_BYTES 4096u
#define KSP_CHUNK 21u
#define KSP_TIMEOUT_MS 15000u
#define KSP_MAX_RETRIES 24u

enum ksp_status {
    KSP_OK = 0,
    KSP_BAD_PACKET = 1,
    KSP_BOUNDS = 2,
    KSP_CRC = 3,
    KSP_BUSY = 4,
    KSP_IO = 5,
    KSP_PEER = 6,
    KSP_PENDING = 7,
    KSP_UNSUPPORTED = 8,
};

enum ksp_kind {
    KSP_KIND_EEPROM = 0,
    KSP_KIND_MACROS = 1,
};

#define KSP_MASK_EEPROM (1u << KSP_KIND_EEPROM)
#define KSP_MASK_MACROS (1u << KSP_KIND_MACROS)
#define KSP_MASK_ALL (KSP_MASK_EEPROM | KSP_MASK_MACROS)

enum ksp_subop {
    KSP_HOST_STATUS = 0x00,
    KSP_HOST_SYNC = 0x01,
    KSP_PEER_DIGEST = 0x10,
    KSP_PEER_BEGIN = 0x11,
    KSP_PEER_WRITE = 0x12,
    KSP_PEER_COMMIT = 0x13,
};

enum ksp_step {
    KSP_STEP_IDLE = 0,
    KSP_STEP_DIGEST = 1,
    KSP_STEP_BEGIN = 2,
    KSP_STEP_WRITE = 3,
    KSP_STEP_COMMIT = 4,
    KSP_STEP_POLL = 5,
};

struct ksp_platform {
    uint16_t (*length)(uint8_t kind);
    uint32_t (*digest)(uint8_t kind);
    bool (*read)(uint8_t kind, uint8_t *out, uint16_t len);
    bool (*validate)(uint8_t kind, const uint8_t *data, uint16_t len);
    enum ksp_status (*commit)(uint8_t kind, const uint8_t *data, uint16_t len);
    bool (*rpc)(const uint8_t in[32], uint8_t out[32]);
};

struct ksp_state {
    uint8_t buf[KSP_MAX_BYTES];
    uint32_t generation;
    uint32_t started;
    uint32_t master_crc;
    uint32_t stage_crc;
    uint16_t master_len;
    uint16_t write_offset;
    uint16_t stage_len;
    uint8_t step;
    uint8_t result;
    uint8_t requested_mask;
    uint8_t synced_mask;
    uint8_t active_kind;
    uint8_t retry_count;
    uint8_t rpc_seq;
    uint8_t stage_kind;
    uint8_t peer_result;
    bool stage_open;
    bool peer_pending;
};

uint32_t ksp_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t ksp_crc32(const uint8_t *data, size_t len);
void ksp_reset(struct ksp_state *s);
void ksp_handle(
    struct ksp_state *s,
    const struct ksp_platform *p,
    uint8_t data[32],
    bool is_master,
    bool internal,
    bool blocked,
    uint32_t now
);
void ksp_task(
    struct ksp_state *s,
    const struct ksp_platform *p,
    bool is_master,
    bool blocked,
    uint32_t now
);
