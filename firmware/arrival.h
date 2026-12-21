#pragma once
#include "native_core.h"
#include <string.h>

/* A local GBR3 burst sends its copies at about +2 and +6 ms. Wait only
   on a small gap, not on contiguous traffic. Deliver whole original frames
   in sequence so a late frame never rolls back echoes or crosses an INIT. */
enum { NR_GRACE_MS=10, NR_PENDING=4 };
struct packet { uint8_t n, data[DS_MAX]; };
struct arrivals {
    struct packet q[NR_PENDING];
    unsigned n, waited, recovered, expired;
    int64_t until;
};
static inline uint32_t pkt_seq(const struct packet *p) {
    const uint8_t *b=p->data+28;
    return b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
}
/* Caller drains ready packets before every offer. Invalid and duplicate
   messages go through the normal rejection path without touching the queue. */
static inline bool arrival_wait(struct arrivals *a,const struct nr_link *s,
                                const struct packet *p,int64_t now,bool block) {
    if(s->phase!=LINKED || s->close_seen || (!block && !a->n) || p->n<48) return false;
    uint32_t seq=pkt_seq(p), step=seq-s->rxseq;
    if(step==1 || step==0 || step>=0x80000000u) {
        if(a->n && step==1 && seq!=pkt_seq(&a->q[0])) {
            struct nr_link copy=*s;
            struct nr_out check;
            if(nr_ds(&copy,p->data,p->n,now,&check)) a->recovered++;
        }
        return false;
    }
    if(!a->n && (step>NR_PENDING || p->data[32]!=4)) return false;
    if(a->n>=NR_PENDING) return false;
    struct nr_link copy=*s;
    struct nr_out check;
    if(!nr_ds(&copy,p->data,p->n,now,&check)) return false;
    unsigned i=0;
    while(i<a->n && pkt_seq(&a->q[i])-s->rxseq<step) ++i;
    if(i<a->n && pkt_seq(&a->q[i])==seq) return true;
    if(!a->n) {a->until=now+NR_GRACE_MS; a->waited++;}
    memmove(&a->q[i+1],&a->q[i],(a->n-i)*sizeof(*p));
    a->q[i]=*p;
    a->n++;
    return true;
}
static inline bool arrival_pop(struct arrivals *a,const struct nr_link *s,
                               struct packet *out,int64_t now) {
    if(s->phase!=LINKED || s->close_seen) a->n=0;
    if(!a->n) return false;
    uint32_t step=pkt_seq(&a->q[0])-s->rxseq;
    if(step>1 && step<0x80000000u) {
        if(a->n<NR_PENDING && now<a->until) return false;
        a->expired++;
    }
    *out=a->q[0];
    --a->n;
    memmove(a->q,a->q+1,a->n*sizeof(*out));
    return true;
}
