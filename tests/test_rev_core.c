#include "native_rev_core.h"
#include "rfu_reliable.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { ADV = 1, JOIN, JOINED, PAYLOAD, LEAVE };
enum { BROADCAST, REQUEST, ACCEPT, REFUSE, DISCONNECT, PARENT, CHILD, HEARTBEAT };

static const uint8_t kBssid[6] = {2, 0x47, 0x52, 0x52, 0x46, 0x55};
static const uint8_t kEspMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
static const uint8_t kDsMac[6]  = {0x00, 0x09, 0xbf, 0xaa, 0xbb, 0xcc};

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[3] | ((uint32_t)p[2] << 8) |
           ((uint32_t)p[1] << 16) | ((uint32_t)p[0] << 24);
}
static void wle32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void wbe32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[3 - i] = (uint8_t)(v >> (8 * i));
}

static void make_trade_beacon(uint8_t b[24], uint8_t activity, bool good_sum) {
    memset(b, 0, 24);
    b[0] = 2; b[1] = 0;
    b[2] = 0x81; b[3] = 0x13;
    b[4] = 0x34; b[5] = 0x12;
    b[12] = activity;
    b[16] = 0xc1; b[17] = 0xc2; b[18] = 0xff; /* trainer name */
    unsigned sum = 0;
    for (int i = 0; i < 8; i++) sum += (unsigned)b[2 + i] + (unsigned)b[16 + i];
    b[15] = good_sum ? (uint8_t)(~sum) : (uint8_t)(sum);
}

static void make_rfu1_bcast(uint8_t f[36], uint16_t devid, const uint8_t beacon[24]) {
    memset(f, 0, 36);
    memcpy(f, "RFU1", 4);
    wbe32(f + 4, BROADCAST);
    wbe32(f + 8, devid);
    for (int i = 0; i < 6; i++) wbe32(f + 12 + i * 4, le32(beacon + i * 4));
}

static void make_rfu1_cmd(uint8_t f[16], uint32_t type, uint32_t arg) {
    memset(f, 0, 16);
    memcpy(f, "RFU1", 4);
    wbe32(f + 4, type);
    wbe32(f + 8, arg);
}

static void make_rfu1_parent(uint8_t f[RFU_MAX], const uint8_t *payload, size_t len) {
    memset(f, 0, RFU_MAX);
    memcpy(f, "RFU1", 4);
    wbe32(f + 4, PARENT);
    wbe32(f + 8, (uint32_t)(len & 0x7fu));
    memcpy(f + 12, payload, len);
}

static size_t make_ds_frame(uint8_t out[DS_MAX], uint32_t seq, uint32_t type,
                            uint32_t sender, uint32_t dest,
                            const uint8_t *words_buf, size_t word_bytes,
                            const uint8_t *trailer) {
    size_t total = 48u + word_bytes + (trailer ? NR_REL_TRAILER_LEN : 0u);
    memset(out, 0, total);
    out[0] = 8;
    memcpy(out + 4, kEspMac, 6);
    memcpy(out + 10, kDsMac, 6);
    memcpy(out + 16, kBssid, 6);
    memcpy(out + 24, "GFR1", 4);
    wle32(out + 28, seq);
    wle32(out + 32, type);
    wle32(out + 36, sender);
    wle32(out + 40, dest);
    wle32(out + 44, (uint32_t)(word_bytes / 4u));
    if (word_bytes > 0) memcpy(out + 48, words_buf, word_bytes);
    if (trailer) memcpy(out + 48 + word_bytes, trailer, NR_REL_TRAILER_LEN);
    return total;
}

struct captured_tx {
    unsigned count;
    size_t last_len;
    uint8_t last_frame[DS_MAX];
};

static bool cap_tx_cb(void *ctx, const uint8_t *payload, size_t len,
                      const rfu_rel_trailer_t *trailer) {
    struct captured_tx *c = ctx;
    uint8_t tr_raw[RFU_REL_TRAILER_LEN];
    rfu_rel_encode_trailer(trailer, tr_raw);
    /* Caller passes rev_state via static pointer in test_90b_reliable. */
    (void)payload; (void)len; (void)tr_raw;
    c->count++;
    return true;
}

static struct nrev_link *g_rel_link;

