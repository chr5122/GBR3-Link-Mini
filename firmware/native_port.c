#include "native_port.h"
#include "native_core.h"
#include "native_rev_core.h"
#include "native_cable_core.h"
#include "rfu_reliable.h"
#include "trade_shim.h"
#include "menu_trace.h"
#include "arrival.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "ldn_wire.h"
#include <stdatomic.h>
#include <string.h>

enum {
    MODE_AUTO = 0,        /* BR_SCAN: listening for NDSL ADV (ch=11) or Switch LDN (ch=1/6/11) */
    MODE_FWD,             /* BR_HOST: NDSL is Leader (ch=11), ESP hosts Switch LDN SoftAP */
    MODE_REV_JOINING,     /* BR_AUTH/MEMBER/NET: STA joining Switch LDN room, pause NDSL RX */
    MODE_REV,             /* BR_RUN: Switch is Leader (ch=1/6/11), ESP broadcasts FireRed ADV */
    MODE_REV_CABLE        /* BR_RUN: Switch is Leader (ch=1/6/11), NDSL is Ruby/Sapphire L+R+Y */
};

enum {
    REL_TXQ_CAP = 16,
    REL_TXQ_WORDS_MAX = NREV_TX_WORDS_MAX /* 96 B: covers both 20 B fwd child & 96 B rev parent */
};

struct rel_txq_item {
    uint8_t len;
    uint8_t words[REL_TXQ_WORDS_MAX];
};

static QueueHandle_t inbox;
static atomic_uint active_mode;
static atomic_uint active_channel;
static atomic_uint overflow;

/* Shared reliable transport & TX queue (only one of FWD or REV runs at a time). */
static rfu_rel_t rel_state;
static struct rel_txq_item rel_txq[REL_TXQ_CAP];
static unsigned rel_txq_head, rel_txq_tail, rel_txq_drops;

/* Mutually exclusive mode memory: FWD (v0.4.0) vs REV_CABLE (v0.6.0) never run together. */
static union {
    struct {
        struct arrivals pending;
        struct nr_link link_state;
        struct mt_log menu;
    } fwd;
    struct ncable_link cable;
} mode_mem;

#define pending    (mode_mem.fwd.pending)
#define link_state (mode_mem.fwd.link_state)
#define menu       (mode_mem.fwd.menu)
#define cable_st   (mode_mem.cable)

static unsigned fwd_ads, fwd_rx, fwd_tx, fwd_errors, fwd_parent, fwd_child, fwd_hb;
static int64_t fwd_last_parent_ms, last_auto_beacon_ms;
static uint32_t last_close_ops;

/* Reverse-mode (Switch Leader -> NDSL Child, v0.5.0 engine) state. */
static struct nrev_link rev_state;
static unsigned rev_adv_tx, rev_rx, rev_tx, rev_errors, rev_parent, rev_child;
static bool rev_first_tx_logged;
static uint8_t rev_last_bcast[36];
static bool rev_has_bcast;

/* Reverse-cable telemetry */
static unsigned cable_tx_errors;
static bool cable_last_linked;

static unsigned generation;
static int64_t last_report;

/* Room discovery channel histogram (persists across in-place restarts). */
static unsigned r1_discoveries;
static unsigned r1_ch_hits[12];
static uint8_t r1_last_ch;
static uint8_t r1_last_act;
static char r1_last_host[33];
static int64_t r1_last_log_ms;

static int64_t millis(void) { return esp_timer_get_time() / 1000; }

void native_tune_sta_mac(uint8_t mac[6]) {
    ncable_tune_sta_mac(mac);
}

static void rel_txq_reset(void) {
    rel_txq_head = rel_txq_tail = 0;
}

static bool rel_txq_push(const uint8_t *words, size_t len, size_t max_len) {
    if (len == 0 || len > max_len || len > REL_TXQ_WORDS_MAX ||
        rel_txq_head - rel_txq_tail >= REL_TXQ_CAP) {
        rel_txq_drops++;
        return false;
    }
    struct rel_txq_item *it = &rel_txq[rel_txq_head % REL_TXQ_CAP];
    it->len = (uint8_t)len;
    memcpy(it->words, words, len);
    rel_txq_head++;
    return true;
}

static void rel_clear_all(void) {
    rfu_rel_reset(&rel_state);
    memset(&rel_state.stats, 0, sizeof(rel_state.stats));
    rel_txq_reset();
    rel_txq_drops = 0;
}

/* ---- Forward-mode menu telemetry (verbatim from v0.4.0) -------------------- */

