#include "native_port.h"
#include "native_core.h"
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

enum { REL_TXQ_CAP = 16, REL_CHILD_WORDS_MAX = 20 };

struct rel_txq_item {
    uint8_t len;
    uint8_t words[REL_CHILD_WORDS_MAX];
};

static struct arrivals pending;
static QueueHandle_t inbox;
static atomic_bool armed;
static atomic_uint overflow;
static struct nr_link link_state;
static rfu_rel_t rel_state;
static struct rel_txq_item rel_txq[REL_TXQ_CAP];
static unsigned rel_txq_head, rel_txq_tail, rel_txq_drops;
static unsigned ads, rx, tx, errors, generation, parent_frames, child_frames, heartbeats;
static int64_t search_until, last_report, last_parent_ms;
static uint32_t last_close_ops;

static int64_t millis(void) { return esp_timer_get_time()/1000; }

static void rel_txq_reset(void) {
    rel_txq_head = rel_txq_tail = 0;
}

static bool rel_txq_push(const uint8_t *words, size_t len) {
    if (len == 0 || len > REL_CHILD_WORDS_MAX ||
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

static struct mt_log menu;
static void menu_end(const char *reason) {
    if (!menu.active) return;
    menu.active=false;
    ldn_wire_printf("NATIVE reorder waits=%u recovered=%u expired=%u\n",
                    pending.waited,pending.recovered,pending.expired);
    int64_t t=millis();
    ldn_wire_printf("NATIVE menu end=%s ms=%u ageP=%u ageC=%u maxP=%u maxC=%u err=%u overflow=%u gaps=%u rel=%u rtx=%u\n",
        reason,(unsigned)(t-menu.start),(unsigned)(t-menu.p.last),(unsigned)(t-menu.c.last),
        (unsigned)menu.p.gap,(unsigned)menu.c.gap,errors,(unsigned)atomic_load(&overflow),
        (unsigned)link_state.seq_gaps,(unsigned)link_state.reliable,
        (unsigned)(rel_state.stats.tx_retx_fast + rel_state.stats.tx_retx_norm));
    ldn_wire_printf("NATIVE menu last P=%08x/%u C=%08x/%u events=%u\n",
        (unsigned)menu.p.mask,menu.p.count,(unsigned)menu.c.mask,menu.c.count,menu.written);
}
/* Print history only after leaving the session, never in the live frame path. */
static void menu_dump(void) {
    menu_end("reset");
    unsigned start=menu.written>MT_CAP?menu.written-MT_CAP:0;
    for(unsigned i=start;i<menu.written;i++) {
        const struct mt_event *e=&menu.events[i%MT_CAP];
        ldn_wire_printf("NATIVE menu ms=%u %c op=%04x arg=%u mask=%08x\n",
            (unsigned)e->ms,e->dir,(unsigned)e->op,(unsigned)e->arg,(unsigned)e->mask);
    }
    menu.written=0;
}

void native_init(void) {
    const gpio_config_t button = {.pin_bit_mask = 1ULL << GPIO_NUM_0,
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_ERROR_CHECK(gpio_config(&button));
    inbox = xQueueCreate(16,sizeof(struct packet));
    ESP_ERROR_CHECK(inbox ? ESP_OK : ESP_ERR_NO_MEM);
    rfu_rel_init(&rel_state, NULL);
}

void native_reset(void) {
    atomic_store(&armed,false);
    menu_dump();
    pending=(struct arrivals){0};
    link_state = (struct nr_link){0};
    rfu_rel_reset(&rel_state);
    rel_txq_reset();
    rel_txq_drops = 0;
    xQueueReset(inbox);
    atomic_store(&overflow,0);
    ads = rx = tx = errors = 0;
    parent_frames = child_frames = heartbeats = 0;
    last_close_ops = 0;
    ldn_wire_printf("NATIVE idle: hold BOOT for 0.7s then release\n");
}

bool native_armed(void) { return atomic_load(&armed); }

bool native_accepting(void) { return link_state.phase == READY; }
bool native_draining(void) { return link_state.phase == DRAINING; }

static bool pressed(int64_t now) {
    static bool released;
    static int64_t down;
    if (!gpio_get_level(GPIO_NUM_0)) {
        if (released && !down) down = now;
        return false;
    }
    released = true;
    bool hit = down && now - down >= 700;
    down = 0;
    return hit;
}

/* Wi-Fi task: only queue local GBR3 frames, never log or send here. */
void native_rx(const void *packet) {
    if (!packet || !native_armed()) return;
    const wifi_promiscuous_pkt_t *p = packet;
    size_t n = p->rx_ctrl.sig_len;
    if (p->rx_ctrl.rx_state || p->rx_ctrl.channel != 11 || n < 52 || n > DS_MAX+4 ||
        !nr_candidate(p->payload,n-4)) return;
    struct packet q = {.n = (uint8_t)(n-4)};
    memcpy(q.data,p->payload,q.n);
    if (!xQueueSend(inbox,&q,0)) atomic_fetch_add(&overflow,1);
}

/* The remainder executes exclusively in the upstream bridge task. */
void native_host_ready(void) {
    uint8_t mac[6], ch = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&ch,&second) != ESP_OK || ch != 11 ||
        esp_wifi_get_mac(WIFI_IF_AP,mac) != ESP_OK ||
        !nr_host_ready(&link_state,mac,++generation)) {
        link_state.phase = CLOSED;
        ldn_wire_printf("NATIVE host unavailable: channel or endpoint mismatch\n");
        return;
    }
    ldn_wire_printf("NATIVE host ready ch=11\n");
}

static bool transmit_raw(const uint8_t *buf, size_t len) {
    if (!len) return true;
    esp_err_t err = esp_wifi_80211_tx(WIFI_IF_AP, buf, (int)len, true);
    if (err != ESP_OK) {
        if (!errors++) ldn_wire_printf("NATIVE TX error %s\n", esp_err_to_name(err));
        return false;
    }
    tx++;
    return true;
}

static bool transmit(const struct nr_out *o) {
    return transmit_raw(o->ds, o->nds);
}

static bool rel_tx_cb(void *ctx, const uint8_t *payload, size_t len,
                      const rfu_rel_trailer_t *trailer) {
    (void)ctx;
    uint8_t tr_raw[RFU_REL_TRAILER_LEN];
    uint8_t frame[DS_MAX];
    size_t n = 0;
    rfu_rel_encode_trailer(trailer, tr_raw);
    if (!nr_build_rel_frame(&link_state, payload, len, tr_raw, frame, &n))
        return false;
    return transmit_raw(frame, n);
}

static void rel_pump_txq(int64_t now) {
    if (!link_state.reliable || !rel_state.bound) return;
    while (rel_txq_tail != rel_txq_head && rfu_rel_can_send(&rel_state)) {
        const struct rel_txq_item *it = &rel_txq[rel_txq_tail % REL_TXQ_CAP];
        if (!rfu_rel_send(&rel_state, (uint32_t)now, it->words, it->len, rel_tx_cb, NULL))
            break;
        rel_txq_tail++;
    }
}

bool native_from_switch(const uint8_t *frame, size_t size) {
    struct nr_out o;
    int64_t now = millis();
    enum nr_phase prev = link_state.phase;
    bool closing = link_state.close_seen;
    if (!nr_switch(&link_state,frame,size,now,&o)) return false;
    if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from child\n");
    if (prev != link_state.phase)
        ldn_wire_printf("NATIVE %s\n",link_state.phase == JOINING ? "join requested" :
            native_draining() ? "switch left: waiting for DS" : "switch left");
    if (link_state.phase == CLOSED) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
    }
    /* Never reenter feed_rfu1 from the Switch callback. */
    if (link_state.reliable && o.nds > 48u && link_state.phase == LINKED) {
        if (!rel_txq_push(o.ds + 48, o.nds - 48u)) return false;
        rel_pump_txq(now);
    } else {
        if (!transmit(&o)) return false;
    }
    if (prev==LINKED && link_state.phase!=LINKED) menu_end("switch");
    if (o.nds > 48) {
        child_frames++;
        mt_observe(&menu,false,o.ds+52,o.ds[49],now);
    }
    else if (!o.nds && link_state.phase == LINKED) heartbeats++;
    return true;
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

struct rel_deliver_ctx {
    native_feed_fn feed;
    int64_t now;
};

static bool rel_deliver_cb(void *ctx, const uint8_t *payload, size_t len) {
    struct rel_deliver_ctx *dc = ctx;
    struct nr_out o;
    bool closing = link_state.close_seen;
    bool quiet = link_state.close_quiet;
    if (!nr_ds_deliver_payload(&link_state, payload, len, dc->now, &o))
        return true; /* malformed payload: consume so stream cannot deadlock */
    if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from parent or echo\n");
    if (!quiet && link_state.close_quiet) ldn_wire_printf("NATIVE close quiet: local empty replies\n");
    if (link_state.close_seen && link_state.phase != CLOSED)
        log_close_parent_ops_words(payload, len);
    rx++;
    if (o.nrfu == RFU_MAX) {
        mt_observe(&menu, true, o.rfu + 12, o.rfu[11], dc->now);
        parent_frames++;
        last_parent_ms = dc->now;
    }
    transmit(&o);
    if (o.nrfu) dc->feed(o.rfu, o.nrfu);
    return true;
}

void native_poll(native_feed_fn feed) {
    int64_t now = millis();
    if (!native_armed()) {
        if (!pressed(now)) return;
        xQueueReset(inbox);
        search_until = now + 90000;
        last_report = now;
        atomic_store(&armed,true);
        ldn_wire_printf("NATIVE search ch=11 trade only\n");
    }
    if (link_state.phase == SEARCH && now >= search_until) {
        native_reset();
        return;
    }
    struct packet q;
    struct nr_out o;
    for (int i = 0; i < 8; i++) {
        if (link_state.reliable) {
            if (!xQueueReceive(inbox, &q, 0)) break;
        } else {
            if (!arrival_pop(&pending,&link_state,&q,now)) {
                if (!xQueueReceive(inbox,&q,0)) break;
                bool block=menu.active && (menu.p.count==17 || menu.p.count==19 || menu.p.count==4)
                    && menu.p.mask!=((1u<<menu.p.count)-1u);
                if (arrival_wait(&pending,&link_state,&q,now,block)) continue;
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
            struct rel_deliver_ctx dc = {.feed = feed, .now = now};
            rfu_rel_on_rx(&rel_state, (uint32_t)now, sender, dest,
                          words, word_bytes, &tr, rel_deliver_cb, &dc);
            rel_pump_txq(now);
            continue;
        }
        enum nr_phase prev = link_state.phase;
        bool closing = link_state.close_seen;
        bool quiet = link_state.close_quiet;
        if (!nr_ds(&link_state,q.data,q.n,now,&o)) continue;
        if (!closing && link_state.close_seen) ldn_wire_printf("NATIVE close command from parent or echo\n");
        if (!quiet && link_state.close_quiet) ldn_wire_printf("NATIVE close quiet: local empty replies\n");
        if (link_state.close_seen && link_state.phase != CLOSED && q.n > 48u)
            log_close_parent_ops_words(q.data + 48, q.n - 48u);
        if (o.nrfu == 36) ads++;
        else rx++;
        if (o.nrfu == RFU_MAX) {
            mt_observe(&menu,true,o.rfu+12,o.rfu[11],now);
            parent_frames++;
            last_parent_ms = now;
        } else if (prev == JOINING && link_state.phase == LINKED) {
            mt_start(&menu,now);
            last_parent_ms = now;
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
                ldn_wire_printf("NATIVE %s\n",link_state.phase == BEACON ? "trade beacon" : "ds left");
        }
        transmit(&o);
        if (o.nrfu) feed(o.rfu,o.nrfu);
        if (link_state.phase==CLOSED) {
            rfu_rel_reset(&rel_state);
            rel_txq_reset();
            menu_end("ds");
        }
        /* Opening the room synchronously changes the radio interface. */
        if (prev == SEARCH || link_state.phase == CLOSED) break;
    }
    if (link_state.reliable && (link_state.phase == LINKED || link_state.phase == DRAINING)) {
        rel_pump_txq(now);
        rfu_rel_tick(&rel_state, (uint32_t)now, rel_tx_cb, NULL);
    }
    if (link_state.phase == LINKED && !link_state.close_seen &&
        trade_shim_menu_poll(now, gpio_get_level(GPIO_NUM_0) == 0) &&
        nr_menu_leave(&link_state, &o)) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
        menu_end("manual");
        transmit(&o);
        feed(o.rfu,o.nrfu);
        return;
    }
    enum nr_phase before_tick = link_state.phase;
    nr_tick(&link_state,now,&o);
    if (before_tick == DRAINING && o.nds) ldn_wire_printf("NATIVE close grace expired: sending Leave\n");
    else if (before_tick == LINKED && o.nds) ldn_wire_printf("NATIVE close deadline expired: sending Leave\n");
    transmit(&o);
    if (o.nrfu) {
        if (before_tick == JOINING) ldn_wire_printf("NATIVE join timeout\n");
        feed(o.rfu,o.nrfu);
    }
    if (link_state.phase==CLOSED) {
        rfu_rel_reset(&rel_state);
        rel_txq_reset();
        menu_end("deadline");
    }
    if (now-last_report >= 5000) {
        last_report = now;
        /* Observe one-way stalls without treating an idle game as a disconnect. */
        if (link_state.phase == LINKED && now - last_parent_ms >= 5000)
            ldn_wire_printf("NATIVE parent gap ms=%lld child_gap_ms=%lld close=%u\n",
                            (long long)(now-last_parent_ms), (long long)(now-link_state.last_child_ms),
                            (unsigned)link_state.close_seen);
        ldn_wire_printf("NATIVE phase=%d rel=%u ads=%u rx=%u tx=%u err=%u old=%u gaps=%u overflow=%u parent=%u child=%u hb=%u rtx=%u ack=%u ooo=%u dup=%u qdrop=%u minheap=%u\n",
            (int)link_state.phase,(unsigned)link_state.reliable,ads,rx,tx,errors,(unsigned)link_state.repeats,
            (unsigned)link_state.seq_gaps,atomic_load(&overflow),parent_frames,child_frames,heartbeats,
            (unsigned)(rel_state.stats.tx_retx_fast + rel_state.stats.tx_retx_norm),
            (unsigned)rel_state.stats.tx_ack_only,
            (unsigned)rel_state.stats.rx_ooo,
            (unsigned)rel_state.stats.rx_dup,
            rel_txq_drops,
            (unsigned)esp_get_minimum_free_heap_size());
    }
}