static bool cap_rel_build_tx_cb(void *ctx, const uint8_t *payload, size_t len,
                                const rfu_rel_trailer_t *trailer) {
    struct captured_tx *c = ctx;
    uint8_t tr_raw[RFU_REL_TRAILER_LEN];
    rfu_rel_encode_trailer(trailer, tr_raw);
    size_t n = 0;
    assert(nrev_build_rel_frame(g_rel_link, payload, len, tr_raw, c->last_frame, &n));
    c->count++;
    c->last_len = n;
    return true;
}

static void test_candidate_and_beacon(void) {
    struct nrev_link s = {0};
    struct nrev_out o;
    assert(nrev_start(&s, kEspMac, 1, 6));
    assert(s.phase == REV_IDLE);
    assert(s.channel == 6);
    assert((s.host & ~15u) == nr_endpoint(kEspMac));

    /* Non-trade activity (1 = single battle) and bad checksum must be rejected in R2. */
    uint8_t b_bad_act[24], b_bad_sum[24], b_ok[24], f[36];
    make_trade_beacon(b_bad_act, 1, true);
    make_rfu1_bcast(f, 0x1234, b_bad_act);
    assert(!nrev_from_switch(&s, f, sizeof(f), 100, &o));
    assert(s.phase == REV_IDLE);

    make_trade_beacon(b_bad_sum, 4, false);
    make_rfu1_bcast(f, 0x1234, b_bad_sum);
    assert(!nrev_from_switch(&s, f, sizeof(f), 100, &o));
    assert(s.phase == REV_IDLE);

    /* Valid trade beacon transitions REV_IDLE -> REV_ADVERTISING and emits 72 B GFR1 ADV. */
    make_trade_beacon(b_ok, 4, true);
    make_rfu1_bcast(f, 0x4567, b_ok);
    assert(nrev_from_switch(&s, f, sizeof(f), 100, &o));
    assert(s.phase == REV_ADVERTISING);
    assert(s.group_devid == 0x4567);
    assert(o.nds == 72u);
    assert(le32(o.ds + 32) == ADV);
    assert(le32(o.ds + 36) == s.host);
    assert(le32(o.ds + 40) == 0u);
    assert(le32(o.ds + 44) == 6u);
    assert(memcmp(o.ds + 48, b_ok, 24) == 0);

    /* Periodic ADV re-broadcast every 120 ms. */
    nrev_tick(&s, 200, &o);
    assert(o.nds == 0u);
    nrev_tick(&s, 220, &o);
    assert(o.nds == 72u && le32(o.ds + 32) == ADV);

    /* Candidate check: accepts JOIN/PAYLOAD/LEAVE, rejects ADV/JOINED. */
    uint32_t ds_id = nr_endpoint(kDsMac) | 3u;
    uint8_t ds_pkt[DS_MAX];
    uint8_t cap_word[4]; wle32(cap_word, NR_REL_CAP_MAGIC);
    size_t n = make_ds_frame(ds_pkt, 1, JOIN, ds_id, s.host, cap_word, 4, NULL);
    assert(nrev_candidate(ds_pkt, n));
    n = make_ds_frame(ds_pkt, 2, ADV, ds_id, 0, NULL, 0, NULL);
    assert(!nrev_candidate(ds_pkt, n));
    n = make_ds_frame(ds_pkt, 3, JOINED, ds_id, s.host, NULL, 0, NULL);
    assert(!nrev_candidate(ds_pkt, n));
    n = make_ds_frame(ds_pkt, 4, LEAVE, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_candidate(ds_pkt, n));
}