static void menu_end(const char *reason) {
    if (!menu.active) return;
    menu.active = false;
    ldn_wire_printf("NATIVE reorder waits=%u recovered=%u expired=%u\n",
                    pending.waited, pending.recovered, pending.expired);
    int64_t t = millis();
    ldn_wire_printf("NATIVE menu end=%s ms=%u ageP=%u ageC=%u maxP=%u maxC=%u err=%u overflow=%u gaps=%u rel=%u rtx=%u\n",
                    reason, (unsigned)(t - menu.start), (unsigned)(t - menu.p.last),
                    (unsigned)(t - menu.c.last), (unsigned)menu.p.gap, (unsigned)menu.c.gap,
                    fwd_errors, (unsigned)atomic_load(&overflow), (unsigned)link_state.seq_gaps,
                    (unsigned)link_state.reliable,
                    (unsigned)(rel_state.stats.tx_retx_fast + rel_state.stats.tx_retx_norm));
    ldn_wire_printf("NATIVE menu last P=%08x/%u C=%08x/%u events=%u\n",
                    (unsigned)menu.p.mask, menu.p.count, (unsigned)menu.c.mask,
                    menu.c.count, menu.written);
}

static void menu_dump(void) {
    menu_end("reset");
    unsigned start = menu.written > MT_CAP ? menu.written - MT_CAP : 0;
    for (unsigned i = start; i < menu.written; i++) {
        const struct mt_event *e = &menu.events[i % MT_CAP];
        ldn_wire_printf("NATIVE menu ms=%u %c op=%04x arg=%u mask=%08x\n",
                        (unsigned)e->ms, e->dir, (unsigned)e->op, (unsigned)e->arg,
                        (unsigned)e->mask);
    }
    menu.written = 0;
}

static void log_close_parent_ops_words(const uint8_t *words_buf, size_t word_bytes) {
    if (word_bytes < 35u) return;
    const uint8_t *d = words_buf + 4;
    uint32_t h = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16);
    if (((h >> 14) & 15u) != 4 || (h & 127u) < 28) return;
    uint16_t s0 = (uint16_t)(d[3] | ((uint16_t)d[4] << 8));
    uint16_t s1 = (uint16_t)((d[17] & 31u) | ((uint16_t)d[18] << 8));
    uint32_t pair = ((uint32_t)s0 << 16) | s1;
    if (pair && pair != last_close_ops) {
        last_close_ops = pair;
        ldn_wire_printf("NATIVE close op p=%04x/%04x\n", s0, s1);
    }
}

static void cable_log_cb(void *ctx, const char *msg) {
    (void)ctx;
    if (msg && msg[0]) ldn_wire_printf("NATIVE_CABLE %s\n", msg);
}

/* ---- Lifecycle & Mode Transitions ----------------------------------------- */

void native_init(void) {
    const gpio_config_t button = {
        .pin_bit_mask = 1ULL << GPIO_NUM_0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&button));
    inbox = xQueueCreate(16, sizeof(struct packet));
    ESP_ERROR_CHECK(inbox ? ESP_OK : ESP_ERR_NO_MEM);
    rfu_rel_init(&rel_state, NULL);
}

void native_reset(void) {
    unsigned prev_mode = atomic_load(&active_mode);
    atomic_store(&active_mode, MODE_AUTO);
    atomic_store(&active_channel, 0u);
    if (prev_mode == MODE_FWD) menu_dump();
    memset(&mode_mem, 0, sizeof(mode_mem));
    rev_state = (struct nrev_link){0};
    rel_clear_all();
    if (inbox) xQueueReset(inbox);
    atomic_store(&overflow, 0u);
    fwd_ads = fwd_rx = fwd_tx = fwd_errors = fwd_parent = fwd_child = fwd_hb = 0;
    fwd_last_parent_ms = last_auto_beacon_ms = 0;
    last_close_ops = 0;
    rev_adv_tx = rev_rx = rev_tx = rev_errors = rev_parent = rev_child = 0;
    rev_first_tx_logged = false;
    rev_has_bcast = false;
    cable_tx_errors = 0;
    cable_last_linked = false;
    last_report = millis();
    ldn_wire_printf("NATIVE_AUTO idle: auto-detecting NDSL (ch=11) or Switch (ch=1/6/11, FRLG+RSE) (v0.6.0)\n");
}

bool native_armed(void) { return true; }

bool native_accepting(void) {
    return atomic_load(&active_mode) == MODE_FWD && link_state.phase == READY;
}

bool native_draining(void) {
    return atomic_load(&active_mode) == MODE_FWD && link_state.phase == DRAINING;
}

void native_observe_room(uint8_t channel, uint8_t members, uint8_t maximum,
                         uint8_t activity, bool record_ok, const char *host_name) {
    int64_t now = millis();
    const char *name = (host_name && host_name[0]) ? host_name : "?";
    bool changed = (channel != r1_last_ch) || (activity != r1_last_act) ||
                   (strncmp(name, r1_last_host, sizeof(r1_last_host) - 1) != 0);
    if (!changed && now - r1_last_log_ms < 5000) return;

    if (changed || now - r1_last_log_ms >= 10000) {
        r1_discoveries++;
        if (channel >= 1u && channel <= 11u) r1_ch_hits[channel]++;
    }
    r1_last_ch = channel;
    r1_last_act = activity;
    strncpy(r1_last_host, name, sizeof(r1_last_host) - 1);
    r1_last_host[sizeof(r1_last_host) - 1] = '\0';
    r1_last_log_ms = now;

    unsigned other = 0;
    for (unsigned c = 1; c <= 11; ++c) {
        if (c != 1 && c != 6 && c != 11) other += r1_ch_hits[c];
    }
    ldn_wire_printf("NATIVE_R1 room#%u ch=%u act=%u rec=%u members=%u/%u host=%s hist=[1:%u 6:%u 11:%u other:%u]\n",
                    r1_discoveries, (unsigned)channel, (unsigned)activity,
                    (unsigned)record_ok, (unsigned)members, (unsigned)maximum, name,
                    r1_ch_hits[1], r1_ch_hits[6], r1_ch_hits[11], other);
}

