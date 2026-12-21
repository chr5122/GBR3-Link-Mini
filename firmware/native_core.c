#include "native_core.h"
#include <string.h>

enum { ADV = 1, JOIN, JOINED, PAYLOAD, LEAVE };
enum { BROADCAST, REQUEST, ACCEPT, REFUSE, DISCONNECT, PARENT, CHILD, HEARTBEAT };
static const uint8_t bssid[6] = {2, 0x47, 0x52, 0x52, 0x46, 0x55};
static const uint8_t all[6] = {255,255,255,255,255,255};

static uint32_t le(const uint8_t *p) {
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint32_t be(const uint8_t *p) {
    return p[3] | (uint32_t)p[2]<<8 | (uint32_t)p[1]<<16 | (uint32_t)p[0]<<24;
}
static void little(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8*i));
}
static void big(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[3-i] = (uint8_t)(v >> (8*i));
}

uint32_t nr_endpoint(const uint8_t mac[6]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; i += 2)
        h = (h ^ (mac[i] | ((uint32_t)mac[i+1] << 8))) * 16777619u;
    return (((h ^ (h >> 16)) % 4095u) + 1u) << 4;
}

bool nr_candidate(const uint8_t *p, size_t n) {
    if (!p || n < 48 || n > DS_MAX || p[0] != 8 || (p[1] & ~8u) ||
        (p[22] & 15) || (p[10] & 1) || memcmp(p+16,bssid,6) || memcmp(p+24,"GFR1",4))
        return false;
    uint32_t words = le(p+44), type = le(p+32);
    size_t base = 48u + (size_t)words * 4u;
    bool len_ok = (n == base) || (type == PAYLOAD && n == base + NR_REL_TRAILER_LEN);
    return words <= 24 && len_ok && le(p+28) &&
           (le(p+36) & ~15u) == nr_endpoint(p+10) &&
           (type == ADV || type == JOINED || type == PAYLOAD || type == LEAVE);
}

bool nr_host_ready(struct nr_link *s, const uint8_t mac[6], unsigned generation) {
    if (s->phase != BEACON || (mac[0] & 1) || nr_endpoint(mac) == (s->host & ~15u))
        return false;
    memcpy(s->local,mac,6);
    s->child = nr_endpoint(mac) | (generation & 15u);
    s->phase = READY;
    return true;
}

static void rfu(struct nr_out *o, unsigned type, uint32_t arg) {
    o->nrfu = type == BROADCAST ? 36 : type == PARENT ? 104 : 16;
    memset(o->rfu,0,o->nrfu);
    memcpy(o->rfu,"RFU1",4);
    big(o->rfu+4,type);
    big(o->rfu+8,arg);
}

static void ds(struct nr_link *s, struct nr_out *o, unsigned type, unsigned words) {
    o->nds = 48 + words*4;
    memset(o->ds,0,o->nds);
    o->ds[0] = 8;
    memcpy(o->ds+4,s->leader,6);
    memcpy(o->ds+10,s->local,6);
    memcpy(o->ds+16,bssid,6);
    memcpy(o->ds+24,"GFR1",4);
    if (++s->txseq == 0) ++s->txseq;
    little(o->ds+28,s->txseq);
    little(o->ds+32,type);
    little(o->ds+36,s->child);
    little(o->ds+40,s->host);
    little(o->ds+44,words);
}

static void ds_join(struct nr_link *s, struct nr_out *o) {
    if (s->legacy_only) {
        ds(s,o,JOIN,0);
    } else {
        ds(s,o,JOIN,1);
        little(o->ds+48,NR_REL_CAP_MAGIC);
    }
}

/* READY_CLOSE_LINK in the two-player UNI command slots only. Child tag
   bits share the low command byte in both child frames and slot 1 echoes. */
static bool parent_close(const uint8_t *data, unsigned bytes) {
    if (bytes < 31) return false;
    uint32_t h = le(data) & 0xffffffu;
    unsigned n = h & 127u;
    if (((h >> 14) & 15u) != 4 || n < 28 || n+3 > bytes) return false;
    return (data[3] == 0 && data[4] == 0x5f) || ((data[17] & 31u) == 0 && data[18] == 0x5f);
}

static bool child_close(const uint8_t *data, unsigned bytes) {
    return bytes == 16 && ((le(data) >> 10) & 15u) == 4 && (data[0] & 31u) == 14 &&
           (data[2] & 31u) == 0 && data[3] == 0x5f;
}

