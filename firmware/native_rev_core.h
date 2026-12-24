#pragma once
#include "native_core.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    NREV_ADV_INTERVAL_MS  = 120,
    NREV_BEACON_STALE_MS  = 2500,
    NREV_JOIN_TIMEOUT_MS  = 3000,
    NREV_TX_WORDS_MAX     = 96 /* 24 words: 4-byte header + up to 90-byte parent payload */
};

enum nrev_phase {
    REV_IDLE = 0,
    REV_ADVERTISING,
    REV_JOINING,
    REV_LINKED,
    REV_CLOSED
};

struct nrev_link {
    enum nrev_phase phase;
    uint8_t local[6];       /* ESP32 WIFI_IF_STA MAC (RFU Parent) */
    uint8_t peer_mac[6];    /* NDSL MAC (RFU Child) */
    uint8_t channel;        /* Switch LDN operating channel (1..11) */
    uint32_t host;          /* ESP32 RFU Parent endpoint ID */
    uint32_t child;         /* NDSL RFU Child endpoint ID */
    uint16_t group_devid;   /* Upstream pia_bridge group devid for trade */
    uint16_t child_devid;   /* Upstream pia_bridge assigned child devid */
    uint8_t client_slot;    /* Upstream pia_bridge assigned slot (0..3) */
    uint8_t beacon[24];     /* Cached little-endian 24-byte GBA RFU beacon */
    bool beacon_valid;
    bool reliable;          /* True when REL1 negotiated with NDSL */
    bool legacy_only;       /* Optional test/compat switch to disable REL1 */
    uint32_t txseq;
    uint32_t rxseq;
    uint32_t rxmask;
    uint32_t repeats;
    uint32_t seq_gaps;
    uint32_t idle_replies;  /* Count of 1-frame empty replies from NDSL child */
    int64_t beacon_rx_ms;
    int64_t next_adv_ms;
    int64_t join_deadline;
    int64_t last_rx_ms;
};

struct nrev_out {
    uint8_t ds[DS_MAX];
    uint8_t rfu[RFU_MAX];
    size_t nds;
    size_t nrfu;
    bool reliable_tx; /* True: ds+48 (nds-48 bytes) should be sent via rfu_reliable */
    bool bind_rel;    /* True: caller should bind rfu_rel(host, child) now */
    bool reset_rel;   /* True: caller should reset rfu_rel & txq now */
};

/* Accept incoming GFR1 frames from NDSL Child (JOIN, PAYLOAD, LEAVE). */
bool nrev_candidate(const uint8_t *p, size_t n);

/* Initialize reverse session once ESP32 STA has joined Switch LDN room. */
bool nrev_start(struct nrev_link *s, const uint8_t mac[6], unsigned generation, uint8_t channel);

/* Handle RFU1 frame from upstream pia_bridge (Switch Host -> ESP Parent). */
bool nrev_from_switch(struct nrev_link *s, const uint8_t *p, size_t n, int64_t now,
                      struct nrev_out *out);

/* Handle raw (non-RelTrailer) GFR1 frame from NDSL Child (JOIN, empty Payload, legacy Payload, LEAVE). */
bool nrev_from_ds(struct nrev_link *s, const uint8_t *p, size_t n, int64_t now,
                  struct nrev_out *out);

/* Periodic reverse-mode timer: ADV re-broadcast and JOIN timeout. */
void nrev_tick(struct nrev_link *s, int64_t now, struct nrev_out *out);

/* REL1 reliable helpers for reverse mode (ESP Parent <-> NDSL Child). */
bool nrev_is_rel_payload(const struct nrev_link *s, const uint8_t *p, size_t n);
bool nrev_ds_rel_accept(struct nrev_link *s, const uint8_t *p, size_t n,
                        uint32_t *out_sender, uint32_t *out_dest,
                        const uint8_t **out_words, size_t *out_word_bytes,
                        uint8_t out_trailer[NR_REL_TRAILER_LEN]);
bool nrev_ds_deliver_payload(struct nrev_link *s, const uint8_t *words_buf, size_t word_bytes,
                             int64_t now, struct nrev_out *out);
bool nrev_build_rel_frame(struct nrev_link *s, const uint8_t *words_buf, size_t word_bytes,
                          const uint8_t trailer[NR_REL_TRAILER_LEN],
                          uint8_t out_ds[DS_MAX], size_t *out_nds);