void native_host_ready(void) {
    uint8_t mac[6], ch = 0;
    wifi_second_chan_t second;
    rev_state = (struct nrev_link){0};
    atomic_store(&active_channel, 0u);
    if (esp_wifi_get_channel(&ch, &second) != ESP_OK || ch != 11 ||
        esp_wifi_get_mac(WIFI_IF_AP, mac) != ESP_OK ||
        !nr_host_ready(&link_state, mac, ++generation)) {
        link_state.phase = CLOSED;
        atomic_store(&active_mode, MODE_FWD);
        ldn_wire_printf("NATIVE host unavailable: channel or endpoint mismatch\n");
        return;
    }
    rel_clear_all();
    last_report = millis();
    atomic_store(&active_mode, MODE_FWD);
    ldn_wire_printf("NATIVE host ready ch=11 (auto->fwd)\n");
}

void native_rev_joining(void) {
    atomic_store(&active_mode, MODE_REV_JOINING);
    atomic_store(&active_channel, 0u);
    memset(&mode_mem, 0, sizeof(mode_mem));
    if (inbox) xQueueReset(inbox);
    ldn_wire_printf("NATIVE_AUTO switch room detected -> joining reverse mode\n");
}

void native_rev_ready(uint8_t channel) {
    uint8_t mac[6];
    memset(&mode_mem, 0, sizeof(mode_mem));
    rev_has_bcast = false;
    if (esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK ||
        !nrev_start(&rev_state, mac, ++generation, channel)) {
        rev_state.phase = REV_CLOSED;
        atomic_store(&active_channel, 0u);
        atomic_store(&active_mode, MODE_REV);
        ldn_wire_printf("NATIVE_R1 rev_ready FAILED ch=%u\n", (unsigned)channel);
        return;
    }
    rel_clear_all();
    if (inbox) xQueueReset(inbox);
    atomic_store(&overflow, 0u);
    rev_adv_tx = rev_rx = rev_tx = rev_errors = 0;
    rev_parent = rev_child = 0;
    rev_first_tx_logged = false;
    cable_tx_errors = 0;
    cable_last_linked = false;
    last_report = millis();
    esp_err_t rate_err = esp_wifi_config_80211_tx_rate(WIFI_IF_STA, WIFI_PHY_RATE_2M_L);
    atomic_store(&active_channel, (unsigned)channel);
    atomic_store(&active_mode, MODE_REV);
    ldn_wire_printf("NATIVE_R1 rev_ready ch=%u host=%08x ep=%04x mac=%02x:%02x:%02x:%02x:%02x:%02x tx_rate_2m=%s (auto->rev)\n",
                    (unsigned)channel, (unsigned)rev_state.host, (unsigned)nr_endpoint(mac),
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                    esp_err_to_name(rate_err));
}

/* ---- Wi-Fi RX Hook (runs in Wi-Fi task; queue only, never log or TX) ------ */

void native_rx(const void *packet) {
    if (!packet || !inbox) return;
    const unsigned m = atomic_load(&active_mode);
    if (m == MODE_REV_JOINING) return;
    const wifi_promiscuous_pkt_t *p = packet;
    size_t n = p->rx_ctrl.sig_len;
    if (p->rx_ctrl.rx_state || n < 52 || n > DS_MAX + 4) return;
    if (m == MODE_REV) {
        const unsigned ch = atomic_load(&active_channel);
        if (!ch || p->rx_ctrl.channel != ch) return;
        if (!nrev_candidate(p->payload, n - 4) && !ncable_is_rslk_adv(p->payload, n - 4)) return;
    } else if (m == MODE_REV_CABLE) {
        const unsigned ch = atomic_load(&active_channel);
        if (!ch || p->rx_ctrl.channel != ch || !ncable_candidate(p->payload, n - 4)) return;
    } else {
        /* MODE_AUTO or MODE_FWD: NDSL local wireless always runs on channel 11. */
        if (p->rx_ctrl.channel != 11u || !nr_candidate(p->payload, n - 4)) return;
    }
    struct packet q = {.n = (uint8_t)(n - 4)};
    memcpy(q.data, p->payload, q.n);
    if (!xQueueSend(inbox, &q, 0)) atomic_fetch_add(&overflow, 1u);
}

/* ---- Forward-Mode TX/RX Helpers (NDSL Leader <-> Switch Child) ------------ */

