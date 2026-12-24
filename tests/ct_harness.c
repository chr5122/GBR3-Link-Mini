#include "cable_translator.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_hex(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i) printf("%02x", p[i]);
}

static size_t parse_hex(const char *s, uint8_t *out, size_t cap) {
    size_t n = 0;
    while (s[0] && s[1] && n < cap) {
        unsigned v = 0;
        if (sscanf(s, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

static void on_send(void *ctx, const uint8_t *payload, size_t len) {
    (void)ctx;
    printf("CB_SEND ");
    print_hex(payload, len);
    putchar('\n');
}

static void on_connect(void *ctx, uint16_t devid) {
    (void)ctx;
    printf("CB_CONNECT %04x\n", (unsigned)devid);
}

static void on_disconnect(void *ctx) {
    (void)ctx;
    printf("CB_DISCONNECT\n");
}

static void on_linked(void *ctx, bool linked) {
    (void)ctx;
    printf("CB_LINKED %u\n", linked ? 1u : 0u);
}

int main(int argc, char **argv) {
    int packet_ms = CT_GBR3_PACKET_MS;
    bool bypass = true;
    bool hold_join = false;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--packet-ms") == 0) packet_ms = atoi(argv[i + 1]);
        else if (strcmp(argv[i], "--bypass") == 0) bypass = atoi(argv[i + 1]) != 0;
        else if (strcmp(argv[i], "--hold-join") == 0) hold_join = atoi(argv[i + 1]) != 0;
    }

    static cable_translator_t ct;
    ct_callbacks_t cb = {
        .send_frame = on_send,
        .connect_room = on_connect,
        .disconnect_room = on_disconnect,
        .on_linked = on_linked,
        .log_msg = NULL,
        .ctx = NULL,
    };
    ct_init(&ct, &cb, hold_join, packet_ms, bypass);

    char line[1024];
    while (fgets(line, sizeof(line), stdin)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0 || line[0] == '#') continue;

        if (strcmp(line, "RESET") == 0) {
            ct_cable_reset(&ct);
        } else if (strcmp(line, "FRAME") == 0) {
            ct_frame(&ct);
        } else if (strcmp(line, "NEXT") == 0) {
            uint16_t cmd[CT_CMD_WORDS];
            if (ct_next_command(&ct, cmd)) {
                printf("NEXT %04x %04x %04x %04x %04x %04x %04x %04x\n",
                       cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], cmd[5], cmd[6], cmd[7]);
            } else {
                printf("NEXT NULL\n");
            }
        } else if (strncmp(line, "GAME ", 5) == 0) {
            unsigned w[CT_CMD_WORDS] = {0};
            uint16_t cmd[CT_CMD_WORDS] = {0};
            if (sscanf(line + 5, "%x %x %x %x %x %x %x %x",
                       &w[0], &w[1], &w[2], &w[3], &w[4], &w[5], &w[6], &w[7]) == 8) {
                for (int i = 0; i < CT_CMD_WORDS; ++i) cmd[i] = (uint16_t)w[i];
                ct_game_command(&ct, cmd);
            }
        } else if (strncmp(line, "BOARD ", 6) == 0) {
            unsigned type = 0, header = 0;
            char hex[512] = {0};
            int matched = sscanf(line + 6, "%u %x %511s", &type, &header, hex);
            uint8_t buf[256] = {0};
            size_t blen = (matched >= 3 && strcmp(hex, "-") != 0) ? parse_hex(hex, buf, sizeof(buf)) : 0;
            ct_board_frame(&ct, (uint32_t)type, (uint32_t)header, buf, blen);
        }
    }
    return 0;
}
