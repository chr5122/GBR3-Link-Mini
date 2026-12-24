#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Pure-C, static-memory port of GB-Link-Switch-LDN web/js/cable/translator.js.
 * Translates Gen 3 Link Cable 8-word commands (Ruby/Sapphire/Emerald/FRLG via
 * GBARunner3 L+R+Y Virtual Link Cable) <-> Switch FireRed/LeafGreen wireless RFU1.
 */

enum {
    CT_CMD_WORDS        = 8,
    CT_SLOT_BYTES       = 14,
    CT_FRAG_BYTES       = 12,
    CT_HOST_FRAME_BYTES = 3 + 5 * CT_SLOT_BYTES, /* 73 */
    CT_MAX_FRAGS        = 24,
    CT_MAX_BLOCK_BYTES  = CT_MAX_FRAGS * CT_FRAG_BYTES, /* 288 */
    CT_LP_BLOCK_SIZE    = 60,
    CT_LP_BUFFER_SIZE   = 200,
    CT_CARD_SIZE        = 100,
    CT_CABLE_QUEUE      = 96,
    CT_CHILD_QUEUE      = 8,
    CT_HELD_BLOCKS      = 6,
    CT_KEY_QUEUE        = 48,
    CT_CABLE_PACKET_MS  = 26,
    CT_GBR3_PACKET_MS   = 17
};

/* Cable LinkMain1 command opcodes (word 0). */
enum {
    CT_LINKCMD_SEND_LINK_TYPE     = 0x2222u,
    CT_LINKCMD_READY_EXIT_STANDBY = 0x2ffeu,
    CT_LINKCMD_READY_CLOSE_LINK   = 0x5fffu,
    CT_LINKCMD_CONT_BLOCK         = 0x8888u,
    CT_LINKCMD_INIT_BLOCK         = 0xbbbbu,
    CT_LINKCMD_SEND_HELD_KEYS     = 0xcafeu,
    CT_LINKCMD_SEND_BLOCK_REQ     = 0xccccu
};

/* RFU1 frame types matching pia_bridge.c / native_rev_core.c. */
enum {
    CT_RFU1_BROADCAST   = 0u,
    CT_RFU1_REQUEST     = 1u,
    CT_RFU1_CONNECT_ACK = 2u,
    CT_RFU1_REFUSE      = 3u,
    CT_RFU1_DISCONNECT  = 4u,
    CT_RFU1_HOST_SEND   = 5u,
    CT_RFU1_CLIENT_SEND = 6u
};

typedef struct {
    void (*send_frame)(void *ctx, const uint8_t *payload, size_t len);
    void (*connect_room)(void *ctx, uint16_t devid);
    void (*disconnect_room)(void *ctx);
    void (*on_linked)(void *ctx, bool linked);
    void (*log_msg)(void *ctx, const char *msg);
    void *ctx;
} ct_callbacks_t;

typedef struct {
    uint8_t code;
    double count;
} ct_key_run_t;

typedef struct {
    ct_key_run_t runs[CT_KEY_QUEUE];
    unsigned len;
} ct_key_runs_t;

typedef struct {
    uint8_t codes[CT_KEY_QUEUE];
    unsigned len;
} ct_key_queue_t;

typedef struct {
    uint8_t count;
    uint32_t flags;
    bool receiving;
    bool done;
    int last_index;
    uint8_t buf[CT_MAX_BLOCK_BYTES];
    int heard_at;
    uint8_t repairs;
    uint8_t need;
} ct_recv_t;

typedef struct {
    bool active;
    uint8_t state;
    uint8_t count;
    uint8_t index;
    unsigned init_sends;
    unsigned hold_sends;
    unsigned rr;
    uint8_t data[CT_MAX_BLOCK_BYTES];
    bool is_link_player;
    bool is_card;
    bool is_battle_lp;
} ct_send_t;

typedef struct {
    uint8_t mode;
    bool initiated;
    bool timed_out;
    int host_count;
    int local_count;
    int since_host;
    int since_initiate;
    int burst_for;
    int burst_n;
    int rounds;
} ct_barrier_t;

