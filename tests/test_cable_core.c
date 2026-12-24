#include "native_cable_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t kBssid[6] = {2, 0x47, 0x52, 0x52, 0x46, 0x55};
static const uint8_t kAll[6]   = {255, 255, 255, 255, 255, 255};
static const uint8_t kDsMac[6] = {0x00, 0x1b, 0xea, 0x12, 0x34, 0x56};

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[3] | ((uint32_t)p[2] << 8) |
           ((uint32_t)p[1] << 16) | ((uint32_t)p[0] << 24);
}
static void wr_le32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}
static void wr_be32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[3 - i] = (uint8_t)(v >> (8 * i));
}

static size_t make_ds_frame(uint8_t out[DS_MAX], const uint8_t dst[6], uint32_t seq,
                            uint32_t type, uint32_t sender, uint32_t dest,
                            const uint32_t *words, unsigned nwords) {
    size_t len = 48u + (size_t)nwords * 4u;
    memset(out, 0, len);
    out[0] = 8u;
    memcpy(out + 4, dst, 6);
    memcpy(out + 10, kDsMac, 6);
    memcpy(out + 16, kBssid, 6);
    memcpy(out + 24, "GFR1", 4);
    wr_le32(out + 28, seq);
    wr_le32(out + 32, type);
    wr_le32(out + 36, sender);
    wr_le32(out + 40, dest);
    wr_le32(out + 44, nwords);
    for (unsigned i = 0; i < nwords; ++i) wr_le32(out + 48 + i * 4u, words[i]);
    return len;
}

static void pack_cmd(const uint16_t cmd[8], uint32_t out_w[4]) {
    for (int i = 0; i < 4; ++i) out_w[i] = (uint32_t)cmd[i * 2] | ((uint32_t)cmd[i * 2 + 1] << 16);
}

static void test_tune_sta_mac(void) {
    for (unsigned i = 0; i < 64; ++i) {
        uint8_t mac[6] = {(uint8_t)(i * 17), (uint8_t)(i * 31 + 5), (uint8_t)(i * 7 + 9),
                          (uint8_t)(i * 53), (uint8_t)(i * 11), (uint8_t)(i * 29)};
        ncable_tune_sta_mac(mac);
        assert((mac[0] & 3u) == 2u); /* locally administered unicast */
        assert(nr_endpoint(mac) == 0xFFF0u);
    }
    printf("PASS test_tune_sta_mac\n");
}