static bool trade(const uint8_t *b, bool first) {
    if (b[0] != 2 || b[1] || (b[12] & 127) != 4 || (first && (b[12] & 128))) return false;
    unsigned sum = b[15];
    for (int i = 0; i < 8; i++) sum += b[2+i] + b[16+i];
    return (sum & 255) == 255;
}

/* Accept outer Wire sequence: strict monotonic in legacy mode; 32-bit sliding
   window in reliable mode so minor reorder never drops a valid RelTrailer frame. */
static bool rxseq_check(const struct nr_link *s, uint32_t seq) {
    if (!s->rxseq) return true;
    int32_t delta = (int32_t)(seq - s->rxseq);
    if (!s->reliable) return delta > 0;
    if (delta > 0) return true;
    if (delta <= -32) return false;
    return (s->rxmask & (1u << (-delta))) == 0u;
}

static void rxseq_record(struct nr_link *s, uint32_t seq) {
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

bool nr_is_rel_payload(const struct nr_link *s, const uint8_t *p, size_t n) {
    if (!s || !s->reliable || (s->phase != LINKED && s->phase != DRAINING)) return false;
    if (!nr_candidate(p, n)) return false;
    uint32_t type = le(p+32), words = le(p+44);
    if (type != PAYLOAD) return false;
    return n == 48u + (size_t)words * 4u + NR_REL_TRAILER_LEN;
}

bool nr_ds_rel_accept(struct nr_link *s, const uint8_t *p, size_t n,
                      uint32_t *out_sender, uint32_t *out_dest,
                      const uint8_t **out_words, size_t *out_word_bytes,
                      uint8_t out_trailer[NR_REL_TRAILER_LEN]) {
    if (!nr_is_rel_payload(s, p, n)) return false;
    uint32_t seq = le(p+28), sender = le(p+36), dest = le(p+40), words = le(p+44);
    if (sender != s->host || memcmp(p+10, s->leader, 6)) return false;
    if (!s->child || dest != s->child || memcmp(p+4, s->local, 6)) return false;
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

bool nr_ds_deliver_payload(struct nr_link *s, const uint8_t *words_buf, size_t word_bytes,
                           int64_t now, struct nr_out *o) {
    o->nds = o->nrfu = 0;
    if (!s || !words_buf || (word_bytes & 3u) || word_bytes < 8u) return false;
    uint32_t words = (uint32_t)(word_bytes / 4u);
    uint32_t bytes = le(words_buf);
    if (!bytes || bytes > 90u || words != 1u + (bytes + 3u) / 4u) return false;
    if (s->phase == DRAINING) {
        ds(s, o, PAYLOAD, 0);
        return true;
    }
    if (s->phase != LINKED) return false;
    if (!s->close_seen && parent_close(words_buf + 4, bytes)) {
        s->close_seen = true;
        s->close_at = now;
    }
    rfu(o, PARENT, bytes);
    memcpy(o->rfu + 12, words_buf + 4, bytes);
    if (bytes == 1u && le(words_buf + 4) == 255u) {
        s->idle_reply_pending = false;
        ds(s, o, PAYLOAD, 0);
    } else if (s->close_seen && now - s->last_child_ms >= CLOSE_QUIET &&
               now - s->close_at >= CLOSE_QUIET) {
        s->close_quiet = true;
        s->idle_reply_pending = false;
        ds(s, o, PAYLOAD, 0);
    } else if (!s->close_seen && !s->idle_reply_pending) {
        s->idle_reply_pending = true;
        s->idle_reply_at = now + IDLE_REPLY_MS;
    }
    return true;
}

bool nr_build_rel_frame(struct nr_link *s, const uint8_t *words_buf, size_t word_bytes,
                        const uint8_t trailer[NR_REL_TRAILER_LEN],
                        uint8_t out_ds[DS_MAX], size_t *out_nds) {
    if (!s || !trailer || !out_ds || !out_nds) return false;
    if ((word_bytes & 3u) || word_bytes > 96u) return false;
    if (word_bytes > 0 && !words_buf) return false;
    size_t total = 48u + word_bytes + NR_REL_TRAILER_LEN;
    if (total > DS_MAX) return false;
    memset(out_ds, 0, total);
    out_ds[0] = 8;
    memcpy(out_ds + 4, s->leader, 6);
    memcpy(out_ds + 10, s->local, 6);
    memcpy(out_ds + 16, bssid, 6);
    memcpy(out_ds + 24, "GFR1", 4);
    if (++s->txseq == 0) ++s->txseq;
    little(out_ds + 28, s->txseq);
    little(out_ds + 32, PAYLOAD);
    little(out_ds + 36, s->child);
    little(out_ds + 40, s->host);
    little(out_ds + 44, (uint32_t)(word_bytes / 4u));
    if (word_bytes > 0) memcpy(out_ds + 48, words_buf, word_bytes);
    memcpy(out_ds + 48 + word_bytes, trailer, NR_REL_TRAILER_LEN);
    *out_nds = total;
    return true;
}

bool nr_ds(struct nr_link *s, const uint8_t *p, size_t n, int64_t now, struct nr_out *o) {
    o->nds = o->nrfu = 0;
    if (!nr_candidate(p,n) || s->phase == CLOSED) return false;
    uint32_t seq = le(p+28), type = le(p+32), sender = le(p+36), dest = le(p+40), words = le(p+44);
    /* Non-reliable path only accepts exact Wire length without RelTrailer. */
    if (n != 48u + (size_t)words * 4u) return false;
    if (s->phase != SEARCH) {
        if (sender != s->host || memcmp(p+10,s->leader,6)) return false;
        if (!rxseq_check(s, seq)) {
            s->repeats++;
            return false;
        }
    }
    if (s->phase == DRAINING) {
        /* The Switch is already gone. Accept a real DS close, or answer any
           valid parent poll locally with an empty payload so the DS finishes
           its close animation at full speed without hitting kPeerLife. */
        if (dest != s->child || memcmp(p+4,s->local,6)) return false;
        if (type == LEAVE && !words) s->phase = CLOSED;
        else if (type == PAYLOAD && words >= 2) {
            uint32_t bytes = le(p+48);
            if (!bytes || bytes > 90 || words != 1 + (bytes+3)/4) return false;
            ds(s,o,PAYLOAD,0);
        } else return false;
        rxseq_record(s, seq);
        return true;
    }
    if (type == ADV) {
        if (dest || memcmp(p+4,all,6) || words != 6 || !trade(p+48,s->phase == SEARCH)) return false;
        if (s->phase == SEARCH) {
            s->host = sender;
            memcpy(s->leader,p+10,6);
            s->phase = BEACON;
        }
        rfu(o,BROADCAST,sender);
        for (int i = 0; i < 6; i++) big(o->rfu+12+i*4,le(p+48+i*4));
    } else {
        if (!s->child || dest != s->child || memcmp(p+4,s->local,6)) return false;
        if (type == JOINED && s->phase == JOINING &&
            (words == 0 || (!s->legacy_only && words == 1 && le(p+48) == NR_REL_CAP_MAGIC))) {
            s->reliable = (words == 1 && le(p+48) == NR_REL_CAP_MAGIC);
            s->phase = LINKED;
            s->last_child_ms = now;
            rfu(o,ACCEPT,s->child);
        } else if (type == PAYLOAD && words >= 2 && s->phase == LINKED) {
            uint32_t bytes = le(p+48);
            if (!bytes || bytes > 90 || words != 1 + (bytes+3)/4) return false;
            if (!s->close_seen && parent_close(p+52,bytes)) {
                s->close_seen = true;
                s->close_at = now;
            }
            rfu(o,PARENT,bytes);
            memcpy(o->rfu+12,p+52,bytes);
            /* Answer explicit null polls, and after READY_CLOSE_LINK once the
               Switch stops sending WT frames (it keeps LDN up for ~4 s), keep
               answering parent polls with empty payloads so the DS does not
               stall at kParentWait or hit kPeerLife before calling STWI 0x30. */
            if (bytes == 1 && le(p+52) == 255) {
                s->idle_reply_pending = false;
                ds(s,o,PAYLOAD,0);
            } else if (s->close_seen && now - s->last_child_ms >= CLOSE_QUIET &&
                       now - s->close_at >= CLOSE_QUIET) {
                s->close_quiet = true;
                s->idle_reply_pending = false;
                ds(s,o,PAYLOAD,0);
            } else if (!s->close_seen && !s->idle_reply_pending) {
                s->idle_reply_pending = true;
                s->idle_reply_at = now + IDLE_REPLY_MS;
            }
        } else if (type == LEAVE && !words && (s->phase == LINKED || s->phase == JOINING)) {
            rfu(o,s->phase == LINKED ? DISCONNECT : REFUSE,s->child);
            s->phase = CLOSED;
            s->reliable = false;
            s->idle_reply_pending = false;
        } else return false;
    }
    rxseq_record(s, seq);  /* malformed input must not advance the sequence window */
    return true;
}

bool nr_switch(struct nr_link *s, const uint8_t *p, size_t n, int64_t now, struct nr_out *o) {
    o->nds = o->nrfu = 0;
    if (!p || n < 12 || memcmp(p,"RFU1",4)) return false;
    uint32_t type = be(p+4), arg = be(p+8);
    if (type == REQUEST && n == 16 && arg == s->host && s->phase == READY) {
        s->phase = JOINING;
        s->reliable = false;
        s->deadline = now + JOIN_TIMEOUT;
        s->retry_at = now + JOIN_INTERVAL;
        ds_join(s,o);
        return true;
    }
    if (s->phase != LINKED || (arg & 0xffffffu) != s->child) return false;
    if (type == HEARTBEAT && n == 16 && arg == s->child) return true;
    if (type == DISCONNECT && n == 16 && arg == s->child) {
        s->idle_reply_pending = false;
        if (s->close_seen) {
            s->phase = DRAINING;
            /* A late disconnect must not restart the full closing window. */
            const int64_t limit = s->close_at + CLOSE_SILENCE_MAX;
            s->deadline = now + CLOSE_GRACE < limit ? now + CLOSE_GRACE : limit;
            return true;
        }
        ds(s,o,LEAVE,0);
        s->phase = CLOSED;
        s->reliable = false;
        return true;
    }
    unsigned bytes = arg >> 24;
    if (type != CHILD || n != 104 || !bytes || bytes > 16) return false;
    s->last_child_ms = now;
    s->close_quiet = false;
    s->idle_reply_pending = false;
    if (!s->close_seen && child_close(p+12,bytes)) {
        s->close_seen = true;
        s->close_at = now;
    }
    unsigned words = 1u + (bytes + 3u) / 4u;
    if (s->reliable) {
        /* Caller will wrap o->ds+48 (o->nds-48 bytes) via rfu_reliable. */
        o->nds = 48u + words * 4u;
        memset(o->ds, 0, o->nds);
        little(o->ds + 48, bytes << 8);
        memcpy(o->ds + 52, p + 12, bytes);
        return true;
    }
    ds(s,o,PAYLOAD,words);
    little(o->ds+48,bytes<<8);
    memcpy(o->ds+52,p+12,bytes);
    return true;
}

/* Only called after a deliberate stall escape, via the normal disconnect path. */
bool nr_menu_leave(struct nr_link *s, struct nr_out *o) {
    o->nds = o->nrfu = 0;
    if (s->phase != LINKED || s->close_seen) return false;
    rfu(o,DISCONNECT,s->child);
    ds(s,o,LEAVE,0);
    s->phase = CLOSED;
    s->reliable = false;
    return true;
}

void nr_tick(struct nr_link *s, int64_t now, struct nr_out *o) {
    o->nds = o->nrfu = 0;
    if (s->phase == DRAINING && now >= s->deadline) {
        ds(s,o,LEAVE,0);
        s->phase = CLOSED;
        s->reliable = false;
        s->idle_reply_pending = false;
        return;
    }
    /* Only an explicit READY_CLOSE_LINK starts this deadline. A parent
       need not send another poll, and idle child frames cannot extend it. */
    if (s->phase == LINKED && s->close_seen && now - s->close_at >= CLOSE_SILENCE_MAX) {
        rfu(o,DISCONNECT,s->child);
        ds(s,o,LEAVE,0);
        s->phase = CLOSED;
        s->reliable = false;
        s->idle_reply_pending = false;
        return;
    }
    if (s->phase == LINKED && !s->close_seen && s->idle_reply_pending && now >= s->idle_reply_at) {
        s->idle_reply_pending = false;
        ds(s,o,PAYLOAD,0);
        return;
    }
    if (s->phase != JOINING) return;
    if (now >= s->deadline) {
        rfu(o,REFUSE,s->child);
        ds(s,o,LEAVE,0);
        s->phase = CLOSED;
        s->reliable = false;
    } else if (now >= s->retry_at) {
        ds_join(s,o);
        s->retry_at = now + JOIN_INTERVAL;
    }
}
