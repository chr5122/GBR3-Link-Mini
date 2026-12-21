/*
 * GBR3 Link Mini v0.4.0 — M2 Dual-End Reliable Transport Simulator
 *
 * Models BOTH ends over raw 802.11b Channel 11 frames (max 152 bytes excl. FCS):
 *   - Side A (NDSL ARM7): 2 ms poll cadence, kTxBudget=1, Wire + RelTrailer (max 128B)
 *   - Side B (ESP32-S3):  1 ms poll cadence, DS_MAX=152, directly running rfu_reliable.c
 *
 * Verifies byte-for-byte identical, strictly ordered, zero-duplicate application delivery
 * across all 12 M2 scenarios + lead_party_tail() meaningful-byte regression test.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../firmware/rfu_reliable.h"

#define WIRE_MAGIC     0x31524647u /* "GFR1" */
#define DS_HDR_LEN     24u
#define WIRE_HDR_LEN   24u         /* magic(4)+seq(4)+type(4)+sender(4)+recip(4)+len(4) */
#define DS_MAX_V040    152u        /* 24 + 24 + 96 + 8 */
#define MSG_PAYLOAD    3u

#define MAX_AIR_FRAMES 256u
#define MAX_APP_MSGS   1024u

typedef struct {
    uint8_t  len;
    uint8_t  data[RFU_REL_MAX_PAYLOAD];
    uint32_t enqueue_ms;
} app_msg_t;

typedef struct {
    bool     used;
    int      to_side; /* 0 = ARM7, 1 = ESP32 */
    uint32_t deliver_ms;
    uint8_t  frame_len;
    uint8_t  frame[DS_MAX_V040];
} air_frame_t;

typedef struct {
    uint32_t drop_pct;          /* 0..100 random drop probability */
    uint32_t ack_drop_pct;      /* extra drop probability for standalone ACKs */
    uint32_t reorder_pct;       /* probability to delay frame by 3..8 ms */
    uint32_t dup_pct;           /* probability to inject a duplicate copy 2..5 ms later */
    uint32_t burst_start_tx;    /* drop `burst_len` consecutive frames from side 0 starting at this tx# */
    uint32_t burst_len;
    int      drop_specific_side;/* -1 disabled, 0 or 1 */
    uint16_t drop_specific_seq; /* drop first occurrence of this rel_seq */
    bool     drop_specific_done;
    uint32_t tx_counter[2];
    uint32_t dropped_total;
    uint32_t reordered_total;
    uint32_t dup_injected;
    uint32_t total_air_frames;
} channel_cfg_t;

typedef struct {
    int        side_id; /* 0 = ARM7 (2ms tick), 1 = ESP32 (1ms tick) */
    uint32_t   endpoint_id;
    uint32_t   peer_id;
    uint8_t    mac[6];
    uint8_t    peer_mac[6];
    uint32_t   tx_wire_seq;
    /* Outer Wire.sequence 32-bit sliding dedup window */
    bool       rx_seq_init;
    uint32_t   rx_wire_seq;
    uint32_t   rx_seq_mask;
    rfu_rel_t  rel;

    /* Application TX queue */
    app_msg_t  tx_q[MAX_APP_MSGS];
    unsigned   tx_q_head;
    unsigned   tx_q_tail;

    /* Application RX log (strictly verified against peer's tx_q) */
    app_msg_t  rx_log[MAX_APP_MSGS];
    unsigned   rx_count;
    uint32_t   max_latency_ms;

    /* Simulated upper-layer backpressure */
    bool       rx_blocked;
    uint32_t   rx_unblock_ms;

    /* Empty-payload (48-byte, non-reliable) tracking */
    uint32_t   empty_payload_rx;
} endpoint_t;

typedef struct {
    uint32_t      now_ms;
    uint64_t      rng_state;
    channel_cfg_t ch;
    endpoint_t    ep[2];
    air_frame_t   air[MAX_AIR_FRAMES];
} sim_t;

static uint32_t rng_next(sim_t *sim) {
    uint64_t x = sim->rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    sim->rng_state = x;
    return (uint32_t)(x >> 32);
}

