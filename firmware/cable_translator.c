#include "cable_translator.h"
#include <stdio.h>
#include <string.h>

enum {
    RFUCMD_MASK               = 0xff00u,
    RFUCMD_READY_CLOSE_LINK   = 0x5f00u,
    RFUCMD_READY_EXIT_STANDBY = 0x6600u,
    RFUCMD_SEND_PLAYER_IDS    = 0x7700u,
    RFUCMD_SEND_BLOCK_INIT    = 0x8800u,
    RFUCMD_SEND_BLOCK         = 0x8900u,
    RFUCMD_SEND_BLOCK_REQ     = 0xa100u,
    RFUCMD_SEND_HELD_KEYS     = 0xbe00u,
    RFUCMD_DISCONNECT         = 0xed00u
};

enum { LCOM_NULL = 0, LCOM_NI_START = 1, LCOM_NI = 2, LCOM_NI_END = 3, LCOM_UNI = 4 };
enum { AIR_SEARCH = 0, AIR_CONNECTING = 1, AIR_NI = 2, AIR_UNI = 3 };
enum { ACT_BATTLE_SINGLE = 1, ACT_BATTLE_DOUBLE = 2, ACT_TRADE = 4 };
enum {
    LINKTYPE_SINGLE_BATTLE = 0x2233u,
    LINKTYPE_DOUBLE_BATTLE = 0x2244u,
    LINKTYPE_BATTLE        = 0x2211u,
    LINKTYPE_TRADE_SETUP   = 0x1133u
};
enum { BATTLE_ROOM = 0, BATTLE_STARTING = 1, BATTLE_FIGHTING = 2, BATTLE_RETURNING = 3 };
enum { EXPECT_NONE = 0, EXPECT_LINK_PLAYER = 1, EXPECT_PULL = 2, EXPECT_CARD = 3 };
enum { BAR_IDLE = 0, BAR_STANDBY = 1, BAR_CLOSE = 2 };
enum { PURP_NONE = 0, PURP_ROUND0 = 1, PURP_GAME_STANDBY = 2, PURP_GAME_CLOSE = 3, PURP_EXIT_CLOSE = 4, PURP_BATTLE = 5 };
enum { SEND_INIT = 0, SEND_STREAM = 1, SEND_HOLD = 2, SEND_DONE = 3 };

enum {
    LP_VERSION_OFFSET    = 16,
    LP_TRAINER_ID_OFFSET = 16 + 4,
    LP_NAME_OFFSET       = 16 + 8,
    LP_PROGRESS_OFFSET   = 16 + 0x10,
    LP_LINK_TYPE_OFFSET  = 16 + 0x14,
    LP_ID_OFFSET         = 16 + 0x18,
    LINK_PLAYER_SIZE     = 28,
    CARD_VERSION_OFFSET  = 0x38,
    PROGRESS_CLEARED     = 0x11,
    PROGRESS_LINK_HOENN  = 0x10,
    VERSION_EMERALD      = 3,
    VERSION_FIRE_RED     = 4,
    COMPAT_CAN_LINK_NAT  = 1 << 7,
    OWNER_FLAG           = 0x80,
    KEY_EMPTY            = 0x11,
    KEY_EXIT_ROOM        = 0x17,
    ANNOUNCE_MS          = 30 * CT_CABLE_PACKET_MS,
    SESSION_SETTLE_MS    = 150 * CT_CABLE_PACKET_MS,
    CARD_WAIT_MS         = 15 * CT_CABLE_PACKET_MS,
    CARD_RETRY_MS        = 10 * CT_CABLE_PACKET_MS,
    LP_EARLY_MS          = 20 * CT_CABLE_PACKET_MS,
    BARRIER_EMITS        = 6,
    INITIATE_TIMEOUT     = 600,
    IDLE_TIMEOUT         = 90,
    HOST_SILENT_FRAMES   = 600,
    KEY_RATE_WINDOW      = 40,
    HOST_KEY_LAG         = 12,
    REPAIR_QUIET_FRAMES  = 30,
    REPAIRS_MAX          = 3,
    REPEAT_FRAMES        = 120,
    PULL_WITH_BLOCK_FR   = 8
};

static const uint8_t kMagic[14] = {
    'G','a','m','e','F','r','e','a','k',' ','i','n','c','.'
};
static const uint8_t kPlaceholderName[6] = {0xbd, 0xbf, 0xc6, 0xc3, 0xc9, 0xff};
static const uint8_t kReqFrags[5] = {17, 17, 9, 19, 4};

static inline uint16_t rd16(const uint8_t *b, size_t at) {
    return (uint16_t)((uint16_t)b[at] | ((uint16_t)b[at + 1] << 8));
}

