// SPDX-License-Identifier: GPL-2.0-or-later
#include "peer_sync.h"
#include <string.h>

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static bool zero_tail(const uint8_t *p, size_t from) {
    for (size_t i = from; i < 32; i++) {
        if (p[i]) return false;
    }
    return true;
}
static bool all_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i]) return false;
    }
    return true;
}

uint32_t ksp_crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
        for (unsigned b = 0; b < 8; b++) {
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1u));
        }
    }
    return ~c;
}

uint32_t ksp_crc32(const uint8_t *data, size_t len) {
    return ksp_crc32_update(0u, data, len);
}

void ksp_reset(struct ksp_state *s) {
    memset(s, 0, sizeof(*s));
}

static uint8_t count_bits(uint8_t mask) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < 2; i++) {
        if (mask & (1u << i)) c++;
    }
    return c;
}

static uint8_t progress_pct(const struct ksp_state *s) {
    if (s->step == KSP_STEP_IDLE) {
        return s->result == KSP_OK ? 100u : 0u;
    }
    uint8_t total = count_bits(s->requested_mask);
    if (!total) return 100u;
    uint8_t done = count_bits(s->synced_mask & s->requested_mask);
    uint8_t kind_pct = 0;
    switch (s->step) {
        case KSP_STEP_DIGEST: kind_pct = 5u; break;
        case KSP_STEP_BEGIN: kind_pct = 10u; break;
        case KSP_STEP_WRITE:
            kind_pct = s->master_len
                ? (uint8_t)(10u + ((uint32_t)s->write_offset * 75u) / s->master_len)
                : 85u;
            break;
        case KSP_STEP_COMMIT: kind_pct = 90u; break;
        case KSP_STEP_POLL: kind_pct = 95u; break;
        default: break;
    }
    uint32_t pct = ((uint32_t)done * 100u + kind_pct) / total;
    return pct > 99u ? 99u : (uint8_t)pct;
}

static void fill_host_status(const struct ksp_state *s, uint8_t data[32], enum ksp_status code) {
    data[6] = (uint8_t)code;
    data[7] = s->step != KSP_STEP_IDLE ? 1u : 0u;
    data[8] = s->result;
    data[9] = s->requested_mask;
    data[10] = s->synced_mask;
    data[11] = progress_pct(s);
    put32(data + 12, s->generation);
}

static bool valid_kind(uint8_t kind) {
    return kind == KSP_KIND_EEPROM || kind == KSP_KIND_MACROS;
}

static bool next_kind(uint8_t requested, uint8_t synced, uint8_t *out_kind) {
    uint8_t pending = requested & (uint8_t)~synced;
    for (uint8_t k = 0; k < 2; k++) {
        if (pending & (1u << k)) {
            *out_kind = k;
            return true;
        }
    }
    return false;
}

static void fail_master(struct ksp_state *s, enum ksp_status status) {
    s->step = KSP_STEP_IDLE;
    s->result = (uint8_t)status;
    s->retry_count = 0;
}

static bool send_peer(struct ksp_state *s, const struct ksp_platform *p, uint8_t req[32], uint8_t rep[32]) {
    req[0] = 0xCAu;
    req[1] = 'K';
    req[2] = 'B';
    req[3] = 1u;
    req[4] = KSP_OP;
    req[5] = ++s->rpc_seq;
    memset(rep, 0, 32);
    return p->rpc(req, rep) && memcmp(req, rep, 6) == 0;
}

