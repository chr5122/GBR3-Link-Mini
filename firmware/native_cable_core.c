#include "native_cable_core.h"
#include <string.h>

enum { MT_ADV = 1u, MT_JOIN = 2u, MT_JOINED = 3u, MT_PAYLOAD = 4u, MT_LEAVE = 5u };
enum {
    RFU1_BROADCAST   = 0u,
    RFU1_REQUEST     = 1u,
    RFU1_CONNECT_ACK = 2u,
    RFU1_REFUSE      = 3u,
    RFU1_DISCONNECT  = 4u,
    RFU1_HOST_SEND   = 5u,
    RFU1_CLIENT_SEND = 6u
};

static const uint8_t kBssid[6] = {2, 0x47, 0x52, 0x52, 0x46, 0x55};
static const uint8_t kAll[6]   = {255, 255, 255, 255, 255, 255};

static inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[3] | ((uint32_t)p[2] << 8) |
           ((uint32_t)p[1] << 16) | ((uint32_t)p[0] << 24);
}

static inline void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

void ncable_tune_sta_mac(uint8_t mac[6]) {
    if (!mac) return;
    mac[0] = (uint8_t)((mac[0] & 0xfcu) | 2u);
    for (uint32_t tries = 0; tries < 65536u; ++tries) {
        if (nr_endpoint(mac) == 0xFFF0u) return;
        if (++mac[5] == 0u) ++mac[4];
    }
    /* Fallback: vary byte 3 if 65536 combinations in bytes 4..5 missed 0xFFF0. */
    for (uint32_t b3 = 0; b3 < 256u; ++b3) {
        mac[3] = (uint8_t)(mac[3] + 1u);
        for (uint32_t tries = 0; tries < 65536u; ++tries) {
            if (nr_endpoint(mac) == 0xFFF0u) return;
            if (++mac[5] == 0u) ++mac[4];
        }
    }
}

/* ---- Queue Helpers -------------------------------------------------------- */

static void push_ds_frame(struct ncable_link *s, const uint8_t dst_mac[6],
                          uint32_t dest_id, uint32_t type,
                          const uint32_t *words, unsigned nwords) {
    size_t len = 48u + (size_t)nwords * 4u;
    if (len > NCABLE_DS_FRAME_MAX || s->ds_q_head - s->ds_q_tail >= NCABLE_DS_Q_CAP) {
        s->ds_q_drops++;
        return;
    }
    struct ncable_ds_pkt *pkt = &s->ds_q[s->ds_q_head % NCABLE_DS_Q_CAP];
    pkt->len = (uint8_t)len;
    uint8_t *d = pkt->data;
    memset(d, 0, len);
    d[0] = 8u;
    memcpy(d + 4, dst_mac, 6);
    memcpy(d + 10, s->local, 6);
    memcpy(d + 16, kBssid, 6);
    memcpy(d + 24, "GFR1", 4);
    if (++s->txseq == 0u) ++s->txseq;
    wr_le32(d + 28, s->txseq);
    wr_le32(d + 32, type);
    wr_le32(d + 36, s->bridge_id);
    wr_le32(d + 40, dest_id);
    wr_le32(d + 44, nwords);
    for (unsigned i = 0; i < nwords; ++i) wr_le32(d + 48 + i * 4u, words[i]);
    s->ds_q_head++;
}

static void push_rfu(struct ncable_link *s, uint32_t type, uint32_t header,
                     const uint8_t *payload, size_t payload_len) {
    size_t total = (type == RFU1_CLIENT_SEND) ? RFU_MAX : 16u;
    if (s->rfu_q_head - s->rfu_q_tail >= NCABLE_RFU_Q_CAP) {
        s->rfu_q_drops++;
        return;
    }
    struct ncable_rfu_pkt *pkt = &s->rfu_q[s->rfu_q_head % NCABLE_RFU_Q_CAP];
    pkt->len = (uint8_t)total;
    memset(pkt->data, 0, total);
    memcpy(pkt->data, "RFU1", 4);
    wr_be32(pkt->data + 4, type);
    wr_be32(pkt->data + 8, header);
    if (payload && payload_len > 0 && total > 12u) {
        size_t copy = payload_len;
        if (copy > total - 12u) copy = total - 12u;
        memcpy(pkt->data + 12, payload, copy);
    }
    s->rfu_q_head++;
}