static bool fwd_transmit_raw(const uint8_t *buf, size_t len) {
    if (!len) return true;
    esp_err_t err = esp_wifi_80211_tx(WIFI_IF_AP, buf, (int)len, true);
    if (err != ESP_OK) {
        if (!fwd_errors++) ldn_wire_printf("NATIVE TX error %s\n", esp_err_to_name(err));
        return false;
    }
    fwd_tx++;
    return true;
}

static bool fwd_transmit(const struct nr_out *o) {
    return fwd_transmit_raw(o->ds, o->nds);
}

static bool fwd_rel_tx_cb(void *ctx, const uint8_t *payload, size_t len,
                          const rfu_rel_trailer_t *trailer) {
    (void)ctx;
    uint8_t tr_raw[RFU_REL_TRAILER_LEN];
    uint8_t frame[DS_MAX];
    size_t n = 0;
    rfu_rel_encode_trailer(trailer, tr_raw);
    if (!nr_build_rel_frame(&link_state, payload, len, tr_raw, frame, &n))
        return false;
    return fwd_transmit_raw(frame, n);
}

static void fwd_rel_pump_txq(int64_t now) {
    if (!link_state.reliable || !rel_state.bound) return;
    while (rel_txq_tail != rel_txq_head && rfu_rel_can_send(&rel_state)) {
        const struct rel_txq_item *it = &rel_txq[rel_txq_tail % REL_TXQ_CAP];
        if (!rfu_rel_send(&rel_state, (uint32_t)now, it->words, it->len, fwd_rel_tx_cb, NULL))
            break;
        rel_txq_tail++;
    }
}

struct deliver_ctx {
    native_feed_fn feed;
    int64_t now;
};

static bool fwd_rel_deliver_cb(void *ctx, const uint8_t *payload, size_t len) {
    struct deliver_ctx *dc = ctx;
    struct nr_out o;
    bool closing = link_state.close_seen;
    bool quiet = link_state.close_quiet;
    if (!nr_ds_deliver_payload(&link_state, payload, len, dc->now, &o))
        return true;
    if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from parent or echo\n");
    if (!quiet && link_state.close_quiet) ldn_wire_printf("NATIVE close quiet: local empty replies\n");
    if (link_state.close_seen && link_state.phase != CLOSED)
        log_close_parent_ops_words(payload, len);
    fwd_rx++;
    if (o.nrfu == RFU_MAX) {
        mt_observe(&menu, true, o.rfu + 12, o.rfu[11], dc->now);
        fwd_parent++;
        fwd_last_parent_ms = dc->now;
    }
    fwd_transmit(&o);
    if (o.nrfu) dc->feed(o.rfu, o.nrfu);
    return true;
}

static bool fwd_from_switch(const uint8_t *frame, size_t size) {
    struct nr_out o;
    int64_t now = millis();
    enum nr_phase prev = link_state.phase;
    bool closing = link_state.close_seen;
    if (!nr_switch(&link_state, frame, size, now, &o)) return false;
    if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from child\n");
    if (prev != link_state.phase)
        ldn_wire_printf("NATIVE %s\n", link_state.phase == JOINING ? "join requested" :
                        native_draining() ? "switch left: waiting for DS" : "switch left");
    if (link_state.phase == CLOSED) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
    }
    if (link_state.reliable && o.nds > 48u && link_state.phase == LINKED) {
        if (!rel_txq_push(o.ds + 48, o.nds - 48u, 20u)) return false;
        fwd_rel_pump_txq(now);
    } else {
        if (!fwd_transmit(&o)) return false;
    }
    if (prev == LINKED && link_state.phase != LINKED) menu_end("switch");
    if (o.nds > 48) {
        fwd_child++;
        mt_observe(&menu, false, o.ds + 52, o.ds[49], now);
    } else if (!o.nds && link_state.phase == LINKED) {
        fwd_hb++;
    }
    return true;
}

/* ---- Reverse-Mode TX/RX Helpers (Switch Leader <-> NDSL Child) ------------ */

static bool rev_transmit_raw(const uint8_t *buf, size_t len) {
    if (!len) return true;
    esp_err_t err = esp_wifi_80211_tx(WIFI_IF_STA, buf, (int)len, true);
    if (!rev_first_tx_logged) {
        rev_first_tx_logged = true;
        ldn_wire_printf("NATIVE_R1 sta_tx_first ch=%u len=%u err=%s\n",
                        (unsigned)rev_state.channel, (unsigned)len, esp_err_to_name(err));
    }
    if (err != ESP_OK) {
        if (!rev_errors++) ldn_wire_printf("NATIVE_REV TX error %s\n", esp_err_to_name(err));
        return false;
    }
    rev_tx++;
    return true;
}

static bool cable_transmit_raw(const uint8_t *buf, size_t len) {
    if (!len) return true;
    esp_err_t err = esp_wifi_80211_tx(WIFI_IF_STA, buf, (int)len, true);
    if (err != ESP_OK) {
        if (!cable_tx_errors++) ldn_wire_printf("NATIVE_CABLE TX error %s\n", esp_err_to_name(err));
        return false;
    }
    return true;
}

