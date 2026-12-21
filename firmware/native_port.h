#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef void (*native_feed_fn)(const uint8_t *, size_t);
static inline bool native_host_only(void) { return true; }
void native_init(void);
void native_reset(void);
void native_rx(const void *packet);
void native_host_ready(void);
void native_poll(native_feed_fn feed);
bool native_armed(void);
bool native_accepting(void);
bool native_draining(void);
bool native_from_switch(const uint8_t *frame, size_t size);