/* ---- CableTranslator Callbacks -------------------------------------------- */

static void cb_send_frame(void *ctx, const uint8_t *payload, size_t len) {
    struct ncable_link *s = ctx;
    if (!payload || len == 0 || len > 92u) return;
    uint32_t hdr = (uint32_t)s->child_devid | ((uint32_t)s->client_slot << 16) |
                   ((uint32_t)len << 24);
    push_rfu(s, RFU1_CLIENT_SEND, hdr, payload, len);
}

static void cb_connect_room(void *ctx, uint16_t devid) {
    struct ncable_link *s = ctx;
    s->ct_connects++;
    push_rfu(s, RFU1_REQUEST, (uint32_t)devid, NULL, 0);
}

static void cb_disconnect_room(void *ctx) {
    struct ncable_link *s = ctx;
    s->ct_disconnects++;
    uint32_t hdr = (uint32_t)s->child_devid | ((uint32_t)s->client_slot << 16);
    push_rfu(s, RFU1_DISCONNECT, hdr, NULL, 0);
}

static void cb_on_linked(void *ctx, bool linked) {
    struct ncable_link *s = ctx;
    s->linked_reported = linked;
}

/* ---- Protocol Helpers ----------------------------------------------------- */

static void clear_ds_session(struct ncable_link *s) {
    s->phase = NCABLE_WAIT;
    s->ds_id = 0u;
    memset(s->ds_mac, 0, sizeof(s->ds_mac));
    s->peer_win2 = false;
    s->ds_expected_seq = 1u;
    s->bridge_next_seq = 1u;
    memset(s->ds_rx, 0, sizeof(s->ds_rx));
    memset(s->bridge_ring, 0, sizeof(s->bridge_ring));
}

static void send_rslk_adv(struct ncable_link *s) {
    uint32_t words[2] = { NCABLE_RSLK_MAGIC, 2u };
    push_ds_frame(s, kAll, 0u, MT_ADV, words, 2u);
}

static void send_rsgo(struct ncable_link *s, int64_t now_ms) {
    uint32_t go = NCABLE_RSGO_MAGIC;
    push_ds_frame(s, s->ds_mac, s->ds_id, MT_PAYLOAD, &go, 1u);
    s->last_go_ms = now_ms;
}

static void send_bridge_seq(struct ncable_link *s, uint32_t seq, bool is_reply) {
    const struct ncable_slot *cur = &s->bridge_ring[seq & 31u];
    if (cur->seq != seq) return;
    uint32_t words[9];
    words[0] = seq | ((is_reply && s->peer_win2) ? 0x80000000u : 0u);
    for (unsigned i = 0; i < 4u; ++i) words[1u + i] = cur->w[i];
    unsigned nwords = 5u;
    if (seq > 1u) {
        const struct ncable_slot *prev = &s->bridge_ring[(seq - 1u) & 31u];
        if (prev->seq == seq - 1u) {
            for (unsigned i = 0; i < 4u; ++i) words[5u + i] = prev->w[i];
            nwords = 9u;
        }
    }
    push_ds_frame(s, s->ds_mac, s->ds_id, MT_PAYLOAD, words, nwords);
}

static void unpack_u32x4_to_u16x8(const uint32_t w[4], uint16_t cmd[CT_CMD_WORDS]) {
    for (unsigned i = 0; i < 4u; ++i) {
        cmd[i * 2u]      = (uint16_t)(w[i] & 0xffffu);
        cmd[i * 2u + 1u] = (uint16_t)((w[i] >> 16) & 0xffffu);
    }
}

static void pack_u16x8_to_u32x4(const uint16_t cmd[CT_CMD_WORDS], uint32_t w[4]) {
    for (unsigned i = 0; i < 4u; ++i) {
        w[i] = (uint32_t)cmd[i * 2u] | ((uint32_t)cmd[i * 2u + 1u] << 16);
    }
}

