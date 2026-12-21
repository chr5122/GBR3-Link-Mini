#ifndef RFU_RELIABLE_H
#define RFU_RELIABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * GBR3 Link Mini v0.4.0 — Wire-compatible 8-byte RelTrailer reliable transport.
 *
 * Pure C, static memory only, zero dynamic allocation, zero ESP-IDF dependency.
 * Matches GBARunner3 ARM7 RfuRadio.cpp RelTrailer format bit-for-bit:
 *   offset 0: uint16_t session  (LE) = ((my_id ^ peer_id) & 0xFFFF) ? : 1
 *   offset 2: uint16_t rel_seq  (LE) = 1..65535 for reliable data; 0 = standalone ACK
 *   offset 4: uint16_t rel_ack  (LE) = highest contiguous rel_seq delivered (0 = none)
 *   offset 6: uint16_t rel_mask (LE) = bit i (0..3) => rel_inc(rel_ack, i+2) buffered OOO
 */

#define RFU_REL_WIN          4u
#define RFU_REL_TRAILER_LEN  8u
#define RFU_REL_MAX_WORDS    24u
#define RFU_REL_MAX_PAYLOAD  (RFU_REL_MAX_WORDS * 4u) /* 96 bytes */

/* Calibrated local 802.11b (Channel 11) timing defaults (milliseconds). */
#define RFU_REL_DEF_FAST_RETX_MS     8u
#define RFU_REL_DEF_NORM_RETX_MS    24u
#define RFU_REL_DEF_SLOW_AFTER_MS  500u
#define RFU_REL_DEF_SLOW_RETX_MS    80u
#define RFU_REL_DEF_STALL_AFTER_MS 2000u
#define RFU_REL_DEF_STALL_RETX_MS  160u
#define RFU_REL_DEF_DELAY_ACK_MS     3u
#define RFU_REL_DEF_DUP_ACK_MS       2u

typedef struct {
    uint16_t session;
    uint16_t rel_seq;
    uint16_t rel_ack;
    uint16_t rel_mask;
} rfu_rel_trailer_t;

typedef struct {
    uint32_t fast_retx_ms;
    uint32_t norm_retx_ms;
    uint32_t slow_after_ms;
    uint32_t slow_retx_ms;
    uint32_t stall_after_ms;
    uint32_t stall_retx_ms;
    uint32_t delay_ack_ms;
    uint32_t dup_ack_ms;
} rfu_rel_config_t;

typedef struct {
    bool     active;
    bool     fast_retx;
    uint16_t rel_seq;
    uint32_t first_send_ms;
    uint32_t last_send_ms;
    uint8_t  len;
    uint8_t  payload[RFU_REL_MAX_PAYLOAD];
} rfu_rel_tx_slot_t;

typedef struct {
    bool     valid;
    uint16_t rel_seq;
    uint8_t  len;
    uint8_t  payload[RFU_REL_MAX_PAYLOAD];
} rfu_rel_rx_slot_t;

typedef struct {
    uint32_t tx_new;
    uint32_t tx_retx_fast;
    uint32_t tx_retx_norm;
    uint32_t tx_ack_only;
    uint32_t rx_data;
    uint32_t rx_delivered;
    uint32_t rx_dup;
    uint32_t rx_ooo;
    uint32_t rx_oob;
    uint32_t rx_ack_only;
    uint32_t rx_bad_session;
    uint32_t rx_backpressure;
} rfu_rel_stats_t;

typedef bool (*rfu_rel_tx_fn)(void *ctx,
                              const uint8_t *payload,
                              size_t len,
                              const rfu_rel_trailer_t *trailer);

typedef bool (*rfu_rel_deliver_fn)(void *ctx,
                                   const uint8_t *payload,
                                   size_t len);

typedef struct {
    bool              bound;
    uint16_t          session;
    uint16_t          tx_next;
    uint16_t          rx_next;
    bool              rx_any;
    uint32_t          my_id;
    uint32_t          peer_id;
    bool              ack_dirty;
    uint32_t          ack_due_ms;
    rfu_rel_config_t  cfg;
    rfu_rel_tx_slot_t tx[RFU_REL_WIN];
    rfu_rel_rx_slot_t rx[RFU_REL_WIN];
    rfu_rel_stats_t   stats;
} rfu_rel_t;

static inline uint16_t rfu_rel_inc(uint16_t s) {
    return (s == 0xFFFFu) ? 1u : (uint16_t)(s + 1u);
}

static inline uint16_t rfu_rel_dec(uint16_t s) {
    return (s <= 1u) ? 0xFFFFu : (uint16_t)(s - 1u);
}

static inline int32_t rfu_rel_diff(uint16_t a, uint16_t b) {
    int32_t d = (int32_t)a - (int32_t)b;
    if (d > 32767) d -= 65535;
    else if (d < -32767) d += 65535;
    return d;
}

static inline uint16_t rfu_rel_make_session(uint32_t a, uint32_t b) {
    uint16_t s = (uint16_t)((a ^ b) & 0xFFFFu);
    return s ? s : 1u;
}

void rfu_rel_encode_trailer(const rfu_rel_trailer_t *tr, uint8_t out[RFU_REL_TRAILER_LEN]);
void rfu_rel_decode_trailer(const uint8_t in[RFU_REL_TRAILER_LEN], rfu_rel_trailer_t *tr);

void rfu_rel_default_config(rfu_rel_config_t *cfg);
void rfu_rel_init(rfu_rel_t *r, const rfu_rel_config_t *cfg);
void rfu_rel_reset(rfu_rel_t *r);
void rfu_rel_bind(rfu_rel_t *r, uint32_t my_id, uint32_t peer_id);

unsigned rfu_rel_inflight_count(const rfu_rel_t *r);
bool     rfu_rel_can_send(const rfu_rel_t *r);
uint16_t rfu_rel_build_ack(const rfu_rel_t *r, uint16_t *out_mask);

bool rfu_rel_send(rfu_rel_t *r,
                  uint32_t now_ms,
                  const uint8_t *payload,
                  size_t len,
                  rfu_rel_tx_fn tx_fn,
                  void *tx_ctx);

bool rfu_rel_on_rx(rfu_rel_t *r,
                   uint32_t now_ms,
                   uint32_t sender_id,
                   uint32_t recipient_id,
                   const uint8_t *payload,
                   size_t len,
                   const rfu_rel_trailer_t *tr,
                   rfu_rel_deliver_fn deliver_fn,
                   void *deliver_ctx);

unsigned rfu_rel_drain_rx(rfu_rel_t *r,
                          uint32_t now_ms,
                          rfu_rel_deliver_fn deliver_fn,
                          void *deliver_ctx);

bool rfu_rel_tick(rfu_rel_t *r,
                  uint32_t now_ms,
                  rfu_rel_tx_fn tx_fn,
                  void *tx_ctx);

#ifdef __cplusplus
}
#endif

#endif /* RFU_RELIABLE_H */
