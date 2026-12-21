#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Observation only. Single bridge task. Never copy team, trainer, key or address data. */
enum { MT_CAP=32 };
struct mt_event { uint32_t ms, mask; uint16_t op, arg; char dir; };
struct mt_side { int64_t last; uint32_t gap, mask; unsigned count, last_op, last_arg; };
struct mt_log {
    struct mt_event events[MT_CAP];
    struct mt_side p,c;
    int64_t start;
    unsigned written;
    bool active;
};
static inline uint16_t mt16(const uint8_t *s) {return s[0] | ((uint16_t)s[1]<<8);}
static inline void mt_start(struct mt_log *t, int64_t now) {
    *t=(struct mt_log){.active=true,.start=now,.p.last=now,.c.last=now};
}
static inline void mt_note(struct mt_log *t, bool parent, unsigned op, unsigned arg,
                           uint32_t mask, int64_t now) {
    t->events[t->written++ % MT_CAP]=(struct mt_event){
        (uint32_t)(now-t->start),mask,(uint16_t)op,(uint16_t)arg,parent?'P':'C'};
}
/* Count unique fragment indices per observed INIT. Repeated INIT before the
   first fragment does not begin a new block. This is local evidence only. */
static inline void mt_observe(struct mt_log *t, bool parent, const uint8_t *f,
                              size_t n, int64_t now) {
    if (!t->active || !f) return;
    struct mt_side *s=parent?&t->p:&t->c;
    if (now>=s->last) {
        unsigned dt=(unsigned)(now-s->last);
        if (dt>s->gap) s->gap=dt;
        s->last=now;
    }
    const uint8_t *slot;
    if(parent) {
        if(n<31) return;
        unsigned h=mt16(f)|((unsigned)f[2]<<16);
        if(((h>>14)&15)!=4 || (h&127)<28 || (h&127)+3>n) return;
        slot=f+3;
    } else {
        if(n!=16 || ((mt16(f)>>10)&15)!=4 || (f[0]&31)!=14) return;
        slot=f+2;
    }
    unsigned op=mt16(slot);
    if(!parent) op&=0xff1f;
    if(!op) return;
    unsigned arg=0;
    if ((op&0xff00)==0x8900) {
        unsigned idx=op&255;
        if(!s->count || idx>=s->count) {
            if(s->last_op!=0x8900) mt_note(t,parent,0x8900,0,s->mask,now);
        } else {
            uint32_t bit=1u<<idx;
            uint32_t all=UINT32_MAX>>(32-s->count);
            if(!(s->mask&bit)) {
                s->mask|=bit;
                if(s->mask==all) mt_note(t,parent,0x8900,s->count,s->mask,now);
            }
        }
        s->last_op=0x8900;
        return;
    }
    switch(op) {
    case 0x8800: case 0xa100: case 0x6600: arg=mt16(slot+2); break;
    case 0x5f00: case 0xed00: case 0xee00: case 0xbe00: case 0x7700: case 0x7800: break;
    default: return;
    }
    if(s->last_op==op && s->last_arg==arg) return;
    mt_note(t,parent,op,arg,s->mask,now);
    if(parent && op==0xa100) {
        /* A new request invalidates both masks, not their timing history. */
        t->p.mask=t->c.mask=0;
        t->p.count=t->c.count=0;
        t->c.last_op=t->c.last_arg=0;
    }
    if(op==0x8800) {
        s->mask=0;
        s->count=arg<=32?arg:0;
    }
    s->last_op=op; s->last_arg=arg;
}