static bool valid_gfr1_header(const uint8_t *p, size_t n) {
    if (!p || n < 48u || n > DS_MAX || p[0] != 8u || (p[1] & ~8u) ||
        (p[22] & 15u) || (p[10] & 1u) || memcmp(p + 16, kBssid, 6) ||
        memcmp(p + 24, "GFR1", 4))
        return false;
    uint32_t words = le32(p + 44);
    if (words > 9u || n != 48u + (size_t)words * 4u) return false;
    if (le32(p + 28) == 0u) return false;
    uint32_t sender = le32(p + 36);
    if (!sender || (sender & ~15u) != nr_endpoint(p + 10)) return false;
    return true;
}

/* ---- Public API ----------------------------------------------------------- */

bool ncable_is_rslk_adv(const uint8_t *p, size_t n) {
    if (!valid_gfr1_header(p, n)) return false;
    return le32(p + 32) == MT_ADV && le32(p + 44) == 2u && le32(p + 48) == NCABLE_RSLK_MAGIC;
}

bool ncable_candidate(const uint8_t *p, size_t n) {
    if (!valid_gfr1_header(p, n)) return false;
    uint32_t type = le32(p + 32), words = le32(p + 44);
    if (type == MT_ADV) return words == 2u && le32(p + 48) == NCABLE_RSLK_MAGIC;
    if (type == MT_JOIN) return words == 0u || words == 1u;
    if (type == MT_PAYLOAD) return words == 5u || words == 9u;
    if (type == MT_LEAVE) return words == 0u;
    return false;
}

bool ncable_start(struct ncable_link *s, const uint8_t mac[6], uint8_t channel,
                  bool bypass_nationally, void (*log_cb)(void *, const char *), void *log_ctx) {
    if (!s || !mac || (mac[0] & 1u) || channel < 1u || channel > 11u) return false;
    memset(s, 0, sizeof(*s));
    memcpy(s->local, mac, 6);
    s->channel = channel;
    /* Use low nibble 0xF so bridge_id = nr_endpoint(mac) | 0xF (0xFFFF when tuned). */
    s->bridge_id = nr_endpoint(mac) | 0xFu;
    clear_ds_session(s);

    ct_callbacks_t cb = {
        .send_frame = cb_send_frame,
        .connect_room = cb_connect_room,
        .disconnect_room = cb_disconnect_room,
        .on_linked = cb_on_linked,
        .log_msg = log_cb,
        .ctx = s,
    };
    (void)log_ctx; /* log_cb receives s or NULL if caller wants direct logging */
    if (!log_cb) cb.log_msg = NULL;
    ct_init(&s->ct, &cb, false, CT_GBR3_PACKET_MS, bypass_nationally);
    return true;
}

bool ncable_from_switch(struct ncable_link *s, const uint8_t *frame, size_t len) {
    if (!s || !frame || len < 12u || memcmp(frame, "RFU1", 4) != 0) return false;
    uint32_t type = be32(frame + 4);
    uint32_t header = be32(frame + 8);

    if (type == RFU1_BROADCAST && len == 36u) {
        s->has_broadcast = true;
        s->bcast_header = header;
        memcpy(s->bcast_frame, frame, 36u);
    } else if (type == RFU1_CONNECT_ACK && len == 16u) {
        s->child_devid = (uint16_t)(header & 0xffffu);
        s->client_slot = (uint8_t)((header >> 16) & 3u);
    }

    ct_board_frame(&s->ct, type, header, frame, len);
    return true;
}

