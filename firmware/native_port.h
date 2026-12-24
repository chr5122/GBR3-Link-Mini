#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef void (*native_feed_fn)(const uint8_t *, size_t);

/* v0.6.0: Automatic triple-mode:
   - NDSL FRLG Leader (ch=11) -> MODE_FWD (v0.4.0)
   - Switch Leader (ch=1/6/11) + NDSL FRLG Child -> MODE_REV (v0.5.0)
   - Switch Leader (ch=1/6/11) + NDSL Ruby/Sapphire/Emerald L+R+Y -> MODE_REV_CABLE (v0.6.0) */
static inline bool native_host_only(void) { return false; }

void native_init(void);
void native_reset(void);
void native_tune_sta_mac(uint8_t mac[6]);
void native_rx(const void *packet);
void native_host_ready(void);
void native_rev_joining(void);
void native_rev_ready(uint8_t channel);
void native_observe_room(uint8_t channel, uint8_t members, uint8_t maximum,
                         uint8_t activity, bool record_ok, const char *host_name);
void native_poll(native_feed_fn feed);
bool native_armed(void);
bool native_accepting(void);
bool native_draining(void);
bool native_from_switch(const uint8_t *frame, size_t size);