static void test_rslk_handshake_and_loss_recovery(void) {
    static struct ncable_link s;
    uint8_t esp_mac[6] = {0xda, 0xf9, 0xfc, 0xab, 0xa6, 0xed};
    ncable_tune_sta_mac(esp_mac);
    assert(nr_endpoint(esp_mac) == 0xFFF0u);
    assert(ncable_start(&s, esp_mac, 6, true, NULL, NULL));
    assert(s.bridge_id == 0xFFFFu);

    uint32_t ds_id = nr_endpoint(kDsMac) | 1u;
    assert(ds_id < s.bridge_id);

    /* 1. Feed Switch RFU1_BROADCAST (trade room, compat=0x00 bypassed!) */
    uint8_t bcast[36] = {0};
    memcpy(bcast, "RFU1", 4);
    wr_be32(bcast + 4, 0u);       /* BROADCAST */
    wr_be32(bcast + 8, 0xaedbu);  /* devid */
    bcast[12] = 0x04;
    bcast[13] = 0x00;             /* no national dex -> bypassed */
    bcast[27] = 0x84;             /* activity=4 (trade) */
    assert(ncable_from_switch(&s, bcast, sizeof(bcast)));
    assert(s.has_broadcast);

    /* 2. NDSL sends RSLK ADV -> ESP replies with RSLK ADV (sender=0xFFFF) */
    uint8_t f[DS_MAX];
    uint32_t adv_w[2] = {NCABLE_RSLK_MAGIC, 2u};
    size_t fn = make_ds_frame(f, kAll, 1, 1, ds_id, 0, adv_w, 2);
    assert(ncable_is_rslk_adv(f, fn));
    assert(ncable_from_ds(&s, f, fn, 1000));

    uint8_t tx[NCABLE_DS_FRAME_MAX];
    size_t tx_len = 0;
    assert(ncable_pop_ds(&s, tx, &tx_len));
    assert(tx_len == 56u);
    assert(le32(tx + 32) == 1u);
    assert(le32(tx + 36) == 0xFFFFu);
    assert(le32(tx + 48) == NCABLE_RSLK_MAGIC);
    assert(!ncable_pop_ds(&s, tx, &tx_len));

    /* 3. NDSL sends JOIN(win2) -> ESP sends JOINED(win2) + RSGO */
    uint32_t cap = NCABLE_CAP_WIN2;
    fn = make_ds_frame(f, esp_mac, 2, 2, ds_id, s.bridge_id, &cap, 1);
    assert(ncable_from_ds(&s, f, fn, 1020));
    assert(s.phase == NCABLE_LINKED && s.peer_win2);

    assert(ncable_pop_ds(&s, tx, &tx_len));
    assert(le32(tx + 32) == 3u && le32(tx + 44) == 1u && le32(tx + 48) == NCABLE_CAP_WIN2);
    assert(ncable_pop_ds(&s, tx, &tx_len));
    assert(le32(tx + 32) == 4u && le32(tx + 44) == 1u && le32(tx + 48) == NCABLE_RSGO_MAGIC);
    assert(!ncable_pop_ds(&s, tx, &tx_len));

    /* 4. In-flight RSLK ADV within 1500ms while seq==1 MUST be ignored (no reset)! */
    fn = make_ds_frame(f, kAll, 3, 1, ds_id, 0, adv_w, 2);
    assert(ncable_from_ds(&s, f, fn, 1100));
    assert(s.phase == NCABLE_LINKED && s.rslk_resets == 0);
    assert(!ncable_pop_ds(&s, tx, &tx_len));

    /* 5. Test DS->ESP packet loss recovery: seq=2 arrives BEFORE seq=1!
          ESP MUST buffer seq=2 and NOT send any reply until seq=1 arrives! */
    uint32_t p2[5] = {2u, 0, 0, 0, 0};
    fn = make_ds_frame(f, esp_mac, 4, 4, ds_id, s.bridge_id, p2, 5);
    assert(ncable_from_ds(&s, f, fn, 1120));
    assert(s.ds_expected_seq == 1u);
    assert(s.bridge_next_seq == 1u);
    assert(!ncable_pop_ds(&s, tx, &tx_len));

    /* Now seq=1 arrives (retransmitted by DS) -> ESP drains 1 AND 2, sends 9-word piggybacked seq=2+1! */
    uint32_t p1[5] = {1u, 0, 0, 0, 0};
    fn = make_ds_frame(f, esp_mac, 5, 4, ds_id, s.bridge_id, p1, 5);
    assert(ncable_from_ds(&s, f, fn, 1136));
    assert(s.ds_expected_seq == 3u);
    assert(s.bridge_next_seq == 3u);
    assert(ncable_pop_ds(&s, tx, &tx_len));
    assert(tx_len == 48u + 9u * 4u); /* 9-word piggybacked reply! */
    assert(le32(tx + 48) == 2u);     /* seq=2, piggybacking seq=1 */

    /* 6. Duplicate seq=2 retransmit from DS -> re-sends cached reply with 0x80000000 reply bit! */
    fn = make_ds_frame(f, esp_mac, 6, 4, ds_id, s.bridge_id, p2, 5);
    assert(ncable_from_ds(&s, f, fn, 1152));
    assert(s.retx_replies == 1u);
    assert(ncable_pop_ds(&s, tx, &tx_len));
    assert(le32(tx + 48) == (2u | 0x80000000u));

    /* 7. Drive ~55 cable rounds until SEND_LINK_TYPE (0x2222 0x1133) arrives, then send Ruby LP! */
    bool saw_announce = false;
    uint32_t ds_seq = 3u;
    uint32_t gfr_seq = 7u;
    int64_t t_ms = 1200;
    for (int i = 0; i < 60 && !saw_announce; ++i) {
        uint32_t p[5] = {ds_seq++, 0, 0, 0, 0};
        fn = make_ds_frame(f, esp_mac, gfr_seq++, 4, ds_id, s.bridge_id, p, 5);
        assert(ncable_from_ds(&s, f, fn, t_ms));
        while (ncable_pop_ds(&s, tx, &tx_len)) {
            uint16_t w0 = (uint16_t)(le32(tx + 52) & 0xffffu);
            uint16_t w1 = (uint16_t)((le32(tx + 52) >> 16) & 0xffffu);
            if (w0 == 0x2222u && w1 == 0x1133u) saw_announce = true;
        }
        t_ms += 17;
    }
    assert(saw_announce);

    /* Send 60-byte Ruby LinkPlayer (INIT_BLOCK + 5 CONT_BLOCK) */
    uint8_t lp[60] = {0};
    memcpy(lp, "GameFreak inc.", 14);
    lp[16] = 0x02; lp[17] = 0x40; /* Ruby */
    lp[36] = 0x33; lp[37] = 0x11; /* linkType 0x1133 */
    uint16_t init_cmd[8] = {0xbbbbu, 60u, 0x0081u, 0, 0, 0, 0, 0};
    uint32_t pw[5];
    pw[0] = ds_seq++;
    pack_cmd(init_cmd, pw + 1);
    fn = make_ds_frame(f, esp_mac, gfr_seq++, 4, ds_id, s.bridge_id, pw, 5);
    assert(ncable_from_ds(&s, f, fn, t_ms));
    while (ncable_pop_ds(&s, tx, &tx_len)) {}

    for (size_t pos = 0; pos < 60; pos += 14) {
        uint16_t cmd[8] = {0x8888u, 0, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 7; ++i) {
            size_t at = pos + (size_t)i * 2u;
            uint8_t lo = at < 60 ? lp[at] : 0;
            uint8_t hi = at + 1 < 60 ? lp[at + 1] : 0;
            cmd[1 + i] = (uint16_t)(lo | ((uint16_t)hi << 8));
        }
        pw[0] = ds_seq++;
        pack_cmd(cmd, pw + 1);
        fn = make_ds_frame(f, esp_mac, gfr_seq++, 4, ds_id, s.bridge_id, pw, 5);
        assert(ncable_from_ds(&s, f, fn, t_ms));
        while (ncable_pop_ds(&s, tx, &tx_len)) {}
        t_ms += 17;
    }

    /* Tick 1 GBA frame -> translator enters AIR_SEARCH, cached broadcast replays -> RFU1_REQUEST! */
    ncable_tick(&s, t_ms, t_ms * 1000);
    ncable_tick(&s, t_ms + 17, (t_ms + 17) * 1000);

    uint8_t rfu[RFU_MAX];
    size_t rfu_len = 0;
    assert(ncable_pop_rfu(&s, rfu, &rfu_len));
    assert(rfu_len == 16u);
    assert(memcmp(rfu, "RFU1", 4) == 0);
    assert(be32(rfu + 4) == 1u);       /* RFU1_REQUEST */
    assert(be32(rfu + 8) == 0xaedbu);  /* Switch trade group devid! */

    /* Switch sends RFU1_CONNECT_ACK -> after 8 frames, translator emits NI_START via RFU1_CLIENT_SEND! */
    uint8_t ack[16] = {0};
    memcpy(ack, "RFU1", 4);
    wr_be32(ack + 4, 2u); /* CONNECT_ACK */
    wr_be32(ack + 8, 0x19e3u | (0u << 16));
    assert(ncable_from_switch(&s, ack, sizeof(ack)));
    assert(s.child_devid == 0x19e3u);

    bool saw_ni_start = false;
    for (int i = 0; i < 12; ++i) {
        t_ms += 17;
        ncable_tick(&s, t_ms, t_ms * 1000);
        while (ncable_pop_rfu(&s, rfu, &rfu_len)) {
            if (rfu_len == RFU_MAX && be32(rfu + 4) == 6u) {
                uint32_t hdr = be32(rfu + 8);
                assert((hdr & 0xffffu) == 0x19e3u);
                assert((hdr >> 24) == 9u); /* 2-byte LLSF + 7-byte NI_START header */
                saw_ni_start = true;
            }
        }
    }
    assert(saw_ni_start);

    /* 8. Room transition RSLK ADV after ds_expected_seq > 1 resets cable session cleanly! */
    fn = make_ds_frame(f, kAll, gfr_seq++, 1, ds_id, 0, adv_w, 2);
    assert(ncable_from_ds(&s, f, fn, t_ms + 50));
    assert(s.rslk_resets == 1u && s.phase == NCABLE_WAIT);
    assert(ncable_pop_ds(&s, tx, &tx_len)); /* replied RSLK ADV */
    assert(s.ct.link == 2); /* Switch wireless link STILL ALIVE! */

    printf("PASS test_rslk_handshake_and_loss_recovery\n");
}

int main(void) {
    test_tune_sta_mac();
    test_rslk_handshake_and_loss_recovery();
    printf("ALL CABLE CORE TESTS PASSED!\n");
    return 0;
}