bool ncable_from_ds(struct ncable_link *s, const uint8_t *p, size_t n, int64_t now_ms) {
    if (!s || !ncable_candidate(p, n)) return false;
    uint32_t type   = le32(p + 32);
    uint32_t sender = le32(p + 36);
    uint32_t dest   = le32(p + 40);
    uint32_t words  = le32(p + 44);

    if (sender == s->bridge_id) return false;
    if (dest != 0u && dest != s->bridge_id) return false;

    if (type == MT_ADV) {
        /* NDSL broadcasting RSLK ADV while waiting for a cable partner. */
        if (sender >= s->bridge_id) return false;
        s->rx_frames++;
        if (s->phase == NCABLE_LINKED) {
            if (sender == s->ds_id && s->ds_expected_seq == 1u &&
                now_ms - s->join_ms < NCABLE_INFLIGHT_MS) {
                /* In-flight RSLK ADV sent before our JOINED arrived; ignore. */
                return true;
            }
            /* Room transition (e.g. Cable Club -> Trade Table) or fresh reconnect! */
            s->rslk_resets++;
            clear_ds_session(s);
            ct_cable_reset(&s->ct);
        }
        send_rslk_adv(s);
        return true;
    }

    if (type == MT_JOIN) {
        if (dest != s->bridge_id || memcmp(p + 4, s->local, 6) != 0) return false;
        if (sender >= s->bridge_id) return false;
        s->rx_frames++;
        bool win2 = (words >= 1u && le32(p + 48) == NCABLE_CAP_WIN2);
        bool fresh = !(s->phase == NCABLE_LINKED && sender == s->ds_id &&
                       s->ds_expected_seq == 1u && now_ms - s->join_ms < NCABLE_INFLIGHT_MS);
        if (fresh) {
            clear_ds_session(s);
            s->phase = NCABLE_LINKED;
            s->ds_id = sender;
            memcpy(s->ds_mac, p + 10, 6);
            s->peer_win2 = win2;
            s->join_ms = now_ms;
            s->last_ds_ms = now_ms;
            ct_cable_reset(&s->ct);
        } else {
            s->peer_win2 = win2;
            s->last_ds_ms = now_ms;
        }
        if (s->peer_win2) {
            uint32_t cap = NCABLE_CAP_WIN2;
            push_ds_frame(s, s->ds_mac, s->ds_id, MT_JOINED, &cap, 1u);
        } else {
            push_ds_frame(s, s->ds_mac, s->ds_id, MT_JOINED, NULL, 0u);
        }
        send_rsgo(s, now_ms);
        return true;
    }

    if (s->phase != NCABLE_LINKED || sender != s->ds_id || dest != s->bridge_id ||
        memcmp(p + 10, s->ds_mac, 6) != 0 || memcmp(p + 4, s->local, 6) != 0)
        return false;

    if (type == MT_LEAVE) {
        s->rx_frames++;
        clear_ds_session(s);
        return true;
    }

    if (type == MT_PAYLOAD) {
        s->rx_frames++;
        s->last_ds_ms = now_ms;
        uint32_t raw_seq = le32(p + 48);
        uint32_t seq = raw_seq & 0x7FFFFFFFu;
        if (seq == 0u) return true;

        /* Already generated reply for this seq -> retransmit reply without re-feeding game! */
        if (s->bridge_ring[seq & 31u].seq == seq) {
            s->retx_replies++;
            send_bridge_seq(s, seq, true);
            return true;
        }

        /* Store piggybacked prevSeq if NDSL sent a 9-word payload. */
        if (words == 9u && seq > 1u) {
            uint32_t prev_seq = seq - 1u;
            int32_t pdiff = (int32_t)(prev_seq - s->ds_expected_seq);
            if (pdiff >= 0 && pdiff < 32) {
                struct ncable_slot *pslot = &s->ds_rx[prev_seq & 31u];
                if (pslot->seq != prev_seq) {
                    pslot->seq = prev_seq;
                    for (unsigned i = 0; i < 4u; ++i) pslot->w[i] = le32(p + 48 + (5u + i) * 4u);
                }
            }
        }

        /* Store current seq into DS RX ring. */
        int32_t diff = (int32_t)(seq - s->ds_expected_seq);
        if (diff >= 0 && diff < 32) {
            struct ncable_slot *slot = &s->ds_rx[seq & 31u];
            if (slot->seq != seq) {
                slot->seq = seq;
                for (unsigned i = 0; i < 4u; ++i) slot->w[i] = le32(p + 48 + (1u + i) * 4u);
            }
        }

        /* Deliver in-order DS commands to cable_translator. */
        while (s->ds_rx[s->ds_expected_seq & 31u].seq == s->ds_expected_seq) {
            uint16_t cmd[CT_CMD_WORDS];
            unpack_u32x4_to_u16x8(s->ds_rx[s->ds_expected_seq & 31u].w, cmd);
            if (cmd[0] != 0u) ct_game_command(&s->ct, cmd);
            s->ds_expected_seq++;
        }

        /* Generate and send Bridge replies ONLY for sequences already delivered in order
           from DS (strictly < ds_expected_seq). Never ack seq+1 before seq arrives,
           or DS would advance roundSeq past a lost DS->ESP32 packet! */
        if (s->bridge_next_seq < s->ds_expected_seq) {
            uint32_t last_gen = 0;
            while (s->bridge_next_seq < s->ds_expected_seq) {
                uint32_t gen = s->bridge_next_seq;
                uint16_t out_cmd[CT_CMD_WORDS];
                if (!ct_next_command(&s->ct, out_cmd)) {
                    memset(out_cmd, 0, sizeof(out_cmd));
                }
                struct ncable_slot *bs = &s->bridge_ring[gen & 31u];
                bs->seq = gen;
                pack_u16x8_to_u32x4(out_cmd, bs->w);
                s->bridge_next_seq++;
                last_gen = gen;
            }
            if (last_gen > 0) {
                /* If we advanced by 2 (e.g. recovered lost seq-1 + buffered seq), one 9-word
                   frame piggybacks both! If advanced by >2, emit intermediate pairs too. */
                send_bridge_seq(s, last_gen, false);
            }
        }
        return true;
    }

    return false;
}