static void cable_flush_queues(native_feed_fn feed) {
    uint8_t ds[NCABLE_DS_FRAME_MAX];
    size_t n = 0;
    while (ncable_pop_ds(&cable_st, ds, &n)) {
        cable_transmit_raw(ds, n);
    }
    if (feed) {
        uint8_t rfu[RFU_MAX];
        while (ncable_pop_rfu(&cable_st, rfu, &n)) {
            feed(rfu, n);
        }
    }
}

static bool rev_rel_tx_cb(void *ctx, const uint8_t *payload, size_t len,
                          const rfu_rel_trailer_t *trailer) {
    (void)ctx;
    uint8_t tr_raw[RFU_REL_TRAILER_LEN];
    uint8_t frame[DS_MAX];
    size_t n = 0;
    rfu_rel_encode_trailer(trailer, tr_raw);
    if (!nrev_build_rel_frame(&rev_state, payload, len, tr_raw, frame, &n))
        return false;
    return rev_transmit_raw(frame, n);
}

static void rev_rel_pump_txq(int64_t now) {
    if (!rev_state.reliable || !rel_state.bound) return;
    while (rel_txq_tail != rel_txq_head && rfu_rel_can_send(&rel_state)) {
        const struct rel_txq_item *it = &rel_txq[rel_txq_tail % REL_TXQ_CAP];
        if (!rfu_rel_send(&rel_state, (uint32_t)now, it->words, it->len, rev_rel_tx_cb, NULL))
            break;
        rel_txq_tail++;
    }
}

static bool rev_rel_deliver_cb(void *ctx, const uint8_t *payload, size_t len) {
    struct deliver_ctx *dc = ctx;
    struct nrev_out o;
    if (!nrev_ds_deliver_payload(&rev_state, payload, len, dc->now, &o))
        return true;
    rev_rx++;
    if (o.nrfu) {
        rev_child++;
        dc->feed(o.rfu, o.nrfu);
    }
    return true;
}

static bool rev_from_switch(const uint8_t *frame, size_t size) {
    /* Cache any 36-byte RFU1_BROADCAST (Trade or Colosseum Battle) in case Ruby/Sapphire joins. */
    if (frame && size == 36u && memcmp(frame, "RFU1", 4) == 0 &&
        frame[4] == 0 && frame[5] == 0 && frame[6] == 0 && frame[7] == 0) {
        memcpy(rev_last_bcast, frame, 36u);
        rev_has_bcast = true;
    }

    struct nrev_out o;
    int64_t now = millis();
    enum nrev_phase prev = rev_state.phase;
    if (!nrev_from_switch(&rev_state, frame, size, now, &o)) return false;

    if (o.reset_rel) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
    }
    if (o.bind_rel) {
        rfu_rel_bind(&rel_state, rev_state.host, rev_state.child);
        rel_txq_reset();
    }
    if (prev != rev_state.phase) {
        if (rev_state.phase == REV_ADVERTISING)
            ldn_wire_printf("NATIVE_REV advertising ch=%u devid=%04x\n",
                            (unsigned)rev_state.channel, (unsigned)rev_state.group_devid);
        else if (rev_state.phase == REV_LINKED)
            ldn_wire_printf("NATIVE_REV linked rel=%u child=%08x slot=%u\n",
                            (unsigned)rev_state.reliable, (unsigned)rev_state.child,
                            (unsigned)rev_state.client_slot);
        else if (rev_state.phase == REV_CLOSED)
            ldn_wire_printf("NATIVE_REV closed by switch\n");
    }
    if (o.reliable_tx && o.nds > 48u && rev_state.phase == REV_LINKED) {
        if (!rel_txq_push(o.ds + 48, o.nds - 48u, NREV_TX_WORDS_MAX)) return false;
        rev_parent++;
        rev_rel_pump_txq(now);
        return true;
    }
    if (o.nds) {
        if (rev_state.phase == REV_ADVERTISING && o.nds == 72u) rev_adv_tx++;
        else if (rev_state.phase == REV_LINKED) rev_parent++;
        return rev_transmit_raw(o.ds, o.nds);
    }
    return true;
}

static bool rev_cable_from_switch(const uint8_t *frame, size_t size) {
    bool ok = ncable_from_switch(&cable_st, frame, size);
    /* Flush DS replies immediately; RFU1 responses are flushed non-reentrantly in poll_rev_cable. */
    cable_flush_queues(NULL);
    return ok;
}

static bool enter_rev_cable_mode(const uint8_t *first_rslk, size_t first_len, int64_t now_ms) {
    uint8_t mac[6];
    uint8_t ch = rev_state.channel;
    if (!ch || esp_wifi_get_mac(WIFI_IF_STA, mac) != ESP_OK) return false;
    if (!ncable_start(&cable_st, mac, ch, true, cable_log_cb, NULL)) return false;
    cable_tx_errors = 0;
    cable_last_linked = false;
    if (rev_has_bcast) {
        ncable_from_switch(&cable_st, rev_last_bcast, 36u);
    }
    atomic_store(&active_mode, MODE_REV_CABLE);
    last_report = now_ms;
    ldn_wire_printf("NATIVE_CABLE detected RSLK on ch=%u bridge_id=%04x (rev->cable, NationalDexBypass=ON)\n",
                    (unsigned)ch, (unsigned)cable_st.bridge_id);
    ncable_from_ds(&cable_st, first_rslk, first_len, now_ms);
    cable_flush_queues(NULL);
    return true;
}