void ksp_handle(
    struct ksp_state *s,
    const struct ksp_platform *p,
    uint8_t data[32],
    bool is_master,
    bool internal,
    bool blocked,
    uint32_t now
) {
    uint8_t in[32];
    memcpy(in, data, 32);
    memset(data + 6, 0, 26);

    if (in[0] != 0xCAu || in[1] != 'K' || in[2] != 'B' || in[3] != 1u || in[4] != KSP_OP) {
        data[6] = KSP_BAD_PACKET;
        return;
    }

    uint8_t subop = in[6];
    if (subop == KSP_HOST_STATUS) {
        if (internal || !is_master) {
            data[6] = KSP_UNSUPPORTED;
            return;
        }
        if (!zero_tail(in, 7)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        fill_host_status(s, data, KSP_OK);
        return;
    }

    if (subop == KSP_HOST_SYNC) {
        if (internal || !is_master) {
            data[6] = KSP_UNSUPPORTED;
            return;
        }
        uint8_t mask = in[7];
        if (!mask || (mask & ~KSP_MASK_ALL) != 0 || !zero_tail(in, 8)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (blocked || s->step != KSP_STEP_IDLE) {
            data[6] = KSP_BUSY;
            return;
        }
        s->generation++;
        s->started = now;
        s->requested_mask = mask;
        s->synced_mask = 0;
        s->result = KSP_PENDING;
        s->retry_count = 0;
        s->step = KSP_STEP_DIGEST;
        fill_host_status(s, data, KSP_PENDING);
        return;
    }

    // Internal split-link commands are accepted ONLY on the secondary half via internal RPC.
    if (!internal || is_master) {
        data[6] = KSP_UNSUPPORTED;
        return;
    }

    if (subop == KSP_PEER_DIGEST) {
        uint8_t kind = in[7];
        if (!valid_kind(kind) || !zero_tail(in, 8)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        uint16_t len = p->length(kind);
        uint32_t crc = p->digest(kind);
        data[6] = KSP_OK;
        data[7] = s->peer_pending ? 1u : 0u;
        data[8] = s->peer_result;
        data[9] = kind;
        put16(data + 10, len);
        put32(data + 12, crc);
        return;
    }

    if (subop == KSP_PEER_BEGIN) {
        uint8_t kind = in[7];
        uint16_t len = get16(in + 8);
        uint32_t crc = get32(in + 10);
        if (!valid_kind(kind) || !zero_tail(in, 14)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (blocked || s->peer_pending) {
            data[6] = KSP_BUSY;
            return;
        }
        uint16_t expected = p->length(kind);
        if (len != expected || len == 0 || len > KSP_MAX_BYTES) {
            data[6] = KSP_BOUNDS;
            return;
        }
        memset(s->buf, 0, len);
        s->stage_kind = kind;
        s->stage_len = len;
        s->stage_crc = crc;
        s->stage_open = true;
        data[6] = KSP_OK;
        return;
    }

    if (subop == KSP_PEER_WRITE) {
        uint8_t kind = in[7];
        uint16_t offset = get16(in + 8);
        uint8_t len = in[10];
        if (!valid_kind(kind)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (len == 0 || len > KSP_CHUNK) {
            data[6] = KSP_BOUNDS;
            return;
        }
        if (!zero_tail(in, 11u + len)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (blocked || s->peer_pending) {
            data[6] = KSP_BUSY;
            return;
        }
        if (!s->stage_open || kind != s->stage_kind) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if ((uint32_t)offset + len > s->stage_len) {
            data[6] = KSP_BOUNDS;
            return;
        }
        memcpy(s->buf + offset, in + 11, len);
        data[6] = KSP_OK;
        return;
    }

    if (subop == KSP_PEER_COMMIT) {
        uint8_t kind = in[7];
        uint16_t len = get16(in + 8);
        uint32_t crc = get32(in + 10);
        if (!valid_kind(kind) || !zero_tail(in, 14)) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (blocked || s->peer_pending) {
            data[6] = KSP_BUSY;
            return;
        }
        if (!s->stage_open || kind != s->stage_kind || len != s->stage_len || crc != s->stage_crc) {
            data[6] = KSP_BAD_PACKET;
            return;
        }
        if (ksp_crc32(s->buf, s->stage_len) != s->stage_crc) {
            s->stage_open = false;
            data[6] = KSP_CRC;
            return;
        }
        if (!p->validate(s->stage_kind, s->buf, s->stage_len)) {
            s->stage_open = false;
            data[6] = KSP_BAD_PACKET;
            return;
        }
        // Never write flash inside the RPC thread callback; defer to core 0 ksp_task.
        s->stage_open = false;
        s->peer_pending = true;
        s->peer_result = KSP_PENDING;
        data[6] = KSP_PENDING;
        return;
    }

    data[6] = KSP_BAD_PACKET;
}

void ksp_task(
    struct ksp_state *s,
    const struct ksp_platform *p,
    bool is_master,
    bool blocked,
    uint32_t now
) {
    if (!is_master) {
        if (!s->peer_pending || blocked) return;
        s->peer_pending = false;
        if (s->stage_len == 0 || s->stage_len > KSP_MAX_BYTES ||
            ksp_crc32(s->buf, s->stage_len) != s->stage_crc) {
            s->peer_result = KSP_CRC;
            return;
        }
        if (!p->validate(s->stage_kind, s->buf, s->stage_len)) {
            s->peer_result = KSP_BAD_PACKET;
            return;
        }
        enum ksp_status st = p->commit(s->stage_kind, s->buf, s->stage_len);
        if (st == KSP_OK && p->digest(s->stage_kind) != s->stage_crc) {
            st = KSP_IO;
        }
        s->peer_result = (uint8_t)st;
        return;
    }

    if (s->step == KSP_STEP_IDLE) return;
    if (blocked) {
        fail_master(s, KSP_BUSY);
        return;
    }
    if ((uint32_t)(now - s->started) >= KSP_TIMEOUT_MS) {
        fail_master(s, KSP_PEER);
        return;
    }

    uint8_t req[32];
    uint8_t rep[32];

    if (s->step == KSP_STEP_DIGEST) {
        uint8_t kind = 0;
        if (!next_kind(s->requested_mask, s->synced_mask, &kind)) {
            s->step = KSP_STEP_IDLE;
            s->result = KSP_OK;
            s->retry_count = 0;
            return;
        }
        s->active_kind = kind;
        uint16_t len = p->length(kind);
        if (len == 0 || len > KSP_MAX_BYTES) {
            fail_master(s, KSP_BOUNDS);
            return;
        }
        uint32_t local_crc = p->digest(kind);

        memset(req, 0, sizeof(req));
        req[6] = KSP_PEER_DIGEST;
        req[7] = kind;
        if (!send_peer(s, p, req, rep) || rep[6] != KSP_OK || rep[9] != kind) {
            if (++s->retry_count >= KSP_MAX_RETRIES) fail_master(s, KSP_PEER);
            return;
        }
        if (rep[7]) {
            // Peer still finishing a previous deferred commit; wait and poll again.
            return;
        }
        uint16_t peer_len = get16(rep + 10);
        uint32_t peer_crc = get32(rep + 12);
        if (peer_len != len) {
            fail_master(s, KSP_BOUNDS);
            return;
        }
        s->retry_count = 0;
        if (peer_crc == local_crc) {
            s->synced_mask |= (uint8_t)(1u << kind);
            if (!next_kind(s->requested_mask, s->synced_mask, &kind)) {
                s->step = KSP_STEP_IDLE;
                s->result = KSP_OK;
            }
            return;
        }
        if (!p->read(kind, s->buf, len)) {
            fail_master(s, KSP_IO);
            return;
        }
        s->master_len = len;
        s->master_crc = ksp_crc32(s->buf, len);
        if (s->master_crc == peer_crc) {
            s->synced_mask |= (uint8_t)(1u << kind);
            if (!next_kind(s->requested_mask, s->synced_mask, &kind)) {
                s->step = KSP_STEP_IDLE;
                s->result = KSP_OK;
            }
            return;
        }
        s->write_offset = 0;
        s->step = KSP_STEP_BEGIN;
        return;
    }

    if (s->step == KSP_STEP_BEGIN) {
        memset(req, 0, sizeof(req));
        req[6] = KSP_PEER_BEGIN;
        req[7] = s->active_kind;
        put16(req + 8, s->master_len);
        put32(req + 10, s->master_crc);
        if (!send_peer(s, p, req, rep)) {
            if (++s->retry_count >= KSP_MAX_RETRIES) fail_master(s, KSP_PEER);
            return;
        }
        if (rep[6] == KSP_BUSY) {
            if (++s->retry_count >= KSP_MAX_RETRIES) fail_master(s, KSP_BUSY);
            return;
        }
        if (rep[6] != KSP_OK) {
            fail_master(s, (enum ksp_status)rep[6]);
            return;
        }
        s->retry_count = 0;
        s->write_offset = 0;
        s->step = KSP_STEP_WRITE;
        return;
    }

    if (s->step == KSP_STEP_WRITE) {
        for (unsigned burst = 0; burst < 2; burst++) {
            while (s->write_offset < s->master_len) {
                uint16_t rem = (uint16_t)(s->master_len - s->write_offset);
                uint8_t n = rem > KSP_CHUNK ? (uint8_t)KSP_CHUNK : (uint8_t)rem;
                if (all_zero(s->buf + s->write_offset, n)) {
                    s->write_offset = (uint16_t)(s->write_offset + n);
                } else {
                    break;
                }
            }
            if (s->write_offset >= s->master_len) {
                s->retry_count = 0;
                s->step = KSP_STEP_COMMIT;
                return;
            }
            uint16_t rem = (uint16_t)(s->master_len - s->write_offset);
            uint8_t n = rem > KSP_CHUNK ? (uint8_t)KSP_CHUNK : (uint8_t)rem;
            memset(req, 0, sizeof(req));
            req[6] = KSP_PEER_WRITE;
            req[7] = s->active_kind;
            put16(req + 8, s->write_offset);
            req[10] = n;
            memcpy(req + 11, s->buf + s->write_offset, n);
            if (!send_peer(s, p, req, rep)) {
                if (++s->retry_count >= KSP_MAX_RETRIES) fail_master(s, KSP_PEER);
                return;
            }
            if (rep[6] == KSP_BUSY) {
                if (++s->retry_count >= KSP_MAX_RETRIES) fail_master(s, KSP_BUSY);
                return;
            }
            if (rep[6] != KSP_OK) {
                fail_master(s, (enum ksp_status)rep[6]);
                return;
            }
            s->retry_count = 0;
            s->write_offset = (uint16_t)(s->write_offset + n);
            if (s->write_offset >= s->master_len) {
                s->step = KSP_STEP_COMMIT;
                return;
            }
        }
        return;
    }

    if (s->step == KSP_STEP_COMMIT) {
        memset(req, 0, sizeof(req));
        req[6] = KSP_PEER_COMMIT;
        req[7] = s->active_kind;
        put16(req + 8, s->master_len);
        put32(req + 10, s->master_crc);
        // Never replay KSP_PEER_COMMIT on transport timeout or BUSY; reconcile read-only via KSP_PEER_DIGEST.
        bool ok = send_peer(s, p, req, rep);
        if (ok && rep[6] != KSP_OK && rep[6] != KSP_PENDING && rep[6] != KSP_BUSY) {
            fail_master(s, (enum ksp_status)rep[6]);
            return;
        }
        s->retry_count = 0;
        s->step = KSP_STEP_POLL;
        return;
    }

    if (s->step == KSP_STEP_POLL) {
        memset(req, 0, sizeof(req));
        req[6] = KSP_PEER_DIGEST;
        req[7] = s->active_kind;
        if (!send_peer(s, p, req, rep) || rep[6] != KSP_OK || rep[9] != s->active_kind) {
            // Peer may be erasing/programming RP2040 flash with interrupts disabled; wait until overall deadline.
            return;
        }
        if (rep[7]) {
            // Deferred commit still pending on peer.
            return;
        }
        uint16_t peer_len = get16(rep + 10);
        uint32_t peer_crc = get32(rep + 12);
        if (peer_len == s->master_len && peer_crc == s->master_crc) {
            s->synced_mask |= (uint8_t)(1u << s->active_kind);
            s->retry_count = 0;
            uint8_t next = 0;
            if (next_kind(s->requested_mask, s->synced_mask, &next)) {
                s->step = KSP_STEP_DIGEST;
            } else {
                s->step = KSP_STEP_IDLE;
                s->result = KSP_OK;
            }
            return;
        }
        if (rep[8] != KSP_OK && rep[8] != KSP_PENDING) {
            fail_master(s, (enum ksp_status)rep[8]);
            return;
        }
        // Peer is idle and its persisted digest does not match; do not auto-replay commit.
        fail_master(s, KSP_PEER);
    }
}