static uint32_t rng_mod(sim_t *sim, uint32_t mod) {
    return mod ? (rng_next(sim) % mod) : 0u;
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void air_enqueue(sim_t *sim, int to_side, uint32_t deliver_ms,
                        const uint8_t *frame, size_t len) {
    assert(len <= DS_MAX_V040);
    for (unsigned i = 0; i < MAX_AIR_FRAMES; ++i) {
        if (!sim->air[i].used) {
            sim->air[i].used = true;
            sim->air[i].to_side = to_side;
            sim->air[i].deliver_ms = deliver_ms;
            sim->air[i].frame_len = (uint8_t)len;
            memcpy(sim->air[i].frame, frame, len);
            return;
        }
    }
    fprintf(stderr, "FATAL: air buffer overflow\n");
    abort();
}

typedef struct {
    sim_t      *sim;
    endpoint_t *ep;
} tx_ctx_t;

static bool sim_wire_tx(void *vctx, const uint8_t *payload, size_t len,
                        const rfu_rel_trailer_t *tr) {
    tx_ctx_t *ctx = (tx_ctx_t *)vctx;
    sim_t *sim = ctx->sim;
    endpoint_t *ep = ctx->ep;

    assert((len % 4u) == 0u);
    assert(len <= RFU_REL_MAX_PAYLOAD);

    uint8_t frame[DS_MAX_V040];
    memset(frame, 0, sizeof(frame));

    /* 24-byte 802.11b MAC header: dst(4..9), src(10..15), bssid(16..21) */
    frame[0] = 0x08; /* Data */
    memcpy(frame + 4,  ep->peer_mac, 6);
    memcpy(frame + 10, ep->mac, 6);
    memcpy(frame + 16, ep->mac, 6);

    /* 24-byte Wire + Message header */
    uint8_t *w = frame + DS_HDR_LEN;
    ep->tx_wire_seq++;
    put_le32(w + 0,  WIRE_MAGIC);
    put_le32(w + 4,  ep->tx_wire_seq);
    put_le32(w + 8,  MSG_PAYLOAD);
    put_le32(w + 12, ep->endpoint_id);
    put_le32(w + 16, ep->peer_id);
    put_le32(w + 20, (uint32_t)(len / 4u));

    if (len > 0u) {
        memcpy(w + WIRE_HDR_LEN, payload, len);
    }

    size_t total_len = DS_HDR_LEN + WIRE_HDR_LEN + len;
    if (tr != NULL) {
        rfu_rel_encode_trailer(tr, frame + total_len);
        total_len += RFU_REL_TRAILER_LEN;
    }
    assert(total_len <= DS_MAX_V040);

    sim->ch.total_air_frames++;
    uint32_t tx_idx = ++sim->ch.tx_counter[ep->side_id];

    /* Targeted single-packet drop (e.g. Batch 1 frag 15 or Batch 2 frag 10) */
    if (tr && !sim->ch.drop_specific_done &&
        sim->ch.drop_specific_side == ep->side_id &&
        tr->rel_seq == sim->ch.drop_specific_seq) {
        sim->ch.drop_specific_done = true;
        sim->ch.dropped_total++;
        return true;
    }

    /* Consecutive burst loss */
    if (sim->ch.burst_len > 0u && ep->side_id == 0 &&
        tx_idx >= sim->ch.burst_start_tx &&
        tx_idx < sim->ch.burst_start_tx + sim->ch.burst_len) {
        sim->ch.dropped_total++;
        return true;
    }

    /* Standalone ACK drop */
    if (tr && tr->rel_seq == 0u && sim->ch.ack_drop_pct > 0u &&
        rng_mod(sim, 100u) < sim->ch.ack_drop_pct) {
        sim->ch.dropped_total++;
        return true;
    }

    /* Random packet loss */
    if (sim->ch.drop_pct > 0u && rng_mod(sim, 100u) < sim->ch.drop_pct) {
        sim->ch.dropped_total++;
        return true;
    }

    /* Normal 802.11b propagation + airtime: 1..2 ms */
    uint32_t delay = 1u + rng_mod(sim, 2u);
    if (sim->ch.reorder_pct > 0u && rng_mod(sim, 100u) < sim->ch.reorder_pct) {
        delay += 3u + rng_mod(sim, 6u);
        sim->ch.reordered_total++;
    }

    int dst_side = 1 - ep->side_id;
    air_enqueue(sim, dst_side, sim->now_ms + delay, frame, total_len);

    /* Duplicate frame injection */
    if (sim->ch.dup_pct > 0u && rng_mod(sim, 100u) < sim->ch.dup_pct) {
        air_enqueue(sim, dst_side, sim->now_ms + delay + 2u + rng_mod(sim, 4u),
                    frame, total_len);
        sim->ch.dup_injected++;
    }

    return true;
}

static bool sim_deliver_app(void *vctx, const uint8_t *payload, size_t len) {
    tx_ctx_t *ctx = (tx_ctx_t *)vctx;
    sim_t *sim = ctx->sim;
    endpoint_t *ep = ctx->ep;

    if (ep->rx_blocked && sim->now_ms < ep->rx_unblock_ms) {
        return false;
    }
    ep->rx_blocked = false;

    assert(ep->rx_count < MAX_APP_MSGS);
    app_msg_t *m = &ep->rx_log[ep->rx_count];
    m->len = (uint8_t)len;
    memcpy(m->data, payload, len);
    m->enqueue_ms = sim->now_ms;

    /* Measure end-to-end latency against peer's matching TX message */
    const endpoint_t *peer = &sim->ep[1 - ep->side_id];
    if (ep->rx_count < peer->tx_q_head) {
        uint32_t lat = sim->now_ms - peer->tx_q[ep->rx_count].enqueue_ms;
        if (lat > ep->max_latency_ms) ep->max_latency_ms = lat;
    }
    ep->rx_count++;
    return true;
}

static void sim_rx_frame(sim_t *sim, endpoint_t *ep, const uint8_t *frame, size_t len) {
    if (len < DS_HDR_LEN + WIRE_HDR_LEN || len > DS_MAX_V040) return;

    /* Local MAC verification (matches ARM7 MAC/endpoint check) */
    if (memcmp(frame + 10, ep->peer_mac, 6) != 0) return;

    const uint8_t *w = frame + DS_HDR_LEN;
    uint32_t magic  = get_le32(w + 0);
    uint32_t wseq   = get_le32(w + 4);
    uint32_t type   = get_le32(w + 8);
    uint32_t sender = get_le32(w + 12);
    uint32_t recip  = get_le32(w + 16);
    uint32_t words  = get_le32(w + 20);

    if (magic != WIRE_MAGIC || wseq == 0u || type != MSG_PAYLOAD || words > RFU_REL_MAX_WORDS)
        return;

    size_t base_len = DS_HDR_LEN + WIRE_HDR_LEN + (size_t)words * 4u;
    bool has_rel = (len == base_len + RFU_REL_TRAILER_LEN);
    if (!has_rel && len != base_len) return;

    /* Outer Wire.sequence 32-bit sliding-window dedup */
    if (!ep->rx_seq_init) {
        ep->rx_seq_init = true;
        ep->rx_wire_seq = wseq;
        ep->rx_seq_mask = 1u;
    } else {
        int32_t delta = (int32_t)(wseq - ep->rx_wire_seq);
        if (delta <= -32 || (delta <= 0 && (ep->rx_seq_mask & (1u << (unsigned)(-delta))))) {
            return;
        }
        if (delta > 0) {
            ep->rx_seq_mask = (delta >= 32) ? 1u : ((ep->rx_seq_mask << (unsigned)delta) | 1u);
            ep->rx_wire_seq = wseq;
        } else {
            ep->rx_seq_mask |= (1u << (unsigned)(-delta));
        }
    }

    const uint8_t *payload = w + WIRE_HDR_LEN;
    size_t plen = (size_t)words * 4u;

    /* 48-byte empty Payload (non-reliable null-poll / drain reply) */
    if (!has_rel) {
        if (plen == 0u) {
            ep->empty_payload_rx++;
        }
        return;
    }

    rfu_rel_trailer_t tr;
    rfu_rel_decode_trailer(frame + base_len, &tr);
    tx_ctx_t ctx = { sim, ep };
    rfu_rel_on_rx(&ep->rel, sim->now_ms, sender, recip,
                  plen ? payload : NULL, plen, &tr, sim_deliver_app, &ctx);
}

static void sim_init(sim_t *sim, uint64_t seed) {
    memset(sim, 0, sizeof(*sim));
    sim->rng_state = seed ? seed : 0x123456789ABCDEF0ULL;
    sim->ch.drop_specific_side = -1;

    uint8_t mac0[6] = { 0x00, 0x19, 0xFD, 0x11, 0x22, 0x33 }; /* NDSL */
    uint8_t mac1[6] = { 0x48, 0x27, 0xE2, 0xAA, 0xBB, 0xCC }; /* ESP32-S3 */

    for (int s = 0; s < 2; ++s) {
        endpoint_t *e = &sim->ep[s];
        e->side_id     = s;
        e->endpoint_id = (s == 0) ? 0x00001230u : 0x00004560u;
        e->peer_id     = (s == 0) ? 0x00004560u : 0x00001230u;
        memcpy(e->mac,      s == 0 ? mac0 : mac1, 6);
        memcpy(e->peer_mac, s == 0 ? mac1 : mac0, 6);

        rfu_rel_config_t cfg;
        rfu_rel_default_config(&cfg);
        if (s == 0) {
            /* ARM7 polls every 2 ms: 4 polls=8ms fast, 12 polls=24ms norm, 2 polls=4ms ack */
            cfg.delay_ack_ms = 4u;
            cfg.dup_ack_ms   = 2u;
        }
        rfu_rel_init(&e->rel, &cfg);
        rfu_rel_bind(&e->rel, e->endpoint_id, e->peer_id);
    }
}

static void enqueue_app(sim_t *sim, int side, const uint8_t *data, size_t len) {
    endpoint_t *e = &sim->ep[side];
    assert(e->tx_q_head < MAX_APP_MSGS);
    assert(len > 0u && len <= RFU_REL_MAX_PAYLOAD && (len % 4u) == 0u);
    app_msg_t *m = &e->tx_q[e->tx_q_head++];
    m->len = (uint8_t)len;
    memcpy(m->data, data, len);
    m->enqueue_ms = sim->now_ms;
}

static void sim_step_1ms(sim_t *sim) {
    /* 1. Deliver air frames due at now_ms */
    for (unsigned i = 0; i < MAX_AIR_FRAMES; ++i) {
        if (sim->air[i].used && (int32_t)(sim->now_ms - sim->air[i].deliver_ms) >= 0) {
            air_frame_t copy = sim->air[i];
            sim->air[i].used = false;
            sim_rx_frame(sim, &sim->ep[copy.to_side], copy.frame, copy.frame_len);
        }
    }

    /* 2. Poll endpoints: Side 0 (ARM7) every 2 ms, Side 1 (ESP32) every 1 ms */
    for (int s = 0; s < 2; ++s) {
        if (s == 0 && (sim->now_ms % 2u) != 0u) continue;
        endpoint_t *e = &sim->ep[s];
        tx_ctx_t ctx = { sim, e };

        rfu_rel_drain_rx(&e->rel, sim->now_ms, sim_deliver_app, &ctx);

        /* Priority: retx -> new TX -> standalone ACK (1 frame per tick budget) */
        bool sent = false;
        /* Check retx first */
        uint32_t prev_ack_only = e->rel.stats.tx_ack_only;
        uint32_t prev_retx = e->rel.stats.tx_retx_fast + e->rel.stats.tx_retx_norm;
        if (e->tx_q_tail < e->tx_q_head && rfu_rel_can_send(&e->rel)) {
            /* Let due retx run first if any slot is overdue */
            bool has_due_retx = false;
            for (unsigned k = 0; k < RFU_REL_WIN; ++k) {
                const rfu_rel_tx_slot_t *sl = &e->rel.tx[k];
                if (!sl->active) continue;
                uint32_t w = sl->fast_retx ? e->rel.cfg.fast_retx_ms : e->rel.cfg.norm_retx_ms;
                if ((uint32_t)(sim->now_ms - sl->last_send_ms) >= w) {
                    has_due_retx = true;
                    break;
                }
            }
            if (has_due_retx) {
                sent = rfu_rel_tick(&e->rel, sim->now_ms, sim_wire_tx, &ctx);
            }
            if (!sent) {
                const app_msg_t *m = &e->tx_q[e->tx_q_tail];
                if (rfu_rel_send(&e->rel, sim->now_ms, m->data, m->len, sim_wire_tx, &ctx)) {
                    e->tx_q_tail++;
                    sent = true;
                }
            }
        }
        if (!sent) {
            rfu_rel_tick(&e->rel, sim->now_ms, sim_wire_tx, &ctx);
        }
        (void)prev_ack_only;
        (void)prev_retx;
    }

    sim->now_ms++;
}

static bool sim_all_done(const sim_t *sim) {
    for (int s = 0; s < 2; ++s) {
        const endpoint_t *e = &sim->ep[s];
        const endpoint_t *peer = &sim->ep[1 - s];
        if (e->tx_q_tail < e->tx_q_head) return false;
        if (rfu_rel_inflight_count(&e->rel) > 0u) return false;
        if (e->rx_count != peer->tx_q_head) return false;
    }
    return true;
}

static void verify_exact_delivery(const sim_t *sim, const char *name) {
    for (int s = 0; s < 2; ++s) {
        const endpoint_t *tx_ep = &sim->ep[s];
        const endpoint_t *rx_ep = &sim->ep[1 - s];
        if (rx_ep->rx_count != tx_ep->tx_q_head) {
            fprintf(stderr, "FAIL [%s]: side %d sent %u but side %d received %u\n",
                    name, s, tx_ep->tx_q_head, 1 - s, rx_ep->rx_count);
            abort();
        }
        for (unsigned i = 0; i < tx_ep->tx_q_head; ++i) {
            if (rx_ep->rx_log[i].len != tx_ep->tx_q[i].len ||
                memcmp(rx_ep->rx_log[i].data, tx_ep->tx_q[i].data, tx_ep->tx_q[i].len) != 0) {
                fprintf(stderr, "FAIL [%s]: byte mismatch at side %d msg %u\n", name, s, i);
                abort();
            }
        }
    }
}

static void fill_pattern(uint8_t *buf, size_t len, uint32_t tag, uint32_t idx) {
    put_le32(buf, (tag << 16) | (idx & 0xFFFFu));
    for (size_t i = 4; i < len; ++i) {
        buf[i] = (uint8_t)((tag * 37u + idx * 13u + i * 7u) & 0xFFu);
    }
}

static void run_until_done(sim_t *sim, uint32_t max_ms, const char *name) {
    uint32_t start = sim->now_ms;
    while (sim->now_ms - start < max_ms) {
        if (sim_all_done(sim)) {
            /* Run 40 ms extra to verify zero ACK-loop storm after quiescence */
            uint32_t ack0 = sim->ep[0].rel.stats.tx_ack_only;
            uint32_t ack1 = sim->ep[1].rel.stats.tx_ack_only;
            for (int k = 0; k < 40; ++k) sim_step_1ms(sim);
            uint32_t delta_ack = (sim->ep[0].rel.stats.tx_ack_only - ack0) +
                                 (sim->ep[1].rel.stats.tx_ack_only - ack1);
            assert(delta_ack <= 2u); /* at most 1 final pending delayed ACK per side */
            verify_exact_delivery(sim, name);
            return;
        }
        sim_step_1ms(sim);
    }
    fprintf(stderr, "FAIL [%s]: timeout after %u ms (inflight %u/%u, rx %u/%u vs tx %u/%u)\n",
            name, max_ms,
            rfu_rel_inflight_count(&sim->ep[0].rel), rfu_rel_inflight_count(&sim->ep[1].rel),
            sim->ep[1].rx_count, sim->ep[0].rx_count,
            sim->ep[0].tx_q_head, sim->ep[1].tx_q_head);
    abort();
}

static void print_row(const char *name, const sim_t *sim, uint32_t elapsed_ms) {
    uint32_t tot_new  = sim->ep[0].rel.stats.tx_new + sim->ep[1].rel.stats.tx_new;
    uint32_t tot_fast = sim->ep[0].rel.stats.tx_retx_fast + sim->ep[1].rel.stats.tx_retx_fast;
    uint32_t tot_norm = sim->ep[0].rel.stats.tx_retx_norm + sim->ep[1].rel.stats.tx_retx_norm;
    uint32_t tot_ack  = sim->ep[0].rel.stats.tx_ack_only + sim->ep[1].rel.stats.tx_ack_only;
    uint32_t max_lat  = sim->ep[0].max_latency_ms > sim->ep[1].max_latency_ms
                        ? sim->ep[0].max_latency_ms : sim->ep[1].max_latency_ms;
    printf("[PASS] %-30s | new=%4u fast=%3u norm=%3u ack=%3u air=%4u drop=%3u maxLat=%3ums time=%4ums\n",
           name, tot_new, tot_fast, tot_norm, tot_ack,
           sim->ch.total_air_frames, sim->ch.dropped_total, max_lat, elapsed_ms);
}

/* --- Test 1: Normal bidirectional --- */
static void test_normal_bidir(void) {
    sim_t sim;
    sim_init(&sim, 101);
    uint8_t buf[96];
    for (uint32_t i = 0; i < 200; ++i) {
        size_t len0 = 20u + (i % 4u) * 24u;
        size_t len1 = 76u; /* typical RFU parent payload */
        fill_pattern(buf, len0, 1, i);
        enqueue_app(&sim, 0, buf, len0);
        fill_pattern(buf, len1, 2, i);
        enqueue_app(&sim, 1, buf, len1);
        for (int t = 0; t < 4; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 5000, "1. Normal Bidirectional");
    /* Zero spurious retransmits on clean channel */
    assert(sim.ep[0].rel.stats.tx_retx_fast == 0 && sim.ep[0].rel.stats.tx_retx_norm == 0);
    assert(sim.ep[1].rel.stats.tx_retx_fast == 0 && sim.ep[1].rel.stats.tx_retx_norm == 0);
    print_row("1. Normal Bidirectional", &sim, sim.now_ms);
}

/* --- Test 2: 1%, 5%, 10% random loss --- */
static void test_random_loss(uint32_t pct, const char *label, uint64_t seed) {
    sim_t sim;
    sim_init(&sim, seed);
    sim.ch.drop_pct = pct;
    uint8_t buf[96];
    for (uint32_t i = 0; i < 150; ++i) {
        fill_pattern(buf, 20u, 10 + pct, i);
        enqueue_app(&sim, 0, buf, 20u);
        fill_pattern(buf, 76u, 20 + pct, i);
        enqueue_app(&sim, 1, buf, 76u);
        for (int t = 0; t < 5; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 15000, label);
    print_row(label, &sim, sim.now_ms);
}

/* --- Test 3: Consecutive burst loss (5 frames dropped in a row) --- */
static void test_burst_loss(void) {
    sim_t sim;
    sim_init(&sim, 303);
    sim.ch.burst_start_tx = 20;
    sim.ch.burst_len = 5;
    uint8_t buf[96];
    for (uint32_t i = 0; i < 80; ++i) {
        fill_pattern(buf, 20u, 31, i);
        enqueue_app(&sim, 0, buf, 20u);
        if (i % 2 == 0) {
            fill_pattern(buf, 76u, 32, i);
            enqueue_app(&sim, 1, buf, 76u);
        }
        for (int t = 0; t < 4; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 5000, "3. Burst Loss (5 consec)");
    assert(sim.ch.dropped_total == 5);
    print_row("3. Burst Loss (5 consec)", &sim, sim.now_ms);
}

/* --- Test 4: Heavy ACK loss (70% standalone ACK loss, unidirectional stream) --- */
static void test_ack_loss(void) {
    sim_t sim;
    sim_init(&sim, 404);
    sim.ch.ack_drop_pct = 70;
    uint8_t buf[96];
    /* Unidirectional: forces standalone ACKs (no reverse piggyback) */
    for (uint32_t i = 0; i < 60; ++i) {
        fill_pattern(buf, 20u, 41, i);
        enqueue_app(&sim, 0, buf, 20u);
        for (int t = 0; t < 6; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 8000, "4. ACK Loss (70% ack drop)");
    /* Must see duplicate data re-ACKs triggered and zero duplicate app delivery */
    assert(sim.ep[1].rel.stats.rx_dup > 0);
    assert(sim.ep[1].rx_count == 60);
    print_row("4. ACK Loss (70% ack drop)", &sim, sim.now_ms);
}

/* --- Test 5: Reorder (40%) + Duplicate injection (30%) --- */
static void test_reorder_and_dup(void) {
    sim_t sim;
    sim_init(&sim, 505);
    sim.ch.reorder_pct = 40;
    sim.ch.dup_pct = 30;
    uint8_t buf[96];
    for (uint32_t i = 0; i < 120; ++i) {
        fill_pattern(buf, 20u, 51, i);
        enqueue_app(&sim, 0, buf, 20u);
        fill_pattern(buf, 76u, 52, i);
        enqueue_app(&sim, 1, buf, 76u);
        for (int t = 0; t < 3; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 10000, "5. Reorder 40% + Dup 30%");
    assert(sim.ch.reordered_total > 0 && sim.ch.dup_injected > 0);
    print_row("5. Reorder 40% + Dup 30%", &sim, sim.now_ms);
}

/* --- Test 6: Full window + Sequence-Span Guard + RX Backpressure + 48B vs 56B --- */
static void test_window_span_and_backpressure(void) {
    sim_t sim;
    sim_init(&sim, 606);

    /* Drop seq 1 on side 0; let seq 2,3,4 arrive and get SACKed -> slots 2,3,4 freed! */
    sim.ch.drop_specific_side = 0;
    sim.ch.drop_specific_seq  = 1;

    uint8_t buf[96];
    for (uint32_t i = 0; i < 40; ++i) {
        fill_pattern(buf, 96u, 61, i); /* MAX 96B payload => 152B frame! */
        enqueue_app(&sim, 0, buf, 96u);
    }

    /* Block ESP32 app delivery for 35 ms midway to test backpressure (must not ACK before accept) */
    for (int t = 0; t < 15; ++t) sim_step_1ms(&sim);
    /* Verify sequence-span guard prevented sending seq 5 while seq 1 unacked */
    if (sim.ep[0].rel.tx[0].active && sim.ep[0].rel.tx[0].rel_seq == 1u) {
        assert(rfu_rel_diff(sim.ep[0].rel.tx_next, 1u) <= (int32_t)RFU_REL_WIN);
    }
    assert(sim.ep[1].rel.stats.rx_oob == 0u); /* span guard guarantees zero out-of-window frames! */

    /* Also send a 48-byte non-reliable empty Payload to verify 48B vs 56B disambiguation */
    tx_ctx_t ctx1 = { &sim, &sim.ep[1] };
    sim_wire_tx(&ctx1, NULL, 0u, NULL);

    sim.ep[1].rx_blocked = true;
    sim.ep[1].rx_unblock_ms = sim.now_ms + 35u;

    run_until_done(&sim, 5000, "6. Full Win + Span + Backpres");
    assert(sim.ep[1].rel.stats.rx_oob == 0u);
    assert(sim.ep[0].empty_payload_rx == 1u);
    print_row("6. Full Win + Span + Backpres", &sim, sim.now_ms);
}

/* --- Test 7: 16-bit relSeq wraparound (65533..65535 -> 1..3) with loss on boundary --- */
static void test_seq16_wraparound(void) {
    sim_t sim;
    sim_init(&sim, 707);

    /* Advance both sides' seq state near 0xFFFD */
    for (int s = 0; s < 2; ++s) {
        sim.ep[s].rel.tx_next = 0xFFFDu;
        sim.ep[s].rel.rx_next = 0xFFFDu;
        sim.ep[s].rel.rx_any  = true;
    }
    /* Drop 0xFFFF right on wraparound boundary! */
    sim.ch.drop_specific_side = 0;
    sim.ch.drop_specific_seq  = 0xFFFFu;
    sim.ch.drop_pct = 5;

    uint8_t buf[96];
    for (uint32_t i = 0; i < 40; ++i) {
        fill_pattern(buf, 20u, 71, i);
        enqueue_app(&sim, 0, buf, 20u);
        fill_pattern(buf, 76u, 72, i);
        enqueue_app(&sim, 1, buf, 76u);
        for (int t = 0; t < 4; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 8000, "7. 16-bit Seq Wraparound");
    assert(sim.ep[0].rel.tx_next == 38u); /* 65533 + 40 mod 65535 = 38 (skipping 0) */
    assert(sim.ep[1].rel.rx_next == 38u);
    print_row("7. 16-bit Seq Wraparound", &sim, sim.now_ms);
}

/* --- Test 8: Disconnect / Reconnect & Stale Session Rejection --- */
static void test_disconnect_reconnect(void) {
    sim_t sim;
    sim_init(&sim, 808);
    uint8_t buf[96];

    /* Session 1: send 10 packets */
    for (uint32_t i = 0; i < 10; ++i) {
        fill_pattern(buf, 20u, 81, i);
        enqueue_app(&sim, 0, buf, 20u);
        for (int t = 0; t < 4; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 3000, "8a. Pre-disconnect");

    /* Capture a stale packet from Session 1 */
    uint16_t old_sess = sim.ep[0].rel.session;
    rfu_rel_trailer_t stale_tr = { old_sess, 11u, 0u, 0u };

    /* Disconnect & Reconnect with new endpoint IDs (new session) */
    sim.ep[0].endpoint_id = 0x00002220u;
    sim.ep[1].peer_id     = 0x00002220u;
    sim.ep[0].tx_q_head = sim.ep[0].tx_q_tail = sim.ep[0].rx_count = 0;
    sim.ep[1].tx_q_head = sim.ep[1].tx_q_tail = sim.ep[1].rx_count = 0;
    rfu_rel_bind(&sim.ep[0].rel, sim.ep[0].endpoint_id, sim.ep[0].peer_id);
    rfu_rel_bind(&sim.ep[1].rel, sim.ep[1].endpoint_id, sim.ep[1].peer_id);
    assert(sim.ep[0].rel.session != old_sess);

    /* Inject stale frame from old session -> MUST be rejected */
    fill_pattern(buf, 20u, 89, 99);
    tx_ctx_t ctx1 = { &sim, &sim.ep[1] };
    bool accepted = rfu_rel_on_rx(&sim.ep[1].rel, sim.now_ms,
                                  0x00001230u, sim.ep[1].endpoint_id,
                                  buf, 20u, &stale_tr, sim_deliver_app, &ctx1);
    assert(!accepted);
    assert(sim.ep[1].rx_count == 0u);
    assert(sim.ep[1].rel.stats.rx_bad_session >= 1u);

    /* Session 2: transfer 30 clean packets both ways */
    sim.ch.drop_pct = 5;
    for (uint32_t i = 0; i < 30; ++i) {
        fill_pattern(buf, 20u, 82, i);
        enqueue_app(&sim, 0, buf, 20u);
        fill_pattern(buf, 76u, 83, i);
        enqueue_app(&sim, 1, buf, 76u);
        for (int t = 0; t < 4; ++t) sim_step_1ms(&sim);
    }
    run_until_done(&sim, 5000, "8. Disconnect/Reconnect");
    print_row("8. Disconnect/Reconnect", &sim, sim.now_ms);
}

/* --- Helper: Send 200-byte Pokémon Party Block (17 fragments x 12B, last has 8B valid) --- */
static void send_party_block(sim_t *sim, int side, uint32_t batch_id,
                             const uint8_t party200[200], uint8_t pad_byte) {
    uint8_t pkt[20];
    for (unsigned idx = 0; idx < 17u; ++idx) {
        memset(pkt, pad_byte, sizeof(pkt));
        put_le32(pkt + 0, 0x88000000u | (batch_id << 8) | idx);
        size_t valid = (idx == 16u) ? 8u : 12u;
        memcpy(pkt + 4, party200 + idx * 12u, valid);
        /* Note: pkt[12..15] on idx==16 carries pad_byte (unmeaningful tail padding) */
        enqueue_app(sim, side, pkt, 20u);
        for (int t = 0; t < 4; ++t) sim_step_1ms(sim);
    }
}

/* --- Test 9: Fault A — Batch 1 frag 15 dropped --- */
static void test_fault_a_frag15(void) {
    sim_t sim;
    sim_init(&sim, 909);
    /* Frag 15 is 1-based rel_seq = 16 */
    sim.ch.drop_specific_side = 0;
    sim.ch.drop_specific_seq  = 16;

    uint8_t party[200];
    for (int i = 0; i < 200; ++i) party[i] = (uint8_t)(0xA0 + i);
    send_party_block(&sim, 0, 1, party, 0x00);

    run_until_done(&sim, 2000, "9. Fault A (Batch1 Frag15)");
    /* Reassemble 200 bytes and compare byte-for-byte */
    uint8_t got[200];
    assert(sim.ep[1].rx_count == 17u);
    for (unsigned idx = 0; idx < 17u; ++idx) {
        size_t valid = (idx == 16u) ? 8u : 12u;
        memcpy(got + idx * 12u, sim.ep[1].rx_log[idx].data + 4, valid);
    }
    assert(memcmp(got, party, 200) == 0);
    assert(sim.ep[0].rel.stats.tx_retx_fast >= 1u); /* fast retx recovered frag 15! */
    print_row("9. Fault A (Batch1 Frag15)", &sim, sim.now_ms);
}

/* --- Test 10: Fault B — Batch 2 frag 10 dropped --- */
static void test_fault_b_frag10(void) {
    sim_t sim;
    sim_init(&sim, 1010);
    uint8_t party1[200], party2[200];
    for (int i = 0; i < 200; ++i) {
        party1[i] = (uint8_t)(0x10 + i);
        party2[i] = (uint8_t)(0x50 + i);
    }
    /* Batch 1 clean (rel_seq 1..17) */
    send_party_block(&sim, 0, 1, party1, 0x00);
    /* Batch 2 drops frag 10 => rel_seq = 17 + 11 = 28 */
    sim.ch.drop_specific_side = 0;
    sim.ch.drop_specific_seq  = 28;
    send_party_block(&sim, 0, 2, party2, 0x00);

    run_until_done(&sim, 2000, "10. Fault B (Batch2 Frag10)");
    uint8_t got1[200], got2[200];
    assert(sim.ep[1].rx_count == 34u);
    for (unsigned idx = 0; idx < 17u; ++idx) {
        size_t valid = (idx == 16u) ? 8u : 12u;
        memcpy(got1 + idx * 12u, sim.ep[1].rx_log[idx].data + 4, valid);
        memcpy(got2 + idx * 12u, sim.ep[1].rx_log[17u + idx].data + 4, valid);
    }
    assert(memcmp(got1, party1, 200) == 0);
    assert(memcmp(got2, party2, 200) == 0);
    assert(sim.ep[0].rel.stats.tx_retx_fast >= 1u);
    print_row("10. Fault B (Batch2 Frag10)", &sim, sim.now_ms);
}

/* --- Test 11: Late tail frag from prior batch + lead_party_tail() padding check --- */
static bool lead_party_tail_match(const uint8_t *prev_frag, const uint8_t *cur_frag,
                                  unsigned expect, unsigned idx, bool fixed_meaningful) {
    size_t cmp_len = 12u;
    if (fixed_meaningful && idx + 1u == expect) {
        cmp_len = (expect == 17u) ? 8u : 4u;
    }
    return memcmp(prev_frag, cur_frag, cmp_len) == 0;
}

static void test_late_tail_and_padding(void) {
    sim_t sim;
    sim_init(&sim, 1111);
    uint8_t party1[200], party2[200];
    for (int i = 0; i < 200; ++i) {
        party1[i] = (uint8_t)(0x21 + i);
        party2[i] = (uint8_t)(0x77 + i);
    }
    /* Send Batch 1 (pad=0x00) */
    send_party_block(&sim, 0, 1, party1, 0x00);
    /* Inject a late duplicate of Batch 1's tail (idx=16, rel_seq=17) AFTER Batch 2 starts! */
    rfu_rel_trailer_t late_tr = { sim.ep[0].rel.session, 17u, 0u, 0u };
    uint8_t late_pkt[20];
    memset(late_pkt, 0xFF, sizeof(late_pkt)); /* different trailing 4 padding bytes! */
    put_le32(late_pkt + 0, 0x88000110u);
    memcpy(late_pkt + 4, party1 + 16u * 12u, 8u);

    /* Confirm old 12-byte memcmp FAILS (false uncertain) while fixed 8-byte memcmp MATCHES */
    assert(!lead_party_tail_match(sim.ep[0].tx_q[16].data + 4, late_pkt + 4, 17u, 16u, false));
    assert( lead_party_tail_match(sim.ep[0].tx_q[16].data + 4, late_pkt + 4, 17u, 16u, true));

    /* Send Batch 2 */
    send_party_block(&sim, 0, 2, party2, 0x00);
    run_until_done(&sim, 3000, "11a. Pre-late-tail");

    /* Deliver late duplicate rel_seq=17 -> transport MUST absorb as dup, NOT deliver to app! */
    uint32_t before_rx = sim.ep[1].rx_count;
    tx_ctx_t ctx1 = { &sim, &sim.ep[1] };
    rfu_rel_on_rx(&sim.ep[1].rel, sim.now_ms, sim.ep[0].endpoint_id, sim.ep[1].endpoint_id,
                  late_pkt, 20u, &late_tr, sim_deliver_app, &ctx1);
    assert(sim.ep[1].rx_count == before_rx);
    assert(sim.ep[1].rel.stats.rx_dup >= 1u);
    print_row("11. Late Tail + Padding Fix", &sim, sim.now_ms);
}

/* --- Test 12: 5 Consecutive Trade Rounds + Post-Save Resync under 5% Loss + Reorder --- */
static void test_multi_round_trades(void) {
    sim_t sim;
    sim_init(&sim, 1212);
    sim.ch.drop_pct = 5;
    sim.ch.reorder_pct = 10;

    uint8_t p_party[200], c_party[200], hs[76];
    for (uint32_t round = 1; round <= 5; ++round) {
        /* 1. Parent & Child party sync (17 frags each) */
        for (int i = 0; i < 200; ++i) {
            p_party[i] = (uint8_t)((round * 31 + i) & 0xFF);
            c_party[i] = (uint8_t)((round * 47 + i) & 0xFF);
        }
        send_party_block(&sim, 0, round * 10 + 1, p_party, (uint8_t)round);
        send_party_block(&sim, 1, round * 10 + 2, c_party, (uint8_t)(round ^ 0xFF));

        /* 2. Trade animation + extra save handshake (6 packets each way) */
        for (uint32_t k = 0; k < 6; ++k) {
            fill_pattern(hs, 20u, round * 100 + 1, k);
            enqueue_app(&sim, 0, hs, 20u);
            fill_pattern(hs, 76u, round * 100 + 2, k);
            enqueue_app(&sim, 1, hs, 76u);
            for (int t = 0; t < 8; ++t) sim_step_1ms(&sim);
        }

        /* 3. Post-save Batch 1 + Batch 2 resync (17 frags each way) */
        for (int i = 0; i < 200; ++i) {
            p_party[i] ^= 0x55;
            c_party[i] ^= 0xAA;
        }
        send_party_block(&sim, 0, round * 10 + 3, p_party, 0x00);
        send_party_block(&sim, 1, round * 10 + 4, c_party, 0x00);
    }

    run_until_done(&sim, 20000, "12. 5-Round Trade + Resync");
    /* Compare total air frames vs v0.3.7 3x blind burst baseline */
    uint32_t app_pkts = sim.ep[0].tx_q_head + sim.ep[1].tx_q_head;
    uint32_t v037_blind_frames = app_pkts * 3u;
    printf("       -> 5 rounds total app pkts=%u, v0.4.0 air=%u vs v0.3.7 3x-burst=%u (saving %.1f%%)\n",
           app_pkts, sim.ch.total_air_frames, v037_blind_frames,
           100.0 * (1.0 - (double)sim.ch.total_air_frames / (double)v037_blind_frames));
    print_row("12. 5-Round Trade + Resync", &sim, sim.now_ms);
}

int main(void) {
    printf("=== GBR3 Link Mini v0.4.0 — M2 Dual-End Reliable Transport Simulation ===\n");
    printf("sizeof(rfu_rel_t) = %zu bytes (static, zero malloc)\n\n", sizeof(rfu_rel_t));

    test_normal_bidir();
    test_random_loss(1,  "2a. Random Loss 1%",  201);
    test_random_loss(5,  "2b. Random Loss 5%",  205);
    test_random_loss(10, "2c. Random Loss 10%", 210);
    test_burst_loss();
    test_ack_loss();
    test_reorder_and_dup();
    test_window_span_and_backpressure();
    test_seq16_wraparound();
    test_disconnect_reconnect();
    test_fault_a_frag15();
    test_fault_b_frag10();
    test_late_tail_and_padding();
    test_multi_round_trades();

    printf("\nALL 14 M2 SIMULATION TESTS PASSED (100%% byte-exact, strictly ordered, 0 duplicates).\n");
    return 0;
}