static void test_join_rel_90b_and_idle_reply(void) {
    struct nrev_link s = {0};
    struct nrev_out o;
    assert(nrev_start(&s, kEspMac, 2, 1));

    uint8_t b_ok[24], f[36];
    make_trade_beacon(b_ok, 4, true);
    make_rfu1_bcast(f, 0x2222, b_ok);
    assert(nrev_from_switch(&s, f, sizeof(f), 1000, &o));

    uint32_t ds_id = nr_endpoint(kDsMac) | 5u;
    uint8_t cap_word[4]; wle32(cap_word, NR_REL_CAP_MAGIC);
    uint8_t ds_pkt[DS_MAX];
    size_t n = make_ds_frame(ds_pkt, 10, JOIN, ds_id, s.host, cap_word, 4, NULL);

    /* DS sends JOIN(REL1) -> ESP enters REV_JOINING and emits RFU1_CONNECT_REQ. */
    assert(nrev_from_ds(&s, ds_pkt, n, 1050, &o));
    assert(s.phase == REV_JOINING);
    assert(s.reliable);
    assert(o.nds == 0u); /* Must NOT emit JOINED before real upstream CONNECT_ACK! */
    assert(o.nrfu == 16u && be32(o.rfu + 4) == REQUEST && be32(o.rfu + 8) == 0x2222u);

    /* Duplicate JOIN while REV_JOINING is idempotent (no duplicate RFU1_CONNECT_REQ). */
    n = make_ds_frame(ds_pkt, 11, JOIN, ds_id, s.host, cap_word, 4, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 1100, &o));
    assert(s.phase == REV_JOINING && o.nrfu == 0u && o.nds == 0u);

    /* Real upstream RFU1_CONNECT_ACK -> REV_LINKED + JOINED(REL1) + bind_rel=true. */
    uint8_t cmd[16];
    make_rfu1_cmd(cmd, ACCEPT, 0x00017788u); /* slot 1, child_devid 0x7788 */
    assert(nrev_from_switch(&s, cmd, sizeof(cmd), 1150, &o));
    assert(s.phase == REV_LINKED);
    assert(s.child_devid == 0x7788u && s.client_slot == 1u);
    assert(o.bind_rel);
    assert(o.nds == 52u && le32(o.ds + 32) == JOINED &&
           le32(o.ds + 44) == 1u && le32(o.ds + 48) == NR_REL_CAP_MAGIC);

    /* Late duplicate JOIN in REV_LINKED re-emits JOINED(REL1). */
    n = make_ds_frame(ds_pkt, 12, JOIN, ds_id, s.host, cap_word, 4, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 1160, &o));
    assert(o.nds == 52u && le32(o.ds + 32) == JOINED);

    /* Max-size 90-byte Switch Parent frame -> 96 B words -> 152 B (= DS_MAX) REL1 frame! */
    uint8_t parent90[90];
    for (size_t i = 0; i < sizeof(parent90); i++) parent90[i] = (uint8_t)(0xA0u + (i & 0x3fu));
    uint8_t pframe[RFU_MAX];
    make_rfu1_parent(pframe, parent90, sizeof(parent90));
    assert(nrev_from_switch(&s, pframe, sizeof(pframe), 1200, &o));
    assert(o.reliable_tx);
    assert(o.nds == 48u + 96u); /* 96 B words (24 words) */
    assert(le32(o.ds + 48) == 90u);
    assert(memcmp(o.ds + 52, parent90, 90) == 0);

    rfu_rel_t rel;
    rfu_rel_init(&rel, NULL);
    rfu_rel_bind(&rel, s.host, s.child);
    g_rel_link = &s;
    struct captured_tx cap = {0};
    assert(rfu_rel_send(&rel, 1200, o.ds + 48, o.nds - 48u, cap_rel_build_tx_cb, &cap));
    assert(cap.count == 1u);
    assert(cap.last_len == DS_MAX); /* 48 + 96 + 8 = 152 B exact */
    assert(le32(cap.last_frame + 44) == 24u);
    assert(memcmp(cap.last_frame + 52, parent90, 90) == 0);

    /* NDSL 1-frame idle empty reply (length=0, no trailer) accepted without forwarding to Switch. */
    n = make_ds_frame(ds_pkt, 13, PAYLOAD, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 1216, &o));
    assert(o.nrfu == 0u && o.nds == 0u && s.idle_replies == 1u);

    /* NDSL REL1 child payload (16 B) delivered to Switch as 104 B RFU1_CLIENT_SEND. */
    uint8_t cwords[20] = {0};
    wle32(cwords, 16u << 8);
    for (int i = 0; i < 16; i++) cwords[4 + i] = (uint8_t)(0x10 + i);
    rfu_rel_trailer_t tr = {
        .session = rfu_rel_make_session(ds_id, s.host),
        .rel_seq = 1u, .rel_ack = 1u, .rel_mask = 0u
    };
    uint8_t tr_raw[8];
    rfu_rel_encode_trailer(&tr, tr_raw);
    n = make_ds_frame(ds_pkt, 14, PAYLOAD, ds_id, s.host, cwords, sizeof(cwords), tr_raw);
    assert(nrev_is_rel_payload(&s, ds_pkt, n));
    uint32_t r_sender = 0, r_dest = 0;
    const uint8_t *r_words = NULL;
    size_t r_wbytes = 0;
    uint8_t r_tr[8];
    assert(nrev_ds_rel_accept(&s, ds_pkt, n, &r_sender, &r_dest, &r_words, &r_wbytes, r_tr));
    assert(r_sender == ds_id && r_dest == s.host && r_wbytes == 20u);
    assert(nrev_ds_deliver_payload(&s, r_words, r_wbytes, 1230, &o));
    assert(o.nrfu == RFU_MAX);
    assert(be32(o.rfu + 4) == CHILD);
    assert(be32(o.rfu + 8) == ((16u << 24) | (1u << 16) | 0x7788u));
    assert(memcmp(o.rfu + 12, cwords + 4, 16) == 0);

    /* NDSL LEAVE -> RFU1_DISCONNECT + back to REV_ADVERTISING (re-joinable without reboot!). */
    n = make_ds_frame(ds_pkt, 15, LEAVE, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 1300, &o));
    assert(s.phase == REV_ADVERTISING && o.reset_rel);
    assert(o.nrfu == 16u && be32(o.rfu + 4) == DISCONNECT);
    (void)cap_tx_cb;
}

