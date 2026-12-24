#include "native_rev_core.h"
#include <string.h>

enum { ADV = 1, JOIN, JOINED, PAYLOAD, LEAVE };
enum { BROADCAST, REQUEST, ACCEPT, REFUSE, DISCONNECT, PARENT, CHILD, HEARTBEAT };

static const uint8_t bssid[6] = {2, 0x47, 0x52, 0x52, 0x46, 0x55};
static const uint8_t all[6]   = {255, 255, 255, 255, 255, 255};

static uint32_t le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be(const uint8_t *p) {
    return (uint32_t)p[3] | ((uint32_t)p[2] << 8) |
           ((uint32_t)p[1] << 16) | ((uint32_t)p[0] << 24);
}
static void little(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void big(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[3 - i] = (uint8_t)(v >> (8 * i));
}

static bool valid_trade_beacon(const uint8_t b[24]) {
    if (b[0] != 2 || b[1] != 0 || (b[12] & 0x7fu) != 4u) return false;
    unsigned sum = b[15];
    for (int i = 0; i < 8; i++) sum += (unsigned)b[2 + i] + (unsigned)b[16 + i];
    return (sum & 255u) == 255u;
}

static void rfu_cmd(struct nrev_out *o, unsigned type, uint32_t arg) {
    o->nrfu = (type == CHILD) ? RFU_MAX : 16u;
    memset(o->rfu, 0, o->nrfu);
    memcpy(o->rfu, "RFU1", 4);
    big(o->rfu + 4, type);
    big(o->rfu + 8, arg);
}

static void ds_frame(struct nrev_link *s, struct nrev_out *o,
                     const uint8_t dst_mac[6], uint32_t dest_id,
                     unsigned type, unsigned words) {
    o->nds = 48u + (size_t)words * 4u;
    memset(o->ds, 0, o->nds);
    o->ds[0] = 8;
    memcpy(o->ds + 4, dst_mac, 6);
    memcpy(o->ds + 10, s->local, 6);
    memcpy(o->ds + 16, bssid, 6);
    memcpy(o->ds + 24, "GFR1", 4);
    if (++s->txseq == 0) ++s->txseq;
    little(o->ds + 28, s->txseq);
    little(o->ds + 32, type);
    little(o->ds + 36, s->host);
    little(o->ds + 40, dest_id);
    little(o->ds + 44, words);
}

static void emit_adv(struct nrev_link *s, struct nrev_out *o, int64_t now) {
    ds_frame(s, o, all, 0u, ADV, 6u);
    memcpy(o->ds + 48, s->beacon, 24);
    s->next_adv_ms = now + NREV_ADV_INTERVAL_MS;
}

static void emit_joined(struct nrev_link *s, struct nrev_out *o) {
    if (s->reliable) {
        ds_frame(s, o, s->peer_mac, s->child, JOINED, 1u);
        little(o->ds + 48, NR_REL_CAP_MAGIC);
    } else {
        ds_frame(s, o, s->peer_mac, s->child, JOINED, 0u);
    }
}

static void clear_child(struct nrev_link *s) {
    memset(s->peer_mac, 0, sizeof(s->peer_mac));
    s->child = 0;
    s->child_devid = 0;
    s->client_slot = 0;
    s->reliable = false;
    s->rxseq = 0;
    s->rxmask = 0;
    s->join_deadline = 0;
}

static bool rxseq_check(const struct nrev_link *s, uint32_t seq) {
    if (!s->rxseq) return true;
    int32_t delta = (int32_t)(seq - s->rxseq);
    if (!s->reliable) return delta > 0;
    if (delta > 0) return true;
    if (delta <= -32) return false;
    return (s->rxmask & (1u << (-delta))) == 0u;
}

static void rxseq_record(struct nrev_link *s, uint32_t seq) {
    if (!s->rxseq) {
        s->rxseq = seq;
        s->rxmask = 1u;
        return;
    }
    int32_t delta = (int32_t)(seq - s->rxseq);
    if (delta > 0) {
        if (delta > 1 && delta < 1000) s->seq_gaps += (uint32_t)(delta - 1);
        s->rxmask = (delta >= 32) ? 1u : ((s->rxmask << delta) | 1u);
        s->rxseq = seq;
    } else if (delta > -32) {
        s->rxmask |= (1u << (-delta));
    }
}

bool nrev_candidate(const uint8_t *p, size_t n) {
    if (!p || n < 48 || n > DS_MAX || p[0] != 8 || (p[1] & ~8u) ||
        (p[22] & 15u) || (p[10] & 1u) || memcmp(p + 16, bssid, 6) ||
        memcmp(p + 24, "GFR1", 4))
        return false;
    uint32_t words = le(p + 44), type = le(p + 32);
    size_t base = 48u + (size_t)words * 4u;
    bool len_ok = (n == base) || (type == PAYLOAD && n == base + NR_REL_TRAILER_LEN);
    return words <= 24u && len_ok && le(p + 28) != 0u &&
           (le(p + 36) & ~15u) == nr_endpoint(p + 10) &&
           (type == JOIN || type == PAYLOAD || type == LEAVE);
}

bool nrev_start(struct nrev_link *s, const uint8_t mac[6], unsigned generation, uint8_t channel) {
    if (!s || !mac || (mac[0] & 1u) || channel < 1u || channel > 11u) return false;
    bool keep_legacy = s->legacy_only;
    memset(s, 0, sizeof(*s));
    s->legacy_only = keep_legacy;
    memcpy(s->local, mac, 6);
    s->channel = channel;
    s->host = nr_endpoint(mac) | (generation & 15u);
    s->phase = REV_IDLE;
    return true;
}

bool nrev_from_switch(struct nrev_link *s, const uint8_t *p, size_t n, int64_t now,
                      struct nrev_out *o) {
    memset(o, 0, sizeof(*o));
    if (!s || !p || n < 12 || memcmp(p, "RFU1", 4) || s->phase == REV_CLOSED) return false;
    uint32_t type = be(p + 4), arg = be(p + 8);

    if (type == BROADCAST && n == 36u) {
        uint8_t cand[24];
        for (int i = 0; i < 6; i++) little(cand + i * 4, be(p + 12 + i * 4));
        if (!valid_trade_beacon(cand)) return false;
        /* Ignore occupied-only status updates once linked; keep beacon fresh otherwise. */
        memcpy(s->beacon, cand, 24);
        s->group_devid = (uint16_t)(arg & 0xffffu);
        s->beacon_valid = true;
        s->beacon_rx_ms = now;
        if (s->phase == REV_IDLE) {
            s->phase = REV_ADVERTISING;
            emit_adv(s, o, now);
            return true;
        }
        if (s->phase == REV_ADVERTISING && now >= s->next_adv_ms) {
            emit_adv(s, o, now);
            return true;
        }
        return true;
    }

    if (type == ACCEPT && n == 16u) {
        if (s->phase != REV_JOINING || !s->child) return false;
        s->child_devid = (uint16_t)(arg & 0xffffu);
        s->client_slot = (uint8_t)((arg >> 16) & 3u);
        s->phase = REV_LINKED;
        s->join_deadline = 0;
        o->bind_rel = s->reliable;
        emit_joined(s, o);
        return true;
    }

    if (type == REFUSE && n == 16u) {
        if (s->phase != REV_JOINING || !s->child) return false;
        ds_frame(s, o, s->peer_mac, s->child, LEAVE, 0u);
        clear_child(s);
        s->phase = s->beacon_valid ? REV_ADVERTISING : REV_IDLE;
        o->reset_rel = true;
        return true;
    }

    if (type == DISCONNECT && n == 16u) {
        if (s->phase == REV_JOINING || s->phase == REV_LINKED) {
            if (s->child) ds_frame(s, o, s->peer_mac, s->child, LEAVE, 0u);
            clear_child(s);
            s->phase = REV_CLOSED;
            o->reset_rel = true;
            return true;
        }
        s->phase = REV_CLOSED;
        o->reset_rel = true;
        return true;
    }

    if (type == PARENT && n == RFU_MAX) {
        if (s->phase != REV_LINKED || !s->child) return false;
        unsigned bytes = arg & 0x7fu;
        if (!bytes || bytes > 90u) return false;
        unsigned words = 1u + (bytes + 3u) / 4u;
        if (words * 4u > NREV_TX_WORDS_MAX) return false;
        if (s->reliable) {
            /* Caller wraps o->ds+48 (o->nds-48 bytes, max 96 B) via rfu_reliable. */
            o->nds = 48u + (size_t)words * 4u;
            memset(o->ds, 0, o->nds);
            little(o->ds + 48, bytes);
            memcpy(o->ds + 52, p + 12, bytes);
            o->reliable_tx = true;
            return true;
        }
        ds_frame(s, o, s->peer_mac, s->child, PAYLOAD, words);
        little(o->ds + 48, bytes);
        memcpy(o->ds + 52, p + 12, bytes);
        return true;
    }

    return false;
}

bool nrev_is_rel_payload(const struct nrev_link *s, const uint8_t *p, size_t n) {
    if (!s || !s->reliable || s->phase != REV_LINKED) return false;
    if (!nrev_candidate(p, n)) return false;
    uint32_t type = le(p + 32), words = le(p + 44);
    if (type != PAYLOAD) return false;
    return n == 48u + (size_t)words * 4u + NR_REL_TRAILER_LEN;
}

bool nrev_ds_rel_accept(struct nrev_link *s, const uint8_t *p, size_t n,
                        uint32_t *out_sender, uint32_t *out_dest,
                        const uint8_t **out_words, size_t *out_word_bytes,
                        uint8_t out_trailer[NR_REL_TRAILER_LEN]) {
    if (!nrev_is_rel_payload(s, p, n)) return false;
    uint32_t seq = le(p + 28), sender = le(p + 36), dest = le(p + 40), words = le(p + 44);
    if (sender != s->child || memcmp(p + 10, s->peer_mac, 6)) return false;
    if (dest != s->host || memcmp(p + 4, s->local, 6)) return false;
    if (!rxseq_check(s, seq)) {
        s->repeats++;
        return false;
    }
    rxseq_record(s, seq);
    size_t wbytes = (size_t)words * 4u;
    if (out_sender) *out_sender = sender;
    if (out_dest) *out_dest = dest;
    if (out_words) *out_words = p + 48;
    if (out_word_bytes) *out_word_bytes = wbytes;
    if (out_trailer) memcpy(out_trailer, p + 48 + wbytes, NR_REL_TRAILER_LEN);
    return true;
}

bool nrev_ds_deliver_payload(struct nrev_link *s, const uint8_t *words_buf, size_t word_bytes,
                             int64_t now, struct nrev_out *o) {
    memset(o, 0, sizeof(*o));
    if (!s || s->phase != REV_LINKED || !words_buf || (word_bytes & 3u) || word_bytes < 8u)
        return false;
    uint32_t words = (uint32_t)(word_bytes / 4u);
    uint32_t w0 = le(words_buf);
    unsigned bytes = (w0 >> 8) & 0x1fu;
    if (!bytes || bytes > 16u || words != 1u + (bytes + 3u) / 4u) return false;
    s->last_rx_ms = now;
    uint32_t hdr = (uint32_t)s->child_devid | ((uint32_t)s->client_slot << 16) |
                   ((uint32_t)bytes << 24);
    rfu_cmd(o, CHILD, hdr);
    memcpy(o->rfu + 12, words_buf + 4, bytes);
    return true;
}

bool nrev_build_rel_frame(struct nrev_link *s, const uint8_t *words_buf, size_t word_bytes,
                          const uint8_t trailer[NR_REL_TRAILER_LEN],
                          uint8_t out_ds[DS_MAX], size_t *out_nds) {
    if (!s || !trailer || !out_ds || !out_nds || !s->child) return false;
    if ((word_bytes & 3u) || word_bytes > NREV_TX_WORDS_MAX) return false;
    if (word_bytes > 0 && !words_buf) return false;
    size_t total = 48u + word_bytes + NR_REL_TRAILER_LEN;
    if (total > DS_MAX) return false;
    memset(out_ds, 0, total);
    out_ds[0] = 8;
    memcpy(out_ds + 4, s->peer_mac, 6);
    memcpy(out_ds + 10, s->local, 6);
    memcpy(out_ds + 16, bssid, 6);
    memcpy(out_ds + 24, "GFR1", 4);
    if (++s->txseq == 0) ++s->txseq;
    little(out_ds + 28, s->txseq);
    little(out_ds + 32, PAYLOAD);
    little(out_ds + 36, s->host);
    little(out_ds + 40, s->child);
    little(out_ds + 44, (uint32_t)(word_bytes / 4u));
    if (word_bytes > 0) memcpy(out_ds + 48, words_buf, word_bytes);
    memcpy(out_ds + 48 + word_bytes, trailer, NR_REL_TRAILER_LEN);
    *out_nds = total;
    return true;
}

bool nrev_from_ds(struct nrev_link *s, const uint8_t *p, size_t n, int64_t now,
                  struct nrev_out *o) {
    memset(o, 0, sizeof(*o));
    if (!s || !nrev_candidate(p, n) || s->phase == REV_IDLE || s->phase == REV_CLOSED)
        return false;
    uint32_t seq = le(p + 28), type = le(p + 32), sender = le(p + 36),
             dest = le(p + 40), words = le(p + 44);
    /* Non-reliable path only accepts exact Wire length without RelTrailer. */
    if (n != 48u + (size_t)words * 4u) return false;
    if (dest != s->host || memcmp(p + 4, s->local, 6)) return false;
    if ((sender & ~15u) == (s->host & ~15u)) return false;

    if (type == JOIN) {
        bool rel_cap = (words == 1u && le(p + 48) == NR_REL_CAP_MAGIC);
        if (words != 0u && !rel_cap) return false;
        if (s->phase == REV_ADVERTISING) {
            memcpy(s->peer_mac, p + 10, 6);
            s->child = sender;
            s->reliable = (!s->legacy_only && rel_cap);
            s->rxseq = 0;
            s->rxmask = 0;
            rxseq_record(s, seq);
            s->last_rx_ms = now;
            s->join_deadline = now + NREV_JOIN_TIMEOUT_MS;
            s->phase = REV_JOINING;
            rfu_cmd(o, REQUEST, s->group_devid);
            return true;
        }
        /* Duplicate JOIN from the same child while waiting or after JOINED loss. */
        if (sender == s->child && !memcmp(p + 10, s->peer_mac, 6)) {
            if (!rxseq_check(s, seq)) {
                s->repeats++;
                return false;
            }
            rxseq_record(s, seq);
            s->last_rx_ms = now;
            if (s->phase == REV_LINKED) emit_joined(s, o);
            return true;
        }
        return false;
    }

    if (!s->child || sender != s->child || memcmp(p + 10, s->peer_mac, 6)) return false;
    if (!rxseq_check(s, seq)) {
        s->repeats++;
        return false;
    }

    if (type == LEAVE && words == 0u) {
        rxseq_record(s, seq);
        if (s->phase == REV_LINKED) {
            uint32_t hdr = (uint32_t)s->child_devid | ((uint32_t)s->client_slot << 16);
            rfu_cmd(o, DISCONNECT, hdr);
        }
        clear_child(s);
        s->phase = s->beacon_valid ? REV_ADVERTISING : REV_IDLE;
        o->reset_rel = true;
        return true;
    }

    if (type == PAYLOAD && s->phase == REV_LINKED) {
        if (words == 0u) {
            /* NDSL v1.5.4 1-frame idle empty reply: valid keep-alive, do not forward to Switch. */
            rxseq_record(s, seq);
            s->last_rx_ms = now;
            s->idle_replies++;
            return true;
        }
        if (s->reliable) return false; /* Reliable non-empty payloads must carry RelTrailer. */
        if (words < 2u) return false;
        uint32_t w0 = le(p + 48);
        unsigned bytes = (w0 >> 8) & 0x1fu;
        if (!bytes || bytes > 16u || words != 1u + (bytes + 3u) / 4u) return false;
        rxseq_record(s, seq);
        s->last_rx_ms = now;
        uint32_t hdr = (uint32_t)s->child_devid | ((uint32_t)s->client_slot << 16) |
                       ((uint32_t)bytes << 24);
        rfu_cmd(o, CHILD, hdr);
        memcpy(o->rfu + 12, p + 52, bytes);
        return true;
    }

    return false;
}

void nrev_tick(struct nrev_link *s, int64_t now, struct nrev_out *o) {
    memset(o, 0, sizeof(*o));
    if (!s) return;
    if (s->phase == REV_ADVERTISING && s->beacon_valid) {
        if (now - s->beacon_rx_ms > NREV_BEACON_STALE_MS) {
            s->beacon_valid = false;
            s->phase = REV_IDLE;
            return;
        }
        if (now >= s->next_adv_ms) emit_adv(s, o, now);
        return;
    }
    if (s->phase == REV_JOINING && s->join_deadline && now >= s->join_deadline) {
        if (s->child) ds_frame(s, o, s->peer_mac, s->child, LEAVE, 0u);
        clear_child(s);
        s->phase = s->beacon_valid ? REV_ADVERTISING : REV_IDLE;
        o->reset_rel = true;
    }
}