static inline void wr16(uint8_t *b, size_t at, uint16_t v) {
    b[at] = (uint8_t)(v & 0xffu);
    b[at + 1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline uint8_t frag_count(size_t bytes) {
    size_t c = (bytes + CT_FRAG_BYTES - 1u) / CT_FRAG_BYTES;
    return (uint8_t)(c < 1u ? 1u : c);
}

static uint16_t size_from_count(uint8_t count) {
    switch (count) {
    case 17: return 200;
    case 9:  return 100;
    case 19: return 220;
    case 4:  return 40;
    case 2:  return 20;
    default: return (uint16_t)(count * CT_FRAG_BYTES);
    }
}

static uint16_t size_from_request(uint16_t type) {
    switch (type) {
    case 2:  return 100;
    case 3:  return 220;
    case 4:  return 40;
    default: return 200;
    }
}

static int request_type_from_count(uint16_t count) {
    switch (count) {
    case 17: return 1;
    case 9:  return 2;
    case 19: return 3;
    case 4:  return 4;
    default: return -1;
    }
}

static int repair_type_for(uint8_t count) {
    static const uint8_t order[4] = {4, 2, 1, 3};
    for (int i = 0; i < 4; i++) {
        if (kReqFrags[order[i]] >= count) return (int)order[i];
    }
    return -1;
}

static void ct_log(const cable_translator_t *ct, const char *msg) {
    if (ct->cb.log_msg) ct->cb.log_msg(ct->cb.ctx, msg);
}

static int ct_packets(const cable_translator_t *ct, int ms) {
    /* Matches Math.round(ms / packetMs) for positive values. */
    return (ms + ct->packet_ms / 2) / ct->packet_ms;
}

static inline uint8_t ct_game_version(const cable_translator_t *ct) {
    return ct->ruby_lp[LP_VERSION_OFFSET];
}

static inline bool ct_dressed(const cable_translator_t *ct) {
    uint8_t v = ct_game_version(ct);
    return v == 1u || v == 2u;
}

static inline bool ct_battle(const cable_translator_t *ct) {
    return ct->activity != ACT_TRADE;
}

static inline bool ct_battle_blocks(const cable_translator_t *ct) {
    return ct_battle(ct) && ct->battle_state != BATTLE_ROOM;
}

static inline bool ct_joined(const cable_translator_t *ct) {
    return ct->link >= AIR_CONNECTING;
}

/* ---- KeyRuns & KeyQueue --------------------------------------------------- */

static void key_runs_push(ct_key_runs_t *kr, uint8_t code) {
    if (kr->len > 0 && kr->runs[kr->len - 1].code == code) {
        kr->runs[kr->len - 1].count += 1.0;
        return;
    }
    if (kr->len >= CT_KEY_QUEUE) {
        memmove(&kr->runs[0], &kr->runs[1], (CT_KEY_QUEUE - 1) * sizeof(kr->runs[0]));
        kr->len = CT_KEY_QUEUE - 1;
    }
    kr->runs[kr->len].code = code;
    kr->runs[kr->len].count = 1.0;
    kr->len++;
}

static uint8_t key_runs_pop(ct_key_runs_t *kr, double step) {
    if (kr->len == 0) return KEY_EMPTY;
    double backlog = 0.0;
    for (unsigned i = 0; i < kr->len; i++) backlog += kr->runs[i].count;
    if (backlog > (double)HOST_KEY_LAG) step += (backlog - (double)HOST_KEY_LAG) / 4.0;
    uint8_t code = kr->runs[0].code;
    kr->runs[0].count -= step;
    if (kr->runs[0].count <= 0.0) {
        double overshoot = kr->runs[0].count;
        if (kr->len > 1) {
            memmove(&kr->runs[0], &kr->runs[1], (kr->len - 1) * sizeof(kr->runs[0]));
            kr->len--;
            double next = kr->runs[0].count + overshoot;
            kr->runs[0].count = next > 0.01 ? next : 0.01;
        } else {
            kr->len = 0;
        }
    }
    return code;
}

static void key_queue_push(ct_key_queue_t *kq, uint8_t code) {
    if (kq->len >= CT_KEY_QUEUE) {
        memmove(&kq->codes[0], &kq->codes[1], CT_KEY_QUEUE - 1);
        kq->len = CT_KEY_QUEUE - 1;
    }
    kq->codes[kq->len++] = code;
}

static uint8_t key_queue_pop(ct_key_queue_t *kq) {
    if (kq->len == 0) return KEY_EMPTY;
    uint8_t code = kq->codes[0];
    if (kq->len > 1) memmove(&kq->codes[0], &kq->codes[1], kq->len - 1);
    kq->len--;
    return code;
}

/* ---- Block Recv / Send / Barrier / NI ------------------------------------ */

static void recv_reset(ct_recv_t *r) {
    memset(r, 0, sizeof(*r));
    r->last_index = -1;
}

static void recv_init(ct_recv_t *r, uint16_t count) {
    if (count == 0u || count > CT_MAX_FRAGS) return;
    if (r->receiving && !r->done && r->repairs) {
        int rt = repair_type_for(r->need);
        if (rt >= 0 && count == kReqFrags[rt]) {
            r->count = (uint8_t)count;
            return;
        }
    }
    if (!r->receiving || r->done || count != r->count || r->flags != 0u) {
        recv_reset(r);
        r->count = (uint8_t)count;
        r->receiving = true;
    }
}

static bool recv_block(ct_recv_t *r, uint8_t index, const uint8_t slot[CT_SLOT_BYTES]) {
    if (!r->receiving || index >= r->count) return false;
    uint8_t need = r->need ? r->need : r->count;
    if (r->repairs && index >= need) return false;
    if (r->repairs && (r->flags & (1u << index)) &&
        memcmp(slot + 2, r->buf + (size_t)index * CT_FRAG_BYTES, CT_FRAG_BYTES) != 0) {
        r->flags = 0u;
    }
    bool was_done = r->done;
    r->last_index = (int)index;
    r->flags |= (1u << index);
    memcpy(r->buf + (size_t)index * CT_FRAG_BYTES, slot + 2, CT_FRAG_BYTES);
    uint32_t full = (need >= 32u) ? 0xffffffffu : ((1u << need) - 1u);
    if (r->flags == full) r->done = true;
    return r->done && !was_done;
}

static bool feed_recv(ct_recv_t *r, const uint16_t words[7], const uint8_t slot[CT_SLOT_BYTES]) {
    uint16_t op = words[0] & RFUCMD_MASK;
    if (op == RFUCMD_SEND_BLOCK_INIT) recv_init(r, words[1]);
    else if (op == RFUCMD_SEND_BLOCK) return recv_block(r, (uint8_t)(words[0] & 0x1fu), slot);
    return false;
}

static void send_start(ct_send_t *s, const uint8_t *data, uint16_t size,
                       bool is_lp, bool is_card, bool is_battle_lp) {
    memset(s, 0, sizeof(*s));
    s->active = true;
    s->state = SEND_INIT;
    s->count = frag_count(size);
    if (size > CT_MAX_BLOCK_BYTES) size = CT_MAX_BLOCK_BYTES;
    memcpy(s->data, data, size);
    s->is_link_player = is_lp;
    s->is_card = is_card;
    s->is_battle_lp = is_battle_lp;
}

static void block_words(const ct_send_t *s, uint8_t index, uint16_t words[7]) {
    words[0] = (uint16_t)(RFUCMD_SEND_BLOCK | (index & 0x1fu));
    for (int i = 0; i < 6; i++)
        words[1 + i] = rd16(s->data, (size_t)index * CT_FRAG_BYTES + (size_t)i * 2u);
}

static void send_tick(ct_send_t *s, const ct_recv_t *ack, uint16_t words[7], bool hold) {
    memset(words, 0, 7 * sizeof(uint16_t));
    if (!s->active) return;
    if (s->state == SEND_INIT) {
        s->init_sends++;
        if (ack->receiving && ack->count == s->count) {
            s->state = SEND_STREAM;
            s->index = 0;
        } else {
            words[0] = RFUCMD_SEND_BLOCK_INIT;
            words[1] = s->count;
            words[2] = 1u | OWNER_FLAG;
            return;
        }
    }
    if (s->state == SEND_STREAM) {
        uint8_t index = s->index;
        if (hold && index >= s->count - 1u) return;
        block_words(s, index, words);
        if (index >= s->count - 1u) {
            s->state = SEND_HOLD;
            s->hold_sends = 0;
        } else {
            s->index++;
        }
        return;
    }
    if (s->state == SEND_HOLD) {
        s->hold_sends++;
        uint8_t last = (uint8_t)(s->count - 1u);
        uint32_t full = (s->count >= 32u) ? 0xffffffffu : ((1u << s->count) - 1u);
        if (ack->last_index == (int)last && ack->count == s->count) {
            if (ack->flags == full) {
                s->state = SEND_DONE;
                s->active = false;
                return;
            }
            uint8_t missing[CT_MAX_FRAGS];
            unsigned mlen = 0;
            for (uint8_t i = 0; i < s->count; i++) {
                if (((ack->flags >> i) & 1u) == 0u) missing[mlen++] = i;
            }
            if (mlen > 0u) {
                s->rr = (s->rr + 1u) % mlen;
                block_words(s, missing[s->rr], words);
                return;
            }
        }
        block_words(s, last, words);
    }
}

static void barrier_reset(ct_barrier_t *b) {
    memset(b, 0, sizeof(*b));
    b->mode = BAR_IDLE;
    b->host_count = -1;
    b->burst_for = -1;
}

static void barrier_initiate(ct_barrier_t *b, uint8_t kind) {
    if (b->mode == kind) return;
    b->mode = kind;
    b->initiated = true;
    b->host_count = -1;
    b->since_host = 0;
    b->since_initiate = 0;
    b->burst_for = -1;
}

static bool barrier_want(ct_barrier_t *b, uint16_t words[7]) {
    if (b->mode == BAR_IDLE) return false;
    if (b->burst_for != b->local_count) {
        b->burst_for = b->local_count;
        b->burst_n = 0;
    }
    if (b->burst_n >= BARRIER_EMITS) return false;
    b->burst_n++;
    memset(words, 0, 7 * sizeof(uint16_t));
    words[0] = (b->mode == BAR_STANDBY) ? RFUCMD_READY_EXIT_STANDBY : RFUCMD_READY_CLOSE_LINK;
    words[1] = (uint16_t)b->local_count;
    return true;
}

static uint16_t child_llsf(uint8_t state, uint8_t n, uint8_t phase, uint8_t ack, uint8_t size) {
    return (uint16_t)(((state & 0xfu) << 10) | ((ack & 1u) << 9) |
                      ((n & 3u) << 7) | ((phase & 3u) << 5) | (size & 0x1fu));
}

static void ni_init(ct_ni_t *ni, const uint8_t src[26]) {
    memset(ni, 0, sizeof(*ni));
    ni->header[0] = 1;
    wr16(ni->header, 1, 12);
    ni->header[3] = 26;
    ni->remain = 7;
    if (src) memcpy(ni->src, src, 26);
}

static size_t ni_next(ct_ni_t *ni, uint8_t out[16]) {
    const int payload = 12;
    if (ni->state == 0) {
        int size = ni->remain < payload ? ni->remain : payload;
        wr16(out, 0, child_llsf(LCOM_NI_START, 1, 0, 0, (uint8_t)size));
        memcpy(out + 2, ni->header, (size_t)size);
        ni->state = 1;
        ni->phase = 0;
        for (int i = 0; i < 4; i++) {
            ni->n[i] = 1;
            ni->now[i] = (uint8_t)(payload * i);
        }
        ni->remain = 26;
        return (size_t)(2 + size);
    }
    if (ni->state == 1) {
        while (ni->now[ni->phase] >= 26) ni->phase = (uint8_t)((ni->phase + 1) % 4);
        int off = ni->now[ni->phase];
        int size = (26 - off) < payload ? (26 - off) : payload;
        wr16(out, 0, child_llsf(LCOM_NI, ni->n[ni->phase], ni->phase, 0, (uint8_t)size));
        memcpy(out + 2, ni->src + off, (size_t)size);
        ni->remain -= size;
        ni->now[ni->phase] = (uint8_t)(ni->now[ni->phase] + (payload << 2));
        ni->phase = (uint8_t)((ni->phase + 1) % 4);
        if (ni->remain <= 0) {
            ni->state = 2;
            ni->phase = 0;
        }
        return (size_t)(2 + size);
    }
    if (ni->state == 2) {
        wr16(out, 0, child_llsf(LCOM_NI_END, 0, 0, 0, 0));
        ni->state = 3;
        return 2;
    }
    if (ni->state == 3) {
        wr16(out, 0, child_llsf(LCOM_NULL, 1, 0, 0, 0));
        ni->state = 4;
        return 2;
    }
    return 0;
}

static bool slot_idle(const uint8_t slot[CT_SLOT_BYTES]) {
    for (int i = 0; i < CT_SLOT_BYTES; i++)
        if (slot[i] != 0) return false;
    return true;
}

static void slot_words(const uint8_t slot[CT_SLOT_BYTES], uint16_t out[7]) {
    for (int i = 0; i < 7; i++) out[i] = rd16(slot, (size_t)i * 2u);
}

/* ---- Cable & Child Queues ------------------------------------------------- */

static void cable_push(cable_translator_t *ct, const uint16_t cmd[CT_CMD_WORDS]) {
    if (ct->cq_len >= CT_CABLE_QUEUE) {
        ct_log(ct, "cable queue full, command dropped");
        return;
    }
    memcpy(ct->cq[ct->cq_head], cmd, CT_CMD_WORDS * sizeof(uint16_t));
    ct->cq_head = (ct->cq_head + 1u) % CT_CABLE_QUEUE;
    ct->cq_len++;
}

static void cable_push_cmd(cable_translator_t *ct, uint16_t c0, uint16_t c1, uint16_t c2) {
    if (c0 == CT_LINKCMD_READY_CLOSE_LINK) ct->link_closing = true;
    uint16_t cmd[CT_CMD_WORDS] = {c0, c1, c2, 0, 0, 0, 0, 0};
    cable_push(ct, cmd);
}

static void cable_push_block(cable_translator_t *ct, const uint8_t *data, uint16_t size) {
    cable_push_cmd(ct, CT_LINKCMD_INIT_BLOCK, size, 128u);
    for (uint16_t pos = 0; pos < size; pos = (uint16_t)(pos + (CT_CMD_WORDS - 1) * 2)) {
        uint16_t cmd[CT_CMD_WORDS] = {CT_LINKCMD_CONT_BLOCK, 0, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < CT_CMD_WORDS - 1; i++) {
            uint16_t at = (uint16_t)(pos + i * 2);
            uint8_t lo = at < size ? data[at] : 0u;
            uint8_t hi = (uint16_t)(at + 1u) < size ? data[at + 1u] : 0u;
            cmd[1 + i] = (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
        }
        cable_push(ct, cmd);
    }
}

static void child_queue_push(cable_translator_t *ct, const uint8_t *data, uint16_t size,
                             bool is_lp, bool is_card, bool is_battle_lp) {
    if (ct->child_q_len >= CT_CHILD_QUEUE || size > CT_MAX_BLOCK_BYTES) {
        ct_log(ct, "child block queue full, block dropped");
        return;
    }
    ct_child_block_t *b = &ct->child_queue[ct->child_q_head];
    memset(b, 0, sizeof(*b));
    b->size = size;
    memcpy(b->data, data, size);
    b->is_link_player = is_lp;
    b->is_card = is_card;
    b->is_battle_lp = is_battle_lp;
    ct->child_q_head = (ct->child_q_head + 1u) % CT_CHILD_QUEUE;
    ct->child_q_len++;
}

/* ---- Forward Declarations ------------------------------------------------- */

static void set_link(cable_translator_t *ct, int link);
static void reset_link(cable_translator_t *ct);
static void game_standby(cable_translator_t *ct);

/* ---- LinkPlayer / Session / Barrier Logic --------------------------------- */

static void build_link_player_for_host(const cable_translator_t *ct, uint8_t out[CT_LP_BUFFER_SIZE]) {
    memset(out, 0, CT_LP_BUFFER_SIZE);
    memcpy(out, ct->ruby_lp, CT_LP_BLOCK_SIZE);
    if (ct_dressed(ct)) {
        wr16(out, LP_VERSION_OFFSET, 0x4000u | VERSION_EMERALD);
        out[LP_PROGRESS_OFFSET] = PROGRESS_CLEARED;
        out[LP_PROGRESS_OFFSET + 1] = 0;
        out[LP_PROGRESS_OFFSET + 2] = PROGRESS_CLEARED;
    }
    memset(out + LP_LINK_TYPE_OFFSET, 0, 4);
}

static void due_round(cable_translator_t *ct) {
    ct->battle_round = true;
}

static void start_due_round(cable_translator_t *ct) {
    if (!ct->battle_round || ct->bar.mode != BAR_IDLE || ct->send.active || ct->child_q_len > 0)
        return;
    ct->battle_round = false;
    ct->purpose = PURP_BATTLE;
    barrier_initiate(&ct->bar, BAR_STANDBY);
}

static void deliver_link_player_to_game(cable_translator_t *ct, bool early) {
    if (!ct->have_host_lp || ct->p0_lp_delivered || (!ct->session_ruby_lp && !early)) return;
    uint8_t block[CT_LP_BLOCK_SIZE];
    memcpy(block, ct->host_lp, CT_LP_BLOCK_SIZE);
    if (early) {
        uint16_t type = ct->activity == ACT_BATTLE_SINGLE ? LINKTYPE_SINGLE_BATTLE
                      : ct->activity == ACT_BATTLE_DOUBLE ? LINKTYPE_DOUBLE_BATTLE
                      : LINKTYPE_TRADE_SETUP;
        wr16(block, LP_LINK_TYPE_OFFSET, type);
        wr16(block, LP_LINK_TYPE_OFFSET + 2, 0);
        if (ct_battle(ct)) block[LP_ID_OFFSET] = 0;
    } else {
        memcpy(block + LP_LINK_TYPE_OFFSET, ct->ruby_lp + LP_LINK_TYPE_OFFSET, 4);
    }
    if (!early && ct->bypass_nationally && ct_game_version(ct) == VERSION_EMERALD) {
        if (ct->ruby_lp[LP_PROGRESS_OFFSET] & PROGRESS_LINK_HOENN) {
            block[LP_PROGRESS_OFFSET] = PROGRESS_CLEARED;
            block[LP_PROGRESS_OFFSET + 2] = PROGRESS_CLEARED;
        } else {
            wr16(block, LP_VERSION_OFFSET, 0x4000u | VERSION_EMERALD);
        }
    }
    if (ct_battle(ct) && !early) block[LP_ID_OFFSET] = ct->ruby_lp[LP_ID_OFFSET] ^ 1u;
    cable_push_block(ct, block, CT_LP_BLOCK_SIZE);
    ct->p0_lp_delivered = true;
    ct->ready_at = ct->cable_packets + ct_packets(ct, SESSION_SETTLE_MS);
    if (!ct->card_requested && !ct->room_closed && ct->close_count == 0 && !ct->cancel_return) {
        ct->card_armed = true;
        ct->card_at = ct->cable_packets + ct_packets(ct, CARD_WAIT_MS);
    }
    if (ct->battle_state == BATTLE_RETURNING) {
        ct->battle_state = BATTLE_ROOM;
        ct->exit_key_seen = false;
        ct->host_keys.len = 0;
        ct->keys_active = true;
        due_round(ct);
    }
    if (ct->cancel_return) {
        ct->cancel_return = false;
        ct->room_closed = false;
        ct->exit_key_seen = false;
        ct->keys_active = true;
    }
    ct_log(ct, "leader LinkPlayer delivered to game");
}

static void maybe_start_round0(cable_translator_t *ct) {
    if (ct->round0_started || !ct->lp_send_done || !ct->p0_lp_delivered) return;
    ct->round0_started = true;
    ct->purpose = PURP_ROUND0;
    barrier_initiate(&ct->bar, BAR_STANDBY);
    ct_log(ct, "LinkPlayers exchanged both ways: standby round 0");
}

static bool session_ready(const cable_translator_t *ct) {
    if (ct_battle(ct) && (ct->battle_state == BATTLE_STARTING || ct->battle_state == BATTLE_RETURNING))
        return false;
    return !ct->link_closing && ct->session_ruby_lp && ct->p0_lp_delivered &&
           ct->cable_packets >= ct->ready_at;
}

static void request_from_game(cable_translator_t *ct, uint16_t type) {
    ct->expect = EXPECT_PULL;
    ct->pull_type = type;
    cable_push_cmd(ct, CT_LINKCMD_SEND_BLOCK_REQ, type, 0);
}

static void release_held(cable_translator_t *ct) {
    if (!session_ready(ct)) return;
    if (ct->pending_pull >= 0 && ct->expect != EXPECT_PULL) {
        request_from_game(ct, (uint16_t)ct->pending_pull);
        ct->pending_pull = -1;
    }
    for (unsigned i = 0; i < ct->held_len; i++) {
        cable_push_block(ct, ct->held[i].data, ct->held[i].size);
    }
    ct->held_len = 0;
}

static void request_early_card(cable_translator_t *ct) {
    if (ct->expect != EXPECT_NONE) {
        ct->card_armed = true;
        ct->card_at = ct->cable_packets + ct_packets(ct, CARD_RETRY_MS);
        return;
    }
    ct->card_requested = true;
    ct->expect = EXPECT_CARD;
    cable_push_cmd(ct, CT_LINKCMD_SEND_BLOCK_REQ, 2u, 0u);
    ct_log(ct, "game trainer card requested");
}

static void queue_card(cable_translator_t *ct) {
    child_queue_push(ct, ct->ruby_card, CT_CARD_SIZE, false, true, false);
    ct->card_queued = true;
}

static void host_pull(cable_translator_t *ct, uint16_t type) {
    ct->pull_at = ct->host_frames;
    if (type == 2u && ct->card_requested) {
        if (ct->card_queued) return;
        if (ct->have_ruby_card) queue_card(ct);
        else ct->card_pull_waiting = true;
        return;
    }
    if (!ct->lp_sent_to_host && type <= 1u) {
        if (!ct->have_ruby_lp) {
            ct->lp_pull_waiting = true;
            return;
        }
        uint8_t lp_buf[CT_LP_BUFFER_SIZE];
        build_link_player_for_host(ct, lp_buf);
        child_queue_push(ct, lp_buf, CT_LP_BUFFER_SIZE, true, false, false);
        ct->lp_sent_to_host = true;
        return;
    }
    if (ct->expect == EXPECT_PULL || ct->pending_pull >= 0) return;
    if (ct->child_q_len > 0 || (ct->send.active && ct->send.state != SEND_HOLD)) return;
    if (!session_ready(ct)) {
        ct->pending_pull = (int)type;
        return;
    }
    request_from_game(ct, type);
}

static void host_battle_link_player(cable_translator_t *ct, const uint8_t *data) {
    uint8_t out[LINK_PLAYER_SIZE];
    memcpy(out, ct->ruby_lp + 16, LINK_PLAYER_SIZE);
    if (ct_dressed(ct)) {
        wr16(out, 0, 0x4000u | VERSION_EMERALD);
        out[0x10] = PROGRESS_CLEARED;
        out[0x11] = 0;
        out[0x12] = PROGRESS_CLEARED;
    }
    wr16(out, 0x14, LINKTYPE_BATTLE);
    out[0x16] = 0;
    out[0x17] = 0;
    out[0x18] = data[0x18] ^ 1u;
    out[0x19] = 0;
    child_queue_push(ct, out, LINK_PLAYER_SIZE, false, false, true);
    if (ct->battle_state == BATTLE_ROOM) ct->battle_state = BATTLE_STARTING;
    ct->keys_active = false;
}

static void host_block(cable_translator_t *ct, uint8_t count, const uint8_t *data) {
    if (ct_battle(ct) && count == frag_count(LINK_PLAYER_SIZE) &&
        data[1] == 0x40 && data[0] >= 1 && data[0] <= 5) {
        host_battle_link_player(ct, data);
        return;
    }
    uint16_t size = ct_battle_blocks(ct) ? (uint16_t)(count * CT_FRAG_BYTES) : size_from_count(count);
    if (count == 17 && !ct->have_host_lp && memcmp(data, kMagic, 14) == 0) {
        memcpy(ct->host_lp, data, CT_LP_BLOCK_SIZE);
        ct->have_host_lp = true;
        ct_log(ct, "leader LinkPlayer received");
        deliver_link_player_to_game(ct, false);
        maybe_start_round0(ct);
        return;
    }
    if (!ct_battle_blocks(ct) && count == 2) {
        if (rd16(data, 0) == 0xeebbu) ct->cancel_pending = true;
    }
    if (!session_ready(ct)) {
        if (ct->held_len < CT_HELD_BLOCKS && size <= CT_MAX_BLOCK_BYTES) {
            ct_held_block_t *h = &ct->held[ct->held_len++];
            h->size = size;
            memcpy(h->data, data, size);
        }
        return;
    }
    cable_push_block(ct, data, size);
}

static void game_block(cable_translator_t *ct, uint16_t size, const uint8_t *data) {
    if (ct->expect == EXPECT_LINK_PLAYER && size >= CT_LP_BLOCK_SIZE) {
        bool first = !ct->have_ruby_lp;
        memcpy(ct->ruby_lp, data, CT_LP_BLOCK_SIZE);
        ct->have_ruby_lp = true;
        uint16_t type = rd16(data, LP_LINK_TYPE_OFFSET);
        uint8_t chosen = type == LINKTYPE_SINGLE_BATTLE ? ACT_BATTLE_SINGLE
                       : type == LINKTYPE_DOUBLE_BATTLE ? ACT_BATTLE_DOUBLE
                       : ACT_TRADE;
        if (!ct_joined(ct)) {
            ct->host_not_ready = false;
            ct->activity = chosen;
            ct->battle_state = BATTLE_ROOM;
        } else if (ct->hold_join && first) {
            ct->battle_state = BATTLE_ROOM;
        }
        if (ct->battle_state == BATTLE_STARTING && type == LINKTYPE_BATTLE) {
            ct->battle_state = BATTLE_FIGHTING;
        }
        ct->session_ruby_lp = true;
        ct->expect = EXPECT_NONE;
        ct_log(ct, "game LinkPlayer received");
        deliver_link_player_to_game(ct, false);
        if (ct->lp_pull_waiting && !ct->lp_sent_to_host && ct_joined(ct)) {
            ct->lp_pull_waiting = false;
            uint8_t lp_buf[CT_LP_BUFFER_SIZE];
            build_link_player_for_host(ct, lp_buf);
            child_queue_push(ct, lp_buf, CT_LP_BUFFER_SIZE, true, false, false);
            ct->lp_sent_to_host = true;
        }
        maybe_start_round0(ct);
        return;
    }
    if (ct->expect == EXPECT_CARD && size >= CT_CARD_SIZE) {
        memset(ct->ruby_card, 0, CT_CARD_SIZE);
        if (ct_dressed(ct)) {
            memcpy(ct->ruby_card, data, CARD_VERSION_OFFSET);
            ct->ruby_card[CARD_VERSION_OFFSET] = VERSION_EMERALD;
        } else {
            memcpy(ct->ruby_card, data, CT_CARD_SIZE);
        }
        ct->have_ruby_card = true;
        ct->expect = EXPECT_NONE;
        ct_log(ct, "game trainer card received");
        if (ct->card_pull_waiting) {
            ct->card_pull_waiting = false;
            queue_card(ct);
        }
        return;
    }
    uint8_t block[CT_MAX_BLOCK_BYTES];
    memset(block, 0, sizeof(block));
    uint16_t use = size;
    bool card = false;
    if (ct->expect == EXPECT_PULL) {
        card = (ct->pull_type == 2u);
        use = size_from_request(ct->pull_type);
        ct->expect = EXPECT_NONE;
    }
    uint16_t copy_n = size < CT_MAX_BLOCK_BYTES ? size : CT_MAX_BLOCK_BYTES;
    memcpy(block, data, copy_n);
    if (card && ct_dressed(ct)) {
        memset(block + CARD_VERSION_OFFSET, 0, CT_MAX_BLOCK_BYTES - CARD_VERSION_OFFSET);
        block[CARD_VERSION_OFFSET] = VERSION_EMERALD;
    }
    child_queue_push(ct, block, use, false, false, false);
}

static void game_standby(cable_translator_t *ct) {
    if (ct->cancel_return) {
        ct->cancel_return = false;
        ct->room_closed = false;
        ct->exit_key_seen = false;
        ct->keys_active = true;
        cable_push_cmd(ct, CT_LINKCMD_READY_EXIT_STANDBY, 0, 0);
        return;
    }
    if (ct->card_requested && !ct->card_send_done && !ct->room_closed) {
        ct->pending_game_standby = true;
        return;
    }
    ct->purpose = PURP_GAME_STANDBY;
    barrier_initiate(&ct->bar, BAR_STANDBY);
}

static void flush_pending_standby(cable_translator_t *ct) {
    if (ct->pending_game_standby && ct->card_send_done && ct->bar.mode == BAR_IDLE) {
        ct->pending_game_standby = false;
        game_standby(ct);
    }
}

static void refuse_game(cable_translator_t *ct) {
    uint8_t block[CT_LP_BLOCK_SIZE];
    memcpy(block, ct->ruby_lp, CT_LP_BLOCK_SIZE);
    wr16(block, LP_LINK_TYPE_OFFSET, (uint16_t)(rd16(ct->ruby_lp, LP_LINK_TYPE_OFFSET) ^ 0xffffu));
    block[LP_ID_OFFSET] = 0;
    cable_push_block(ct, block, CT_LP_BLOCK_SIZE);
    ct->p0_lp_delivered = true;
    ct->refusing = true;
    ct->have_ruby_lp = false;
    ct_log(ct, "Switch cannot link with Ruby/Sapphire yet: refusing");
}

static void exit_close_passed(cable_translator_t *ct) {
    ct_log(ct, "room exit complete: closing wireless link");
    cable_push_cmd(ct, CT_LINKCMD_READY_CLOSE_LINK, 0, 0);
    if (ct->cb.disconnect_room) ct->cb.disconnect_room(ct->cb.ctx);
    reset_link(ct);
    set_link(ct, -1);
    ct->have_ruby_lp = false;
    ct->group_seen = false;
    ct->rooms_mask = 0;
    ct->rooms_count = 0;
    ct->several_rooms = false;
    ct->join_allowed = !ct->hold_join;
    ct->close_count = 0;
    ct->room_closed = false;
    ct->cancel_pending = false;
    ct->cancel_close = false;
    ct->cancel_return = false;
    ct->exit_key_seen = false;
    ct->host_closed_seen = false;
    ct->purpose = PURP_NONE;
}

static void battle_close(cable_translator_t *ct) {
    cable_push_cmd(ct, CT_LINKCMD_READY_CLOSE_LINK, 0, 0);
    ct->keys_active = false;
    if (ct->battle_state == BATTLE_ROOM || ct->battle_state == BATTLE_STARTING) {
        ct->battle_state = BATTLE_STARTING;
    } else {
        ct->battle_state = BATTLE_RETURNING;
        due_round(ct);
    }
}

static void game_close(cable_translator_t *ct) {
    if (ct->refusing) {
        ct->refusing = false;
        cable_push_cmd(ct, CT_LINKCMD_READY_CLOSE_LINK, 0, 0);
        return;
    }
    if (ct_battle(ct) && !(ct->exit_key_seen && ct->battle_state == BATTLE_ROOM)) {
        battle_close(ct);
        return;
    }
    if (ct->exit_key_seen && !ct->cancel_pending && !ct->room_closed) {
        ct->keys_active = false;
        ct->purpose = PURP_EXIT_CLOSE;
        if (ct->host_closed_seen) exit_close_passed(ct);
        else barrier_initiate(&ct->bar, BAR_CLOSE);
        return;
    }
    ct->keys_active = false;
    ct->room_closed = true;
    ct->purpose = PURP_GAME_CLOSE;
    ct->cancel_close = ct->cancel_pending;
    ct->cancel_pending = false;
    ct->close_rounds_left = (ct->close_count % 2 == 0) ? 2 : 1;
    if (ct->cancel_close) {
        ct->close_rounds_left = 2;
        ct->close_count = 0;
    } else {
        ct->close_count++;
    }
    barrier_initiate(&ct->bar, BAR_STANDBY);
}

static void round_passed(cable_translator_t *ct) {
    switch (ct->purpose) {
    case PURP_EXIT_CLOSE:
        exit_close_passed(ct);
        break;
    case PURP_GAME_STANDBY:
        if (!ct->room_closed) ct->keys_active = true;
        ct->purpose = PURP_NONE;
        cable_push_cmd(ct, CT_LINKCMD_READY_EXIT_STANDBY, 0, 0);
        break;
    case PURP_GAME_CLOSE:
        if (ct->close_rounds_left > 1) {
            ct->close_rounds_left--;
            barrier_initiate(&ct->bar, BAR_STANDBY);
        } else {
            ct->close_rounds_left = 0;
            ct->purpose = PURP_NONE;
            cable_push_cmd(ct, CT_LINKCMD_READY_CLOSE_LINK, 0, 0);
            if (ct->cancel_close) {
                ct->cancel_close = false;
                ct->cancel_return = true;
            }
        }
        break;
    case PURP_BATTLE:
        ct->purpose = PURP_NONE;
        if (ct->bar.timed_out) due_round(ct);
        break;
    default:
        ct->purpose = PURP_NONE;
        break;
    }
    ct->bar.timed_out = false;
    flush_pending_standby(ct);
}

static bool barrier_host_standby(cable_translator_t *ct, int count) {
    ct_barrier_t *b = &ct->bar;
    b->since_host = 0;
    int prev = b->host_count;
    b->host_count = count;
    if (b->initiated && b->mode == BAR_STANDBY) {
        if (count == b->local_count) {
            b->local_count++;
            b->rounds++;
            b->mode = BAR_IDLE;
            b->initiated = false;
            return true;
        }
        return false;
    }
    if (count < b->local_count) return false;
    if (b->mode != BAR_STANDBY) {
        b->mode = BAR_STANDBY;
        b->initiated = false;
    } else if (prev >= 0 && count != prev) {
        b->rounds++;
    }
    b->local_count = count;
    b->since_initiate = 0;
    return false;
}

static void barrier_host_close(cable_translator_t *ct, int count) {
    ct_barrier_t *b = &ct->bar;
    b->since_host = 0;
    b->host_count = count;
    b->local_count = count;
    if (b->mode != BAR_CLOSE) {
        b->mode = BAR_CLOSE;
        b->initiated = false;
    }
}

static bool barrier_observe(cable_translator_t *ct, bool saw_barrier) {
    ct_barrier_t *b = &ct->bar;
    if (b->mode == BAR_CLOSE && b->initiated) {
        if (b->since_initiate && b->since_initiate % 60 == 0) b->burst_n = 0;
        if (++b->since_initiate > 300) {
            b->mode = BAR_IDLE;
            b->initiated = false;
            return true;
        }
        return false;
    }
    if (b->mode != BAR_STANDBY) return false;
    if (saw_barrier) {
        b->since_host = 0;
        b->since_initiate = 0;
        return false;
    }
    b->since_host++;
    if (b->initiated) {
        if (b->since_initiate && b->since_initiate % 60 == 0) b->burst_n = 0;
        ++b->since_initiate;
    } else if (b->since_host > IDLE_TIMEOUT) {
        b->local_count++;
        b->rounds++;
        b->mode = BAR_IDLE;
        return true;
    }
    return false;
}

/* ---- Wireless Side -------------------------------------------------------- */

static void build_game_data(const cable_translator_t *ct, uint8_t out[26]) {
    memset(out, 0, 26);
    wr16(out, 0, 2u);
    out[12] = (uint8_t)(ct->activity | 0x80u);
    if (!ct->have_ruby_lp) {
        wr16(out, 2, (uint16_t)(2u | COMPAT_CAN_LINK_NAT | (1u << 8) | (1u << 9) | (VERSION_FIRE_RED << 10)));
        memcpy(out + 17, kPlaceholderName, sizeof(kPlaceholderName));
        return;
    }
    uint8_t version = ct_dressed(ct) ? VERSION_EMERALD : ct_game_version(ct);
    wr16(out, 2, (uint16_t)(2u | COMPAT_CAN_LINK_NAT | (1u << 8) | (1u << 9) | ((uint16_t)version << 10)));
    wr16(out, 4, rd16(ct->ruby_lp, LP_TRAINER_ID_OFFSET));
    int i = 0;
    for (; i < 7 && ct->ruby_lp[LP_NAME_OFFSET + i] != 0xffu; i++)
        out[17 + i] = ct->ruby_lp[LP_NAME_OFFSET + i];
    out[17 + i] = 0xffu;
}

static void air_send(cable_translator_t *ct, const uint8_t *payload, size_t len) {
    if (ct->cb.send_frame) ct->cb.send_frame(ct->cb.ctx, payload, len);
    ct->child_frames++;
}

static void set_link(cable_translator_t *ct, int link) {
    bool was = (ct->link == AIR_UNI);
    ct->link = link;
    bool now = (ct->link == AIR_UNI);
    if (was != now && ct->cb.on_linked) ct->cb.on_linked(ct->cb.ctx, now);
}

static void reset_link(cable_translator_t *ct) {
    ct->have_host_lp = false;
    memset(ct->host_lp, 0, sizeof(ct->host_lp));
    ct->held_len = 0;
    ct->pending_pull = -1;
    ct->tag = 0;
    ct->key_count = 0;
    recv_reset(&ct->rx0);
    recv_reset(&ct->rx1);
    ct->repair_type = -1;
    ct->repeat_due.valid = false;
    memset(&ct->send, 0, sizeof(ct->send));
    ct->child_q_head = ct->child_q_tail = ct->child_q_len = 0;
    barrier_reset(&ct->bar);
    ct->lp_sent_to_host = false;
    ct->lp_send_done = false;
    ct->lp_pull_waiting = false;
    ct->card_armed = false;
    ct->card_requested = false;
    ct->have_ruby_card = false;
    ct->card_queued = false;
    ct->card_pull_waiting = false;
    ct->card_send_done = false;
    ct->pending_game_standby = false;
    ct->round0_started = false;
    ct->keys_active = false;
    ct->battle_round = false;
    ct->battle_state = BATTLE_ROOM;
    ct->ruby_keys.len = 0;
    ct->host_keys.len = 0;
    ct->last_host_key_count = -1;
    ct->purpose = PURP_NONE;
    ct->host_frames = 0;
    ct->child_frames = 0;
    ct->silent_frames = 0;
}

static void start_search(cable_translator_t *ct) {
    set_link(ct, AIR_SEARCH);
    ct->link_frames = 0;
    ct_log(ct, "looking for Switch trade group");
}

static void choose_slot(cable_translator_t *ct, uint16_t words[7]) {
    memset(words, 0, 7 * sizeof(uint16_t));
    start_due_round(ct);
    if (barrier_want(&ct->bar, words)) return;
    if (ct->bar.mode != BAR_IDLE) return;
    if (ct->repair_type >= 0) {
        words[0] = RFUCMD_SEND_BLOCK_REQ;
        words[1] = (uint16_t)ct->repair_type;
        ct->repair_type = -1;
        return;
    }
    if (!ct->send.active && ct->child_q_len > 0) {
        const ct_child_block_t *blk = &ct->child_queue[ct->child_q_tail];
        send_start(&ct->send, blk->data, blk->size, blk->is_link_player,
                   blk->is_card, blk->is_battle_lp);
        ct->child_q_tail = (ct->child_q_tail + 1u) % CT_CHILD_QUEUE;
        ct->child_q_len--;
        recv_reset(&ct->rx1);
    }
    if (ct->send.active) {
        bool was_lp = ct->send.is_link_player;
        bool was_card = ct->send.is_card;
        bool was_blp = ct->send.is_battle_lp;
        bool hold = !ct_battle_blocks(ct) && ct->rx0.receiving && !ct->rx0.done &&
                    ct->rx0.repairs < REPAIRS_MAX;
        send_tick(&ct->send, &ct->rx1, words, hold);
        if (!ct->send.active && was_card) {
            ct->card_send_done = true;
            ct_log(ct, "trainer card acked by Switch");
            flush_pending_standby(ct);
        } else if (!ct->send.active && was_lp) {
            ct->lp_send_done = true;
            ct_log(ct, "LinkPlayer acked by Switch");
            maybe_start_round0(ct);
        } else if (!ct->send.active && was_blp) {
            due_round(ct);
        }
        if (words[0]) return;
    }
    if (ct->keys_active) {
        words[0] = RFUCMD_SEND_HELD_KEYS;
        words[1] = (uint16_t)(((uint16_t)(ct->key_count++ & 0xffu) << 8) | key_queue_pop(&ct->ruby_keys));
    }
}

static void send_uni(cable_translator_t *ct, uint16_t words[7]) {
    uint8_t frame[2 + CT_SLOT_BYTES];
    if (words[0]) {
        words[0] = (uint16_t)(words[0] | ((uint16_t)ct->tag << 5));
        ct->tag = (uint8_t)((ct->tag + 1u) & 7u);
    }
    wr16(frame, 0, (uint16_t)((LCOM_UNI << 10) | CT_SLOT_BYTES));
    for (int i = 0; i < 7; i++) wr16(frame, (size_t)(2 + i * 2), words[i]);
    air_send(ct, frame, sizeof(frame));
}

static void push_host_key(cable_translator_t *ct, uint8_t code) {
    key_runs_push(&ct->host_keys, code);
    if (ct->keys_active) ct->key_pushes++;
}

static uint8_t host_key(cable_translator_t *ct) {
    if (++ct->key_pops >= KEY_RATE_WINDOW) {
        double ratio = (double)ct->key_pushes / (double)ct->key_pops;
        if (ratio < 1.0) ratio = 1.0;
        if (ratio > 3.0) ratio = 3.0;
        ct->key_step = ratio;
        ct->key_pushes = 0;
        ct->key_pops = 0;
    }
    return key_runs_pop(&ct->host_keys, ct->key_step);
}

static void handle_host_frame(cable_translator_t *ct, const uint8_t *data, size_t len) {
    ct->host_frames++;
    if (len < 3u) {
        if (ct->link == AIR_NI && ct->ni.state < 4) {
            uint8_t out[16];
            size_t n = ni_next(&ct->ni, out);
            if (n) air_send(ct, out, n);
        }
        return;
    }
    uint32_t header = (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16);
    uint8_t state = (uint8_t)((header >> 14) & 0xfu);
    uint8_t ack   = (uint8_t)((header >> 13) & 1u);
    uint8_t n     = (uint8_t)((header >> 11) & 3u);
    uint8_t phase = (uint8_t)((header >> 9) & 3u);

    if (state != LCOM_UNI) {
        if (ct->link != AIR_NI) return;
        uint8_t out[16];
        size_t out_n = 0;
        if (ct->ni.state < 4) {
            out_n = ni_next(&ct->ni, out);
        } else if (!ack && (state == LCOM_NI_START || state == LCOM_NI || state == LCOM_NI_END)) {
            wr16(out, 0, child_llsf(state, n, phase, 1, 0));
            out_n = 2;
        }
        if (out_n) air_send(ct, out, out_n);
        return;
    }

    if (len < CT_HOST_FRAME_BYTES) return;
    if (ct->link == AIR_NI) {
        if (ct->ni.state < 4) return;
        set_link(ct, AIR_UNI);
        ct_log(ct, "wireless link UP with Switch");
    }

    const uint8_t *slot0 = data + 3;
    const uint8_t *slot1 = data + 3 + CT_SLOT_BYTES;
    bool saw_barrier = false;

    if (!slot_idle(slot0)) {
        uint16_t words0[7];
        slot_words(slot0, words0);
        uint16_t op = words0[0] & RFUCMD_MASK;
        switch (op) {
        case RFUCMD_SEND_BLOCK_REQ:
            host_pull(ct, words0[1]);
            break;
        case RFUCMD_SEND_BLOCK_INIT:
        case RFUCMD_SEND_BLOCK: {
            int req_t = request_type_from_count(words0[1]);
            if (op == RFUCMD_SEND_BLOCK_INIT && (!ct->rx0.receiving || ct->rx0.done) &&
                !ct_battle_blocks(ct) && req_t >= 0 &&
                (ct->host_frames - ct->pull_at) > PULL_WITH_BLOCK_FR) {
                host_pull(ct, (uint16_t)req_t);
            }
            bool whole = feed_recv(&ct->rx0, words0, slot0);
            ct->rx0.heard_at = ct->host_frames;
            if (whole) {
                uint8_t count = ct->rx0.need ? ct->rx0.need : ct->rx0.count;
                size_t byte_len = (size_t)count * CT_FRAG_BYTES;
                ct_repeat_due_t prev_rep = ct->repeat_due;
                if (ct->rx0.repairs) {
                    int rt = repair_type_for(count);
                    if (rt >= 0) {
                        ct->repeat_due.valid = true;
                        ct->repeat_due.count = kReqFrags[rt];
                        ct->repeat_due.until = ct->host_frames + REPEAT_FRAMES;
                        memcpy(ct->repeat_due.data, ct->rx0.buf, byte_len);
                    } else {
                        ct->repeat_due.valid = false;
                    }
                } else {
                    ct->repeat_due.valid = false;
                }
                bool is_dup_repair = prev_rep.valid &&
                                     ct->host_frames <= prev_rep.until &&
                                     ct->rx0.count == prev_rep.count &&
                                     !ct->rx0.repairs &&
                                     memcmp(prev_rep.data, ct->rx0.buf, byte_len) == 0;
                if (is_dup_repair) {
                    ct->repeat_due.valid = false;
                } else {
                    host_block(ct, count, ct->rx0.buf);
                }
                ct->rx0.receiving = false;
                ct->rx0.done = false;
                ct->rx0.flags = 0;
            }
            break;
        }
        case RFUCMD_SEND_HELD_KEYS:
            if (ct->last_host_key_count != (int)(words0[1] >> 8)) {
                ct->last_host_key_count = (int)(words0[1] >> 8);
                uint8_t k = (uint8_t)(words0[1] & 0xffu);
                push_host_key(ct, k);
                if (k == KEY_EXIT_ROOM) ct->exit_key_seen = true;
            }
            break;
        case RFUCMD_READY_EXIT_STANDBY:
            saw_barrier = true;
            if (barrier_host_standby(ct, (int)words0[1])) round_passed(ct);
            break;
        case RFUCMD_READY_CLOSE_LINK:
            saw_barrier = true;
            barrier_host_close(ct, (int)words0[1]);
            ct->host_closed_seen = true;
            if (ct->purpose == PURP_EXIT_CLOSE) exit_close_passed(ct);
            break;
        case RFUCMD_DISCONNECT:
            ct_log(ct, "Switch sent DISCONNECT");
            break;
        default:
            break;
        }
    }

    if (!slot_idle(slot1)) {
        uint16_t words1[7];
        slot_words(slot1, words1);
        feed_recv(&ct->rx1, words1, slot1);
    }

    if (!ct_battle_blocks(ct) && ct->rx0.receiving && !ct->rx0.done) {
        uint8_t need_c = ct->rx0.need ? ct->rx0.need : ct->rx0.count;
        int rt = repair_type_for(need_c);
        if (rt >= 0 && ct->rx0.repairs < REPAIRS_MAX &&
            (ct->host_frames - ct->rx0.heard_at) >= REPAIR_QUIET_FRAMES) {
            if (!ct->rx0.need) ct->rx0.need = ct->rx0.count;
            ct->rx0.repairs++;
            ct->rx0.heard_at = ct->host_frames;
            ct->repair_type = rt;
            ct_log(ct, "Switch block stopped short: requesting repeat");
        }
    }

    if (barrier_observe(ct, saw_barrier)) round_passed(ct);
    if (ct->link != AIR_UNI) return;

    uint16_t out[7];
    choose_slot(ct, out);
    send_uni(ct, out);
}

/* ---- Public API ----------------------------------------------------------- */

void ct_init(cable_translator_t *ct, const ct_callbacks_t *cb,
             bool hold_join, int packet_ms, bool bypass_nationally) {
    memset(ct, 0, sizeof(*ct));
    if (cb) ct->cb = *cb;
    ct->hold_join = hold_join;
    ct->packet_ms = packet_ms > 0 ? packet_ms : CT_CABLE_PACKET_MS;
    ct->join_allowed = !hold_join;
    ct->bypass_nationally = bypass_nationally;
    ct->link = -1;
    ct->repair_type = -1;
    ct->pull_at = -1000000;
    ct->pending_pull = -1;
    ct->last_host_key_count = -1;
    ct->key_step = 1.5;
    ct->activity = ACT_TRADE;
    ct->battle_state = BATTLE_ROOM;
    barrier_reset(&ct->bar);
    recv_reset(&ct->rx0);
    recv_reset(&ct->rx1);
    ni_init(&ct->ni, NULL);
}

void ct_cable_reset(cable_translator_t *ct) {
    ct->join_allowed = true;
    ct->link_closing = false;
    ct->cable_packets = 0;
    ct->ready_at = 0;
    ct->announced = false;
    ct->expect = EXPECT_NONE;
    ct->session_ruby_lp = false;
    ct->p0_lp_delivered = false;
    ct->lp_early_wait = 0;
    ct->rx_size = 0;
    ct->rx_pos = 0;
    ct->cq_head = ct->cq_tail = ct->cq_len = 0;
    ct->sessions++;
}

void ct_board_frame(cable_translator_t *ct, uint32_t type, uint32_t header,
                    const uint8_t *frame, size_t frame_len) {
    if (type == CT_RFU1_BROADCAST) {
        if (ct->link != AIR_SEARCH || frame_len < 36u) return;
        uint32_t occupied = (header >> 16) & 1u;
        uint32_t word3 = ((uint32_t)frame[24] << 24) | ((uint32_t)frame[25] << 16) |
                         ((uint32_t)frame[26] << 8) | (uint32_t)frame[27];
        uint8_t room = (uint8_t)(word3 & 0x7fu);
        if (occupied) return;
        if (ct->hold_join && !ct->have_ruby_lp) {
            if (room != ACT_TRADE && room != ACT_BATTLE_SINGLE && room != ACT_BATTLE_DOUBLE) return;
            uint32_t bit = 1u << room;
            if ((ct->rooms_mask & bit) == 0u) {
                ct->rooms_mask |= bit;
                ct->rooms_count++;
            }
            if (ct->rooms_count > 1u) {
                if (!ct->several_rooms) {
                    ct->several_rooms = true;
                    ct->group_seen = false;
                    if (ct->cb.on_linked) ct->cb.on_linked(ct->cb.ctx, ct_is_linked(ct));
                }
                return;
            }
            ct->activity = room;
        } else if (room != ct->activity) {
            return;
        }
        uint16_t compat = (uint16_t)((uint16_t)frame[13] | ((uint16_t)frame[12] << 8));
        bool ready = ct_battle(ct) || !ct_dressed(ct) || ct->bypass_nationally ||
                     ((compat & COMPAT_CAN_LINK_NAT) != 0u);
        if (ready != !ct->host_not_ready) {
            ct->host_not_ready = !ready;
            if (ct->cb.on_linked) ct->cb.on_linked(ct->cb.ctx, ct_is_linked(ct));
        }
        if (!ready) return;
        ct->host_id = (uint16_t)(header & 0xffffu);
        if (!ct->join_allowed) {
            if (!ct->group_seen) {
                ct->group_seen = true;
                if (ct->cb.on_linked) ct->cb.on_linked(ct->cb.ctx, ct_is_linked(ct));
            }
            return;
        }
        ct_log(ct, "Switch group found: joining");
        set_link(ct, AIR_CONNECTING);
        ct->link_frames = 0;
        ct->connect_frames = 0;
        if (ct->cb.connect_room) ct->cb.connect_room(ct->cb.ctx, ct->host_id);
        return;
    }
    if (type == CT_RFU1_CONNECT_ACK) {
        if (ct->link != AIR_CONNECTING) return;
        ct_log(ct, "Switch let us in: NI name exchange");
        uint8_t src[26];
        build_game_data(ct, src);
        reset_link(ct);
        ni_init(&ct->ni, src);
        set_link(ct, AIR_NI);
        ct->link_frames = 0;
        return;
    }
    if (type == CT_RFU1_DISCONNECT) {
        ct_log(ct, "disconnected from Switch");
        if (ct->link == AIR_NI || ct->link == AIR_UNI) {
            reset_link(ct);
            start_search(ct);
        }
        return;
    }
    if (type == CT_RFU1_HOST_SEND && (ct->link == AIR_NI || ct->link == AIR_UNI)) {
        if (frame_len < 12u) return;
        uint32_t w2 = ((uint32_t)frame[8] << 24) | ((uint32_t)frame[9] << 16) |
                      ((uint32_t)frame[10] << 8) | (uint32_t)frame[11];
        size_t len = (size_t)(w2 & 0x7fu);
        if (len > 92u) len = 92u;
        if (12u + len > frame_len) len = frame_len - 12u;
        if (len == 0u) return;
        ct->silent_frames = 0;
        handle_host_frame(ct, frame + 12, len);
    }
}

void ct_game_command(cable_translator_t *ct, const uint16_t cmd[CT_CMD_WORDS]) {
    switch (cmd[0]) {
    case CT_LINKCMD_INIT_BLOCK:
        ct->rx_size = cmd[1] <= CT_MAX_BLOCK_BYTES ? cmd[1] : 0u;
        ct->rx_pos = 0;
        break;
    case CT_LINKCMD_CONT_BLOCK:
        if (ct->rx_size) {
            for (int i = 0; i < CT_CMD_WORDS - 1; i++) {
                uint16_t at = (uint16_t)(ct->rx_pos + i * 2);
                if (at + 1u < CT_MAX_BLOCK_BYTES) wr16(ct->rx_buf, at, cmd[1 + i]);
            }
            ct->rx_pos = (uint16_t)(ct->rx_pos + (CT_CMD_WORDS - 1) * 2);
            if (ct->rx_pos >= ct->rx_size) {
                uint16_t sz = ct->rx_size;
                ct->rx_size = 0;
                game_block(ct, sz, ct->rx_buf);
            }
        }
        break;
    case CT_LINKCMD_SEND_HELD_KEYS: {
        uint8_t k = (uint8_t)(cmd[1] & 0xffu);
        key_queue_push(&ct->ruby_keys, k);
        if (k == KEY_EXIT_ROOM) ct->exit_key_seen = true;
        break;
    }
    case CT_LINKCMD_READY_EXIT_STANDBY:
        game_standby(ct);
        break;
    case CT_LINKCMD_READY_CLOSE_LINK:
        game_close(ct);
        break;
    default:
        break;
    }
}

bool ct_next_command(cable_translator_t *ct, uint16_t out_cmd[CT_CMD_WORDS]) {
    ct->cable_packets++;
    if (ct->host_not_ready && ct->session_ruby_lp && !ct->p0_lp_delivered && !ct_joined(ct))
        refuse_game(ct);
    if (ct->held_len > 0 || ct->pending_pull >= 0) release_held(ct);
    if (ct->card_armed && ct->cable_packets >= ct->card_at) {
        ct->card_armed = false;
        request_early_card(ct);
    }
    if (!ct->announced && ct->cable_packets > ct_packets(ct, ANNOUNCE_MS)) {
        ct->announced = true;
        ct->expect = EXPECT_LINK_PLAYER;
        ct->lp_early_wait = 0;
        memset(out_cmd, 0, CT_CMD_WORDS * sizeof(uint16_t));
        out_cmd[0] = CT_LINKCMD_SEND_LINK_TYPE;
        out_cmd[1] = LINKTYPE_TRADE_SETUP;
        return true;
    }
    if (ct->hold_join && ct->expect == EXPECT_LINK_PLAYER && ct->have_host_lp &&
        !ct->session_ruby_lp && !ct->p0_lp_delivered &&
        ++ct->lp_early_wait > ct_packets(ct, LP_EARLY_MS)) {
        deliver_link_player_to_game(ct, true);
    }
    if (ct->cq_len > 0) {
        memcpy(out_cmd, ct->cq[ct->cq_tail], CT_CMD_WORDS * sizeof(uint16_t));
        ct->cq_tail = (ct->cq_tail + 1u) % CT_CABLE_QUEUE;
        ct->cq_len--;
        return true;
    }
    if (ct->keys_active) {
        memset(out_cmd, 0, CT_CMD_WORDS * sizeof(uint16_t));
        out_cmd[0] = CT_LINKCMD_SEND_HELD_KEYS;
        out_cmd[1] = host_key(ct);
        return true;
    }
    return false;
}

void ct_frame(cable_translator_t *ct) {
    if (ct->link < 0 && (ct->have_ruby_lp || ct->hold_join)) start_search(ct);
    if (ct->link == AIR_CONNECTING && ++ct->connect_frames > 8 * 60) {
        ct_log(ct, "Switch did not answer join: retrying");
        start_search(ct);
    }
    if (ct->link == AIR_NI && ct->host_frames == 0 && ct->ni.state == 0 &&
        (++ct->link_frames % 8 == 0)) {
        ct_ni_t clone = ct->ni;
        uint8_t out[16];
        size_t n = ni_next(&clone, out);
        if (n) air_send(ct, out, n);
    }
    if (ct->link == AIR_NI || ct->link == AIR_UNI) {
        if (++ct->silent_frames > HOST_SILENT_FRAMES) {
            ct_log(ct, "Switch went quiet");
            reset_link(ct);
            if (ct->cb.disconnect_room) ct->cb.disconnect_room(ct->cb.ctx);
            start_search(ct);
        }
    }
}

bool ct_is_linked(const cable_translator_t *ct) {
    return ct->link == AIR_UNI;
}