static void test_legacy_nack_timeout_and_switch_close(void) {
    struct nrev_link s = {0};
    struct nrev_out o;
    assert(nrev_start(&s, kEspMac, 3, 11));
    uint8_t b_ok[24], f[36], ds_pkt[DS_MAX], cmd[16];
    make_trade_beacon(b_ok, 4, true);
    make_rfu1_bcast(f, 0x3333, b_ok);
    assert(nrev_from_switch(&s, f, sizeof(f), 2000, &o));

    uint32_t ds_id = nr_endpoint(kDsMac) | 7u;
    /* Legacy JOIN (0 words) -> REFUSE -> returns to REV_ADVERTISING with LEAVE. */
    size_t n = make_ds_frame(ds_pkt, 1, JOIN, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 2050, &o));
    assert(s.phase == REV_JOINING && !s.reliable);
    make_rfu1_cmd(cmd, REFUSE, 0);
    assert(nrev_from_switch(&s, cmd, sizeof(cmd), 2100, &o));
    assert(s.phase == REV_ADVERTISING && o.nds == 48u && le32(o.ds + 32) == LEAVE);

    /* JOIN timeout -> returns to REV_ADVERTISING with LEAVE. */
    n = make_ds_frame(ds_pkt, 2, JOIN, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 2200, &o));
    nrev_tick(&s, 2200 + NREV_JOIN_TIMEOUT_MS, &o);
    assert(s.phase == REV_ADVERTISING && o.nds == 48u && le32(o.ds + 32) == LEAVE);

    /* Legacy JOIN -> ACCEPT -> JOINED(0 words) -> Switch DISCONNECT -> REV_CLOSED. */
    n = make_ds_frame(ds_pkt, 3, JOIN, ds_id, s.host, NULL, 0, NULL);
    assert(nrev_from_ds(&s, ds_pkt, n, 5300, &o));
    make_rfu1_cmd(cmd, ACCEPT, 0x00001122u);
    assert(nrev_from_switch(&s, cmd, sizeof(cmd), 5350, &o));
    assert(s.phase == REV_LINKED && !s.reliable && !o.bind_rel);
    assert(o.nds == 48u && le32(o.ds + 32) == JOINED && le32(o.ds + 44) == 0u);

    make_rfu1_cmd(cmd, DISCONNECT, 0x00001122u);
    assert(nrev_from_switch(&s, cmd, sizeof(cmd), 5400, &o));
    assert(s.phase == REV_CLOSED && o.reset_rel && o.nds == 48u && le32(o.ds + 32) == LEAVE);
}

int main(void) {
    test_candidate_and_beacon();
    test_join_rel_90b_and_idle_reply();
    test_legacy_nack_timeout_and_switch_close();
    printf("PASS test_rev_core (all reverse Switch-as-host state machine & 96B REL1 checks)\n");
    return 0;
}
