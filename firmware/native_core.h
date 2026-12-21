#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    DS_MAX = 152,
    RFU_MAX = 104,
    NR_REL_TRAILER_LEN = 8,
    NR_REL_CAP_MAGIC = 0x52454C31u, /* "REL1" */
    JOIN_INTERVAL = 120,
    JOIN_TIMEOUT = 2400,
    CLOSE_QUIET = 120,
    CLOSE_GRACE = 2500,
    CLOSE_SILENCE_MAX = 4500,
    IDLE_REPLY_MS = 16
};
enum nr_phase { SEARCH, BEACON, READY, JOINING, LINKED, CLOSED, DRAINING };
struct nr_link {
    enum nr_phase phase;
    uint8_t leader[6], local[6];
    uint32_t host, child, rxseq, rxmask, txseq, repeats, seq_gaps;
    int64_t retry_at, deadline, last_child_ms, close_at, idle_reply_at;
    bool close_seen, close_quiet, reliable, legacy_only, idle_reply_pending;
};
struct nr_out {
    uint8_t ds[DS_MAX], rfu[RFU_MAX];
    size_t nds, nrfu;
};

uint32_t nr_endpoint(const uint8_t mac[6]);
/* DS lengths exclude the FCS. Only the fixed GBR3 application protocol is accepted. */
bool nr_candidate(const uint8_t *p, size_t n);
bool nr_host_ready(struct nr_link *s, const uint8_t mac[6], unsigned generation);
bool nr_ds(struct nr_link *s, const uint8_t *p, size_t n, int64_t now, struct nr_out *out);
bool nr_switch(struct nr_link *s, const uint8_t *p, size_t n, int64_t now, struct nr_out *out);
bool nr_menu_leave(struct nr_link *s, struct nr_out *out);
void nr_tick(struct nr_link *s, int64_t now, struct nr_out *out);

/* v0.4.0 local reliable transport helpers (used when s->reliable == true). */
bool nr_is_rel_payload(const struct nr_link *s, const uint8_t *p, size_t n);
bool nr_ds_rel_accept(struct nr_link *s, const uint8_t *p, size_t n,
                      uint32_t *out_sender, uint32_t *out_dest,
                      const uint8_t **out_words, size_t *out_word_bytes,
                      uint8_t out_trailer[NR_REL_TRAILER_LEN]);
bool nr_ds_deliver_payload(struct nr_link *s, const uint8_t *words_buf, size_t word_bytes,
                           int64_t now, struct nr_out *out);
bool nr_build_rel_frame(struct nr_link *s, const uint8_t *words_buf, size_t word_bytes,
                        const uint8_t trailer[NR_REL_TRAILER_LEN],
                        uint8_t out_ds[DS_MAX], size_t *out_nds);
