#include "rfu_reliable.h"
#include <string.h>

static inline void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

void rfu_rel_encode_trailer(const rfu_rel_trailer_t *tr, uint8_t out[RFU_REL_TRAILER_LEN]) {
    put_le16(out + 0, tr->session);
    put_le16(out + 2, tr->rel_seq);
    put_le16(out + 4, tr->rel_ack);
    put_le16(out + 6, tr->rel_mask);
}

void rfu_rel_decode_trailer(const uint8_t in[RFU_REL_TRAILER_LEN], rfu_rel_trailer_t *tr) {
    tr->session  = get_le16(in + 0);
    tr->rel_seq  = get_le16(in + 2);
    tr->rel_ack  = get_le16(in + 4);
    tr->rel_mask = get_le16(in + 6);
}

void rfu_rel_default_config(rfu_rel_config_t *cfg) {
    cfg->fast_retx_ms   = RFU_REL_DEF_FAST_RETX_MS;
    cfg->norm_retx_ms   = RFU_REL_DEF_NORM_RETX_MS;
    cfg->slow_after_ms  = RFU_REL_DEF_SLOW_AFTER_MS;
    cfg->slow_retx_ms   = RFU_REL_DEF_SLOW_RETX_MS;
    cfg->stall_after_ms = RFU_REL_DEF_STALL_AFTER_MS;
    cfg->stall_retx_ms  = RFU_REL_DEF_STALL_RETX_MS;
    cfg->delay_ack_ms   = RFU_REL_DEF_DELAY_ACK_MS;
    cfg->dup_ack_ms     = RFU_REL_DEF_DUP_ACK_MS;
}

void rfu_rel_init(rfu_rel_t *r, const rfu_rel_config_t *cfg) {
    memset(r, 0, sizeof(*r));
    if (cfg) {
        r->cfg = *cfg;
    } else {
        rfu_rel_default_config(&r->cfg);
    }
    r->tx_next = 1u;
    r->rx_next = 1u;
}

void rfu_rel_reset(rfu_rel_t *r) {
    rfu_rel_config_t saved_cfg = r->cfg;
    rfu_rel_stats_t saved_stats = r->stats;
    memset(r, 0, sizeof(*r));
    r->cfg = saved_cfg;
    r->stats = saved_stats;
    r->tx_next = 1u;
    r->rx_next = 1u;
}

void rfu_rel_bind(rfu_rel_t *r, uint32_t my_id, uint32_t peer_id) {
    rfu_rel_reset(r);
    r->bound   = true;
    r->my_id   = my_id;
    r->peer_id = peer_id;
    r->session = rfu_rel_make_session(my_id, peer_id);
}

static rfu_rel_rx_slot_t *find_rx_slot(rfu_rel_t *r, uint16_t seq) {
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        if (r->rx[i].valid && r->rx[i].rel_seq == seq) {
            return &r->rx[i];
        }
    }
    return NULL;
}

static const rfu_rel_rx_slot_t *find_rx_slot_const(const rfu_rel_t *r, uint16_t seq) {
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        if (r->rx[i].valid && r->rx[i].rel_seq == seq) {
            return &r->rx[i];
        }
    }
    return NULL;
}

unsigned rfu_rel_inflight_count(const rfu_rel_t *r) {
    unsigned n = 0;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        if (r->tx[i].active) ++n;
    }
    return n;
}

bool rfu_rel_can_send(const rfu_rel_t *r) {
    if (!r->bound || r->session == 0u) return false;
    bool has_free = false;
    bool has_oldest = false;
    uint16_t oldest = 0;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        if (!r->tx[i].active) {
            has_free = true;
        } else if (!has_oldest || rfu_rel_diff(r->tx[i].rel_seq, oldest) < 0) {
            oldest = r->tx[i].rel_seq;
            has_oldest = true;
        }
    }
    if (!has_free) return false;
    if (has_oldest && rfu_rel_diff(r->tx_next, oldest) >= (int32_t)RFU_REL_WIN) {
        return false;
    }
    return true;
}

uint16_t rfu_rel_build_ack(const rfu_rel_t *r, uint16_t *out_mask) {
    const uint16_t ack = r->rx_any ? rfu_rel_dec(r->rx_next) : 0u;
    uint16_t mask = 0u;
    uint16_t probe = r->rx_next;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        probe = rfu_rel_inc(probe);
        if (find_rx_slot_const(r, probe)) {
            mask |= (uint16_t)(1u << i);
        }
    }
    if (out_mask) *out_mask = mask;
    return ack;
}