void ncable_tick(struct ncable_link *s, int64_t now_ms, int64_t now_us) {
    if (!s) return;

    /* 59.7Hz GBA frame tick for cable_translator. */
    if (s->next_frame_us == 0) {
        s->next_frame_us = now_us + NCABLE_FRAME_US;
    } else if (now_us >= s->next_frame_us) {
        if (now_us - s->next_frame_us > 100000) {
            s->next_frame_us = now_us;
        }
        for (int i = 0; i < 4 && now_us >= s->next_frame_us; ++i) {
            int prev_link = s->ct.link;
            ct_frame(&s->ct);
            /* If translator just entered AIR_SEARCH (0) and we have a cached Switch
               RFU1_BROADCAST, replay it immediately so we don't wait 500ms! */
            if (s->ct.link == 0 && (prev_link != 0 || !s->bcast_replayed_for_search) &&
                s->has_broadcast) {
                s->bcast_replayed_for_search = true;
                ct_board_frame(&s->ct, RFU1_BROADCAST, s->bcast_header, s->bcast_frame, 36u);
            } else if (s->ct.link != 0) {
                s->bcast_replayed_for_search = false;
            }
            s->next_frame_us += NCABLE_FRAME_US;
        }
    }

    if (s->phase == NCABLE_LINKED) {
        /* Retry RSGO every 60ms until NDSL sends its first payload (seq 1). */
        if (s->ds_expected_seq == 1u && now_ms - s->last_go_ms >= NCABLE_GO_RETRY_MS) {
            send_rsgo(s, now_ms);
        }
        if (now_ms - s->last_ds_ms > NCABLE_DS_TIMEOUT_MS) {
            clear_ds_session(s);
        }
    }
}

bool ncable_pop_ds(struct ncable_link *s, uint8_t out_ds[NCABLE_DS_FRAME_MAX], size_t *out_len) {
    if (!s || s->ds_q_tail == s->ds_q_head) return false;
    const struct ncable_ds_pkt *pkt = &s->ds_q[s->ds_q_tail % NCABLE_DS_Q_CAP];
    memcpy(out_ds, pkt->data, pkt->len);
    *out_len = pkt->len;
    s->ds_q_tail++;
    s->tx_frames++;
    return true;
}

bool ncable_pop_rfu(struct ncable_link *s, uint8_t out_rfu[RFU_MAX], size_t *out_len) {
    if (!s || s->rfu_q_tail == s->rfu_q_head) return false;
    const struct ncable_rfu_pkt *pkt = &s->rfu_q[s->rfu_q_tail % NCABLE_RFU_Q_CAP];
    memcpy(out_rfu, pkt->data, pkt->len);
    *out_len = pkt->len;
    s->rfu_q_tail++;
    return true;
}