/* ---- Main Dispatch Entry Points ------------------------------------------- */

bool native_from_switch(const uint8_t *frame, size_t size) {
    const unsigned m = atomic_load(&active_mode);
    if (m == MODE_FWD) return fwd_from_switch(frame, size);
    if (m == MODE_REV) return rev_from_switch(frame, size);
    if (m == MODE_REV_CABLE) return rev_cable_from_switch(frame, size);
    return false;
}

static void poll_auto(native_feed_fn feed, int64_t now) {
    /* Expire stale pre-host beacon if enter_host_mode was held back by retry backoff. */
    if (link_state.phase == BEACON && last_auto_beacon_ms && now - last_auto_beacon_ms > 3000) {
        link_state = (struct nr_link){0};
        last_auto_beacon_ms = 0;
    }
    struct packet q;
    struct nr_out o;
    for (int i = 0; i < 8; i++) {
        if (!xQueueReceive(inbox, &q, 0)) break;
        enum nr_phase prev = link_state.phase;
        if (!nr_ds(&link_state, q.data, q.n, now, &o)) continue;
        if (o.nrfu == 36) {
            fwd_ads++;
            last_auto_beacon_ms = now;
            if (prev == SEARCH && link_state.phase == BEACON)
                ldn_wire_printf("NATIVE trade beacon (auto->fwd)\n");
            feed(o.rfu, o.nrfu);
            /* Opening the room synchronously switches radio to AP (MODE_FWD). */
            if (atomic_load(&active_mode) != MODE_AUTO) break;
        }
    }
}

static void poll_fwd(native_feed_fn feed, int64_t now) {
    struct packet q;
    struct nr_out o;
    for (int i = 0; i < 8; i++) {
        if (link_state.reliable) {
            if (!xQueueReceive(inbox, &q, 0)) break;
        } else {
            if (!arrival_pop(&pending, &link_state, &q, now)) {
                if (!xQueueReceive(inbox, &q, 0)) break;
                bool block = menu.active && (menu.p.count == 17 || menu.p.count == 19 || menu.p.count == 4)
                    && menu.p.mask != ((1u << menu.p.count) - 1u);
                if (arrival_wait(&pending, &link_state, &q, now, block)) continue;
            }
        }
        if (nr_is_rel_payload(&link_state, q.data, q.n)) {
            uint32_t sender = 0, dest = 0;
            const uint8_t *words = NULL;
            size_t word_bytes = 0;
            uint8_t tr_raw[RFU_REL_TRAILER_LEN];
            if (!nr_ds_rel_accept(&link_state, q.data, q.n, &sender, &dest,
                                  &words, &word_bytes, tr_raw))
                continue;
            rfu_rel_trailer_t tr;
            rfu_rel_decode_trailer(tr_raw, &tr);
            struct deliver_ctx dc = {.feed = feed, .now = now};
            rfu_rel_on_rx(&rel_state, (uint32_t)now, sender, dest,
                          words, word_bytes, &tr, fwd_rel_deliver_cb, &dc);
            fwd_rel_pump_txq(now);
            continue;
        }
        enum nr_phase prev = link_state.phase;
        bool closing = link_state.close_seen;
        bool quiet = link_state.close_quiet;
        if (!nr_ds(&link_state, q.data, q.n, now, &o)) continue;
        if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from parent or echo\n");
        if (!quiet && link_state.close_quiet) ldn_wire_printf("NATIVE close quiet: local empty replies\n");
        if (link_state.close_seen && link_state.phase != CLOSED && q.n > 48u)
            log_close_parent_ops_words(q.data + 48, q.n - 48u);
        if (o.nrfu == 36) fwd_ads++;
        else fwd_rx++;
        if (o.nrfu == RFU_MAX) {
            mt_observe(&menu, true, o.rfu + 12, o.rfu[11], now);
            fwd_parent++;
            fwd_last_parent_ms = now;
        } else if (prev == JOINING && link_state.phase == LINKED) {
            mt_start(&menu, now);
            fwd_last_parent_ms = now;
            rel_txq_reset();
            if (link_state.reliable) {
                rfu_rel_bind(&rel_state, link_state.child, link_state.host);
                pending = (struct arrivals){0};
            } else {
                rfu_rel_reset(&rel_state);
            }
        }
        if (prev != link_state.phase) {
            if (link_state.phase == LINKED)
                ldn_wire_printf("NATIVE joined rel=%u\n", (unsigned)link_state.reliable);
            else
                ldn_wire_printf("NATIVE %s\n", link_state.phase == BEACON ? "trade beacon" : "ds left");
        }
        fwd_transmit(&o);
        if (o.nrfu) feed(o.rfu, o.nrfu);
        if (link_state.phase == CLOSED) {
            rfu_rel_reset(&rel_state);
            rel_txq_reset();
            menu_end("ds");
        }
        if (prev == SEARCH || link_state.phase == CLOSED) break;
    }

    if (link_state.reliable && (link_state.phase == LINKED || link_state.phase == DRAINING)) {
        fwd_rel_pump_txq(now);
        rfu_rel_tick(&rel_state, (uint32_t)now, fwd_rel_tx_cb, NULL);
    }
    if (link_state.phase == LINKED && !link_state.close_seen &&
        trade_shim_menu_poll(now, gpio_get_level(GPIO_NUM_0) == 0) &&
        nr_menu_leave(&link_state, &o)) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
        menu_end("manual");
        fwd_transmit(&o);
        feed(o.rfu, o.nrfu);
        return;
    }
    enum nr_phase before_tick = link_state.phase;
    nr_tick(&link_state, now, &o);
    if (before_tick == DRAINING && o.nds) ldn_wire_printf("NATIVE close grace expired: sending Leave\n");
    else if (before_tick == LINKED && o.nds) ldn_wire_printf("NATIVE close deadline expired: sending Leave\n");
    fwd_transmit(&o);
    if (o.nrfu) {
        if (before_tick == JOINING) ldn_wire_printf("NATIVE join timeout\n");
        feed(o.rfu, o.nrfu);
    }
    if (link_state.phase == CLOSED) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
        menu_end("deadline");
    }
    if (now - last_report >= 5000) {
        last_report = now;
        if (link_state.phase == LINKED && now - fwd_last_parent_ms >= 5000)
            ldn_wire_printf("NATIVE parent gap ms=%lld child_gap_ms=%lld close=%u\n",
                            (long long)(now - fwd_last_parent_ms),
                            (long long)(now - link_state.last_child_ms),
                            (unsigned)link_state.close_seen);
        ldn_wire_printf("NATIVE phase=%d rel=%u ads=%u rx=%u tx=%u err=%u old=%u gaps=%u overflow=%u parent=%u child=%u hb=%u rtx=%u ack=%u ooo=%u dup=%u qdrop=%u minheap=%u\n",
                        (int)link_state.phase, (unsigned)link_state.reliable, fwd_ads, fwd_rx,
                        fwd_tx, fwd_errors, (unsigned)link_state.repeats,
                        (unsigned)link_state.seq_gaps, (unsigned)atomic_load(&overflow),
                        fwd_parent, fwd_child, fwd_hb,
                        (unsigned)(rel_state.stats.tx_retx_fast + rel_state.stats.tx_retx_norm),
                        (unsigned)rel_state.stats.tx_ack_only,
                        (unsigned)rel_state.stats.rx_ooo,
                        (unsigned)rel_state.stats.rx_dup,
                        rel_txq_drops, (unsigned)esp_get_minimum_free_heap_size());
    }
}

