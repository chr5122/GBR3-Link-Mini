#pragma once
#include "native_core.h"
#include "cable_translator.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    NCABLE_RSLK_MAGIC      = 0x52534C4Bu, /* "RSLK" */
    NCABLE_RSGO_MAGIC      = 0x5253474Fu, /* "RSGO" */
    NCABLE_CAP_WIN2        = 0x56350002u, /* GBR3 v1.5+ win=2 capability */
    NCABLE_DS_FRAME_MAX    = 88u,         /* 48 + 9*4 = 84 bytes max */
    NCABLE_DS_Q_CAP        = 8u,
    NCABLE_RFU_Q_CAP       = 8u,
    NCABLE_GO_RETRY_MS     = 60,
    NCABLE_INFLIGHT_MS     = 1500,
    NCABLE_DS_TIMEOUT_MS   = 10000,
    NCABLE_FRAME_US        = 16742
};

enum ncable_phase {
    NCABLE_IDLE = 0,
    NCABLE_WAIT,
    NCABLE_LINKED
};

struct ncable_slot {
    uint32_t seq;
    uint32_t w[4];
};

struct ncable_ds_pkt {
    uint8_t len;
    uint8_t data[NCABLE_DS_FRAME_MAX];
};

struct ncable_rfu_pkt {
    uint8_t len;
    uint8_t data[RFU_MAX];
};

struct ncable_link {
    enum ncable_phase phase;
    uint8_t local[6];
    uint8_t ds_mac[6];
    uint8_t channel;
    uint32_t bridge_id;
    uint32_t ds_id;
    bool peer_win2;
    uint32_t txseq;

    uint32_t ds_expected_seq;
    uint32_t bridge_next_seq;
    struct ncable_slot ds_rx[32];
    struct ncable_slot bridge_ring[32];

    int64_t join_ms;
    int64_t last_ds_ms;
    int64_t last_go_ms;
    int64_t next_frame_us;

    uint16_t child_devid;
    uint8_t client_slot;

    /* Cached latest Switch RFU1_BROADCAST so translator joins immediately on AIR_SEARCH. */
    bool has_broadcast;
    uint32_t bcast_header;
    uint8_t bcast_frame[36];
    bool bcast_replayed_for_search;

    /* Non-reentrant outbound queues drained by caller (native_port.c). */
    struct ncable_ds_pkt ds_q[NCABLE_DS_Q_CAP];
    unsigned ds_q_head, ds_q_tail;

    struct ncable_rfu_pkt rfu_q[NCABLE_RFU_Q_CAP];
    unsigned rfu_q_head, rfu_q_tail;

    /* Telemetry counters */
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t retx_replies;
    uint32_t rslk_resets;
    uint32_t ds_q_drops;
    uint32_t rfu_q_drops;
    uint32_t ct_connects;
    uint32_t ct_disconnects;
    bool linked_reported;

    cable_translator_t ct;
};

/* Adjust the last 2 bytes of a random locally-administered STA MAC so that
   nr_endpoint(mac) == 0xFFF0u, guaranteeing cable bridge_id = 0xFFFFu > ndsl_id. */
void ncable_tune_sta_mac(uint8_t mac[6]);

/* True iff p[0..n) is a valid GFR1 2-word RSLK Advertisement from an NDSL (L+R+Y). */
bool ncable_is_rslk_adv(const uint8_t *p, size_t n);

/* Accept incoming GFR1 frames for local Virtual Link Cable (RSLK ADV, JOIN, PAYLOAD, LEAVE). */
bool ncable_candidate(const uint8_t *p, size_t n);

/* Initialize local Virtual Link Cable mode on Switch's channel. */
bool ncable_start(struct ncable_link *s, const uint8_t mac[6], uint8_t channel,
                  bool bypass_nationally, void (*log_cb)(void *, const char *), void *log_ctx);

/* Feed an RFU1 frame from upstream pia_bridge (Switch Host -> ESP32). */
bool ncable_from_switch(struct ncable_link *s, const uint8_t *frame, size_t len);

/* Feed a raw GFR1 frame from NDSL (L+R+Y). */
bool ncable_from_ds(struct ncable_link *s, const uint8_t *p, size_t n, int64_t now_ms);

/* Periodic tick: 59.7Hz ct_frame(), RSGO retry while seq==1, DS silence timeout. */
void ncable_tick(struct ncable_link *s, int64_t now_ms, int64_t now_us);

/* Pop next queued 802.11b GFR1 frame to transmit to NDSL. */
bool ncable_pop_ds(struct ncable_link *s, uint8_t out_ds[NCABLE_DS_FRAME_MAX], size_t *out_len);

/* Pop next queued RFU1 frame to feed into pia_bridge. */
bool ncable_pop_rfu(struct ncable_link *s, uint8_t out_rfu[RFU_MAX], size_t *out_len);