typedef struct {
    uint8_t state;
    uint8_t phase;
    uint8_t n[4];
    uint8_t now[4];
    int remain;
    uint8_t src[26];
    uint8_t header[7];
} ct_ni_t;

typedef struct {
    uint16_t size;
    uint8_t data[CT_MAX_BLOCK_BYTES];
    bool is_link_player;
    bool is_card;
    bool is_battle_lp;
} ct_child_block_t;

typedef struct {
    uint16_t size;
    uint8_t data[CT_MAX_BLOCK_BYTES];
} ct_held_block_t;

typedef struct {
    bool valid;
    uint8_t count;
    int until;
    uint8_t data[CT_MAX_BLOCK_BYTES];
} ct_repeat_due_t;

typedef struct {
    ct_callbacks_t cb;
    bool hold_join;
    int packet_ms;
    bool join_allowed;
    bool group_seen;
    uint32_t rooms_mask;
    unsigned rooms_count;
    bool several_rooms;
    bool lp_pull_waiting;

    int link; /* -1 idle, 0 SEARCH, 1 CONNECTING, 2 NI, 3 UNI */
    uint16_t host_id;
    int link_frames;
    int silent_frames;
    int connect_frames;

    ct_barrier_t bar;
    ct_recv_t rx0;
    int repair_type; /* -1 = none */
    ct_repeat_due_t repeat_due;
    int pull_at;
    ct_recv_t rx1;
    ct_send_t send;
    ct_ni_t ni;

    ct_child_block_t child_queue[CT_CHILD_QUEUE];
    unsigned child_q_head, child_q_tail, child_q_len;

    uint16_t last_host_op;
    int host_frames;
    int child_frames;
    uint8_t tag;
    uint8_t key_count;

    bool have_ruby_lp;
    bool have_host_lp;
    uint8_t ruby_lp[CT_LP_BLOCK_SIZE];
    uint8_t host_lp[CT_LP_BLOCK_SIZE];
    bool lp_sent_to_host;
    bool lp_send_done;
    bool round0_started;
    bool keys_active;

    ct_key_queue_t ruby_keys;
    ct_key_runs_t host_keys;
    double key_step;
    int key_pushes;
    int key_pops;
    int last_host_key_count;

    uint8_t purpose;
    int close_rounds_left;
    int close_count;
    bool cancel_pending;
    bool cancel_close;
    bool cancel_return;

    bool card_armed;
    int card_at;
    bool card_requested;
    bool have_ruby_card;
    bool card_queued;
    bool card_pull_waiting;
    bool card_send_done;
    bool pending_game_standby;
    uint8_t ruby_card[CT_CARD_SIZE];

    bool exit_key_seen;
    bool host_closed_seen;
    bool room_closed;

    ct_held_block_t held[CT_HELD_BLOCKS];
    unsigned held_len;
    int pending_pull;

    int cable_packets;
    int ready_at;
    bool refusing;
    bool announced;
    uint8_t expect;
    uint16_t pull_type;
    bool session_ruby_lp;
    bool link_closing;
    bool p0_lp_delivered;
    int lp_early_wait;

    uint16_t rx_size;
    uint16_t rx_pos;
    uint8_t rx_buf[CT_MAX_BLOCK_BYTES];

    uint16_t cq[CT_CABLE_QUEUE][CT_CMD_WORDS];
    unsigned cq_head, cq_tail, cq_len;
    unsigned sessions;

    bool host_not_ready;
    bool bypass_nationally;
    uint8_t activity;
    uint8_t battle_state;
    bool battle_round;
} cable_translator_t;

void ct_init(cable_translator_t *ct, const ct_callbacks_t *cb,
             bool hold_join, int packet_ms, bool bypass_nationally);
void ct_cable_reset(cable_translator_t *ct);
void ct_board_frame(cable_translator_t *ct, uint32_t type, uint32_t header,
                    const uint8_t *frame, size_t frame_len);
void ct_game_command(cable_translator_t *ct, const uint16_t cmd[CT_CMD_WORDS]);
bool ct_next_command(cable_translator_t *ct, uint16_t out_cmd[CT_CMD_WORDS]);
void ct_frame(cable_translator_t *ct);
bool ct_is_linked(const cable_translator_t *ct);