static void schedule_ack(rfu_rel_t *r, uint32_t due_ms) {
    if (!r->ack_dirty || (int32_t)(due_ms - r->ack_due_ms) < 0) {
        r->ack_due_ms = due_ms;
    }
    r->ack_dirty = true;
}

static void process_ack(rfu_rel_t *r, const rfu_rel_trailer_t *tr) {
    if (tr->rel_ack == 0u && tr->rel_mask == 0u) return;

    uint16_t highest_acked = tr->rel_ack;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        rfu_rel_tx_slot_t *s = &r->tx[i];
        if (!s->active) continue;

        if (tr->rel_ack != 0u) {
            const int32_t d = rfu_rel_diff(s->rel_seq, tr->rel_ack);
            if (d <= 0) {
                s->active = false;
                s->fast_retx = false;
                continue;
            }
            if (d >= 2 && d <= (int32_t)RFU_REL_WIN + 1 &&
                (tr->rel_mask & (1u << (unsigned)(d - 2)))) {
                s->active = false;
                s->fast_retx = false;
                if (highest_acked == 0u || rfu_rel_diff(s->rel_seq, highest_acked) > 0) {
                    highest_acked = s->rel_seq;
                }
                continue;
            }
        } else {
            if (s->rel_seq >= 2u && s->rel_seq < 2u + RFU_REL_WIN &&
                (tr->rel_mask & (1u << (unsigned)(s->rel_seq - 2u)))) {
                s->active = false;
                s->fast_retx = false;
                if (highest_acked == 0u || rfu_rel_diff(s->rel_seq, highest_acked) > 0) {
                    highest_acked = s->rel_seq;
                }
            }
        }
    }

    if (highest_acked != 0u) {
        for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
            rfu_rel_tx_slot_t *s = &r->tx[i];
            if (s->active && rfu_rel_diff(s->rel_seq, highest_acked) < 0) {
                s->fast_retx = true;
            }
        }
    }
}

static bool send_wire(rfu_rel_t *r,
                      const uint8_t *payload,
                      size_t len,
                      uint16_t rel_seq,
                      rfu_rel_tx_fn tx_fn,
                      void *tx_ctx) {
    rfu_rel_trailer_t tr;
    tr.session = r->session;
    tr.rel_seq = rel_seq;
    tr.rel_ack = rfu_rel_build_ack(r, &tr.rel_mask);
    if (!tx_fn(tx_ctx, payload, len, &tr)) {
        return false;
    }
    r->ack_dirty = false;
    return true;
}

bool rfu_rel_send(rfu_rel_t *r,
                  uint32_t now_ms,
                  const uint8_t *payload,
                  size_t len,
                  rfu_rel_tx_fn tx_fn,
                  void *tx_ctx) {
    if (!payload || len == 0u || len > RFU_REL_MAX_PAYLOAD) return false;
    if (!rfu_rel_can_send(r)) return false;

    int free_idx = -1;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        if (!r->tx[i].active) {
            free_idx = (int)i;
            break;
        }
    }
    if (free_idx < 0) return false;

    const uint16_t rseq = r->tx_next;
    if (!send_wire(r, payload, len, rseq, tx_fn, tx_ctx)) {
        return false;
    }

    rfu_rel_tx_slot_t *slot = &r->tx[free_idx];
    slot->active        = true;
    slot->fast_retx     = false;
    slot->rel_seq       = rseq;
    slot->first_send_ms = now_ms;
    slot->last_send_ms  = now_ms;
    slot->len           = (uint8_t)len;
    memcpy(slot->payload, payload, len);

    r->tx_next = rfu_rel_inc(rseq);
    r->stats.tx_new++;
    return true;
}

unsigned rfu_rel_drain_rx(rfu_rel_t *r,
                          uint32_t now_ms,
                          rfu_rel_deliver_fn deliver_fn,
                          void *deliver_ctx) {
    unsigned delivered = 0;
    for (unsigned step = 0; step < RFU_REL_WIN; ++step) {
        rfu_rel_rx_slot_t *s = find_rx_slot(r, r->rx_next);
        if (!s) break;
        if (!deliver_fn(deliver_ctx, s->payload, s->len)) {
            r->stats.rx_backpressure++;
            break;
        }
        s->valid = false;
        r->rx_any = true;
        r->rx_next = rfu_rel_inc(r->rx_next);
        r->stats.rx_delivered++;
        delivered++;
    }
    if (delivered > 0u) {
        schedule_ack(r, now_ms + r->cfg.delay_ack_ms);
    }
    return delivered;
}