static void poll_rev(native_feed_fn feed, int64_t now) {
    if (!atomic_load(&active_channel)) return;
    struct packet q;
    struct nrev_out o;
    for (int i = 0; i < 8; i++) {
        if (!xQueueReceive(inbox, &q, 0)) break;
        /* Auto-detect Ruby/Sapphire/Emerald L+R+Y Virtual Link Cable (RSLK ADV)
           when no FireRed RFU child has joined yet! */
        if ((rev_state.phase == REV_IDLE || rev_state.phase == REV_ADVERTISING) &&
            ncable_is_rslk_adv(q.data, q.n)) {
            if (enter_rev_cable_mode(q.data, q.n, now)) return;
            continue;
        }
        if (nrev_is_rel_payload(&rev_state, q.data, q.n)) {
            uint32_t sender = 0, dest = 0;
            const uint8_t *words = NULL;
            size_t word_bytes = 0;
            uint8_t tr_raw[RFU_REL_TRAILER_LEN];
            if (!nrev_ds_rel_accept(&rev_state, q.data, q.n, &sender, &dest,
                                    &words, &word_bytes, tr_raw))
                continue;
            rfu_rel_trailer_t tr;
            rfu_rel_decode_trailer(tr_raw, &tr);
            struct deliver_ctx dc = {.feed = feed, .now = now};
            rfu_rel_on_rx(&rel_state, (uint32_t)now, sender, dest,
                          words, word_bytes, &tr, rev_rel_deliver_cb, &dc);
            rev_rel_pump_txq(now);
            continue;
        }
        enum nrev_phase prev = rev_state.phase;
        if (!nrev_from_ds(&rev_state, q.data, q.n, now, &o)) continue;
        rev_rx++;
        if (o.reset_rel) {
            rfu_rel_reset(&rel_state);
            rel_txq_reset();
        }
        if (prev != rev_state.phase) {
            if (rev_state.phase == REV_JOINING)
                ldn_wire_printf("NATIVE_REV ds join child=%08x rel_offer=%u\n",
                                (unsigned)rev_state.child, (unsigned)rev_state.reliable);
            else if (rev_state.phase == REV_ADVERTISING && prev == REV_LINKED)
                ldn_wire_printf("NATIVE_REV ds left: back to advertising\n");
        }
        if (o.nds) rev_transmit_raw(o.ds, o.nds);
        if (o.nrfu) {
            if (o.nrfu == RFU_MAX) rev_child++;
            feed(o.rfu, o.nrfu);
        }
    }

    if (rev_state.reliable && rev_state.phase == REV_LINKED) {
        rev_rel_pump_txq(now);
        rfu_rel_tick(&rel_state, (uint32_t)now, rev_rel_tx_cb, NULL);
    }

    enum nrev_phase before_tick = rev_state.phase;
    nrev_tick(&rev_state, now, &o);
    if (o.reset_rel) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
    }
    if (before_tick == REV_JOINING && rev_state.phase != REV_JOINING)
        ldn_wire_printf("NATIVE_REV join timeout: back to advertising\n");
    if (o.nds) {
        if (rev_state.phase == REV_ADVERTISING && o.nds == 72u) rev_adv_tx++;
        rev_transmit_raw(o.ds, o.nds);
    }

    if (now - last_report >= 5000) {
        last_report = now;
        ldn_wire_printf("NATIVE_REV phase=%d ch=%u rel=%u adv=%u rx=%u tx=%u err=%u idle=%u p=%u c=%u rtx=%u ack=%u ooo=%u dup=%u qdrop=%u ovf=%u minheap=%u\n",
                        (int)rev_state.phase, (unsigned)rev_state.channel,
                        (unsigned)rev_state.reliable, rev_adv_tx, rev_rx, rev_tx, rev_errors,
                        (unsigned)rev_state.idle_replies, rev_parent, rev_child,
                        (unsigned)(rel_state.stats.tx_retx_fast + rel_state.stats.tx_retx_norm),
                        (unsigned)rel_state.stats.tx_ack_only,
                        (unsigned)rel_state.stats.rx_ooo,
                        (unsigned)rel_state.stats.rx_dup,
                        rel_txq_drops, (unsigned)atomic_load(&overflow),
                        (unsigned)esp_get_minimum_free_heap_size());
    }
}