bool rfu_rel_on_rx(rfu_rel_t *r,
                   uint32_t now_ms,
                   uint32_t sender_id,
                   uint32_t recipient_id,
                   const uint8_t *payload,
                   size_t len,
                   const rfu_rel_trailer_t *tr,
                   rfu_rel_deliver_fn deliver_fn,
                   void *deliver_ctx) {
    if (!r->bound || r->session == 0u || !tr) {
        r->stats.rx_bad_session++;
        return false;
    }
    const uint16_t expected_sess = rfu_rel_make_session(sender_id, recipient_id);
    if (tr->session != expected_sess || tr->session != r->session ||
        sender_id != r->peer_id || recipient_id != r->my_id) {
        r->stats.rx_bad_session++;
        return false;
    }

    process_ack(r, tr);

    if (tr->rel_seq == 0u) {
        r->stats.rx_ack_only++;
        return true;
    }

    if (!payload || len == 0u || len > RFU_REL_MAX_PAYLOAD) {
        return false;
    }

    r->stats.rx_data++;
    const int32_t d = rfu_rel_diff(tr->rel_seq, r->rx_next);
    if (d < 0) {
        r->stats.rx_dup++;
        schedule_ack(r, now_ms + r->cfg.dup_ack_ms);
        return true;
    }

    if (d == 0) {
        if (!deliver_fn(deliver_ctx, payload, len)) {
            r->stats.rx_backpressure++;
            return true;
        }
        r->rx_any = true;
        r->rx_next = rfu_rel_inc(r->rx_next);
        r->stats.rx_delivered++;
        rfu_rel_drain_rx(r, now_ms, deliver_fn, deliver_ctx);
        schedule_ack(r, now_ms + r->cfg.delay_ack_ms);
        return true;
    }

    if (d < (int32_t)RFU_REL_WIN) {
        r->stats.rx_ooo++;
        if (!find_rx_slot(r, tr->rel_seq)) {
            for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
                if (!r->rx[i].valid) {
                    r->rx[i].valid   = true;
                    r->rx[i].rel_seq = tr->rel_seq;
                    r->rx[i].len     = (uint8_t)len;
                    memcpy(r->rx[i].payload, payload, len);
                    break;
                }
            }
        }
        schedule_ack(r, now_ms);
        return true;
    }

    r->stats.rx_oob++;
    schedule_ack(r, now_ms);
    return true;
}

bool rfu_rel_tick(rfu_rel_t *r,
                  uint32_t now_ms,
                  rfu_rel_tx_fn tx_fn,
                  void *tx_ctx) {
    if (!r->bound || r->session == 0u) return false;

    int pick = -1;
    bool pick_fast = false;
    for (unsigned i = 0; i < RFU_REL_WIN; ++i) {
        const rfu_rel_tx_slot_t *s = &r->tx[i];
        if (!s->active) continue;

        uint32_t wait_ms;
        if (s->fast_retx) {
            wait_ms = r->cfg.fast_retx_ms;
        } else {
            const uint32_t age_ms = now_ms - s->first_send_ms;
            if (age_ms >= r->cfg.stall_after_ms) {
                wait_ms = r->cfg.stall_retx_ms;
            } else if (age_ms >= r->cfg.slow_after_ms) {
                wait_ms = r->cfg.slow_retx_ms;
            } else {
                wait_ms = r->cfg.norm_retx_ms;
            }
        }

        if ((uint32_t)(now_ms - s->last_send_ms) >= wait_ms) {
            if (pick < 0 || rfu_rel_diff(s->rel_seq, r->tx[pick].rel_seq) < 0) {
                pick = (int)i;
                pick_fast = s->fast_retx;
            }
        }
    }

    if (pick >= 0) {
        rfu_rel_tx_slot_t *s = &r->tx[pick];
        if (send_wire(r, s->payload, s->len, s->rel_seq, tx_fn, tx_ctx)) {
            s->last_send_ms = now_ms;
            s->fast_retx = false;
            if (pick_fast) r->stats.tx_retx_fast++;
            else           r->stats.tx_retx_norm++;
            return true;
        }
        return false;
    }

    if (r->ack_dirty && (int32_t)(now_ms - r->ack_due_ms) >= 0) {
        if (send_wire(r, NULL, 0u, 0u, tx_fn, tx_ctx)) {
            r->stats.tx_ack_only++;
            return true;
        }
    }

    return false;
}