static void poll_rev_cable(native_feed_fn feed, int64_t now_ms) {
    if (!atomic_load(&active_channel)) return;
    /* Drain any RFU1 frames queued during rev_cable_from_switch() non-reentrantly first. */
    cable_flush_queues(feed);

    struct packet q;
    for (int i = 0; i < 8; i++) {
        if (!xQueueReceive(inbox, &q, 0)) break;
        enum ncable_phase prev = cable_st.phase;
        if (!ncable_from_ds(&cable_st, q.data, q.n, now_ms)) continue;
        if (prev != cable_st.phase) {
            if (cable_st.phase == NCABLE_LINKED)
                ldn_wire_printf("NATIVE_CABLE ds linked id=%04x win2=%u\n",
                                (unsigned)cable_st.ds_id, (unsigned)cable_st.peer_win2);
            else if (prev == NCABLE_LINKED)
                ldn_wire_printf("NATIVE_CABLE ds left/reset (resets=%u)\n",
                                (unsigned)cable_st.rslk_resets);
        }
        cable_flush_queues(feed);
    }

    ncable_tick(&cable_st, now_ms, esp_timer_get_time());
    cable_flush_queues(feed);

    if (cable_st.linked_reported != cable_last_linked) {
        cable_last_linked = cable_st.linked_reported;
        ldn_wire_printf("NATIVE_CABLE switch wireless %s\n", cable_last_linked ? "UP" : "DOWN");
    }

    if (now_ms - last_report >= 5000) {
        last_report = now_ms;
        ldn_wire_printf("NATIVE_CABLE phase=%d ch=%u air=%d seq=%u/%u rx=%u tx=%u retx=%u rst=%u err=%u drop=%u/%u ovf=%u minheap=%u\n",
                        (int)cable_st.phase, (unsigned)cable_st.channel, cable_st.ct.link,
                        (unsigned)cable_st.ds_expected_seq, (unsigned)cable_st.bridge_next_seq,
                        (unsigned)cable_st.rx_frames, (unsigned)cable_st.tx_frames,
                        (unsigned)cable_st.retx_replies, (unsigned)cable_st.rslk_resets,
                        cable_tx_errors, (unsigned)cable_st.ds_q_drops,
                        (unsigned)cable_st.rfu_q_drops, (unsigned)atomic_load(&overflow),
                        (unsigned)esp_get_minimum_free_heap_size());
    }
}

void native_poll(native_feed_fn feed) {
    if (!inbox) return;
    int64_t now = millis();
    const unsigned m = atomic_load(&active_mode);
    if (m == MODE_AUTO) poll_auto(feed, now);
    else if (m == MODE_FWD) poll_fwd(feed, now);
    else if (m == MODE_REV) poll_rev(feed, now);
    else if (m == MODE_REV_CABLE) poll_rev_cable(feed, now);
}
