#include "native_core.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

/* Synthetic, locally administered addresses and random-looking payloads. */
static const uint8_t host[6] = {2,1,4,7,11,18}, ap[6] = {2,6,5,4,3,2};
static uint8_t d[DS_MAX], r[RFU_MAX];
static struct nr_link s;
static struct nr_out o;

static void put(uint8_t *p, unsigned v) {
    p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24;
}
static void net(uint8_t *p, unsigned v) {
    p[3]=v; p[2]=v>>8; p[1]=v>>16; p[0]=v>>24;
}
static size_t wire(unsigned type, unsigned seq, unsigned words) {
    memset(d,0,sizeof d);
    d[0]=8;
    if (type==1) memset(d+4,255,6);
    else memcpy(d+4,ap,6);
    memcpy(d+10,host,6);
    memcpy(d+16,"\x02GRRFU",6);
    memcpy(d+24,"GFR1",4);
    put(d+28,seq);
    put(d+32,type);
    put(d+36,nr_endpoint(host)|9);
    put(d+40,type==1 ? 0 : s.child);
    put(d+44,words);
    return 48+4*words;
}
static void beacon(unsigned seq) {
    wire(1,seq,6);
    d[48]=2; d[50]=0x82; d[51]=0x13;
    d[60]=4; d[64]=0xbb; d[65]=255;
    d[63]=(uint8_t)~(d[50]+d[51]+d[64]+d[65]);
}
static void command(unsigned type, unsigned arg) {
    memset(r,0,sizeof r);
    memcpy(r,"RFU1",4);
    net(r+4,type); net(r+8,arg);
}
static void ready(void) {
    s=(struct nr_link){0};
    beacon(11);
    assert(nr_ds(&s,d,72,0,&o) && o.nrfu==36 && !o.nds);
    assert(s.phase==BEACON && !memcmp(o.rfu,"RFU1\0\0\0\0",8));
    for (int i=0;i<24;i++) assert(o.rfu[12+i]==d[48+(i^3)]);
    assert(!nr_host_ready(&s,host,2));
    assert(nr_host_ready(&s,ap,2));
    assert(s.phase==READY && s.child==(nr_endpoint(ap)|2));
}
static void join(void) {
    ready();
    command(1,s.host);
    assert(nr_switch(&s,r,16,100,&o) && o.nds==52 && !o.nrfu);
    assert(o.ds[44]==1 && o.ds[48]==0x31 && o.ds[49]==0x4c && o.ds[50]==0x45 && o.ds[51]==0x52);
    assert(!memcmp(o.ds+4,host,6) && !memcmp(o.ds+10,ap,6));
    assert(o.ds[32]==2 && o.ds[28]==1 && s.phase==JOINING);
}
static void linked(void) {
    join();
    wire(3,12,0);
    assert(nr_ds(&s,d,48,100,&o) && s.phase==LINKED);
    command(2,s.child);
    assert(o.nrfu==16 && !memcmp(o.rfu,r,16));
    assert(!nr_ds(&s,d,48,100,&o) && !o.nrfu && !o.nds);
}
static void discovery(void) {
    beacon(1);
    for (size_t n=0;n<72;n++) assert(!nr_ds(&s,d,n,0,&o));
    assert(!nr_ds(&s,d,76,0,&o));
    const int offsets[]={0,1,10,16,22,24,28,37,40,44,48,63};
    for (size_t i=0;i<sizeof offsets/sizeof *offsets;i++) {
        d[offsets[i]]^=1;
        assert(!nr_ds(&s,d,72,0,&o));
        d[offsets[i]]^=1;
    }
    d[60]=0x44; assert(!nr_ds(&s,d,72,0,&o));
    d[60]=0x84; assert(!nr_ds(&s,d,72,0,&o));
    wire(1,1,2); put(d+48,0x52534c4b);
    assert(!nr_ds(&s,d,56,0,&o) && s.phase==SEARCH);
    ready();
    beacon(12); d[60]|=128;
    assert(nr_ds(&s,d,72,10,&o) && s.phase==READY);
    beacon(13); d[36]^=1;
    assert(!nr_ds(&s,d,72,20,&o) && s.rxseq==12);
    puts("PASS trade discovery, beacon byte order, malformed and foreign frames");
}
static void handshake(void) {
    ready();
    command(1,s.host+1); assert(!nr_switch(&s,r,16,0,&o));
    join();
    assert(!nr_switch(&s,r,16,101,&o));
    nr_tick(&s,219,&o); assert(!o.nds);
    nr_tick(&s,220,&o); assert(o.nds==52 && o.ds[28]==2 && o.ds[32]==2);
    wire(3,12,0); d[40]^=1;
    assert(!nr_ds(&s,d,48,220,&o));
    nr_tick(&s,2500,&o);
    assert(o.nrfu==16 && o.rfu[7]==3 && o.nds==48 && o.ds[32]==5 && s.phase==CLOSED);
    d[40]^=1; assert(!nr_ds(&s,d,48,2500,&o));
    linked();
    nr_tick(&s,90000,&o); assert(!o.nds && !o.nrfu && s.phase==LINKED);
    puts("PASS join retries, timeout, stale response, restart and acceptance");
}
static void parent(void) {
    linked();
    for (unsigned b=1;b<=90;b++) {
        size_t n=wire(4,12+b,1+(b+3)/4);
        put(d+48,b);
        for (unsigned i=0;i<b;i++) d[52+i]=(uint8_t)(b+11*i);
        assert(nr_ds(&s,d,n,100+b,&o) && o.nrfu==104 && !o.nds);
        command(5,b); memcpy(r+12,d+52,b);
        assert(!memcmp(o.rfu,r,104));
        d[1]=8;
        assert(!nr_ds(&s,d,n,100+b,&o) && !o.nrfu && s.repeats==b+1);
    }
    wire(4,103,24); put(d+48,91); assert(!nr_ds(&s,d,144,200,&o));
    put(d+48,1); assert(!nr_ds(&s,d,144,200,&o));
    wire(4,103,2); put(d+48,1); put(d+52,255);
    assert(nr_ds(&s,d,56,200,&o) && o.nds==48 && o.ds[32]==4 && o.rfu[12]==255 && s.seq_gaps==0);
    wire(4,106,2); put(d+48,1); put(d+52,255);
    assert(nr_ds(&s,d,56,205,&o) && s.seq_gaps==2);
    s.rxseq=UINT32_MAX; beacon(1); assert(nr_ds(&s,d,72,210,&o));
    beacon(UINT32_MAX); assert(!nr_ds(&s,d,72,220,&o));
    puts("PASS 90 parent sizes, duplicate suppression, null poll and wraparound");
}
static void child(void) {
    linked();
    command(7,s.child); assert(nr_switch(&s,r,16,100,&o) && !o.nds && !o.nrfu);
    for (unsigned b=1;b<=16;b++) {
        command(6,(b<<24)|s.child);
        for (unsigned i=0;i<b;i++) r[12+i]=(uint8_t)(i*13+0x80);
        if (b==2) r[13]=0;
        assert(nr_switch(&s,r,104,100,&o));
        assert(!o.nrfu && o.nds==52+4*((b+3)/4) && o.ds[32]==4 && o.ds[28]==1+b);
        assert(o.ds[48]==0 && o.ds[49]==b && !memcmp(o.ds+52,r+12,b));
        for (size_t i=52+b;i<o.nds;i++) assert(o.ds[i]==0);
    }
    for (size_t n=0;n<104;n++) assert(!nr_switch(&s,r,n,0,&o));
    command(6,s.child); assert(!nr_switch(&s,r,104,0,&o));
    command(6,(17u<<24)|s.child); assert(!nr_switch(&s,r,104,0,&o));
    command(6,0x01010000|s.child); assert(!nr_switch(&s,r,104,0,&o));
    command(4,s.child);
    assert(nr_switch(&s,r,16,200,&o) && o.ds[32]==5 && s.phase==CLOSED);
    assert(!nr_switch(&s,r,16,200,&o));
    linked(); wire(5,13,0); assert(nr_ds(&s,d,48,200,&o) && o.rfu[7]==4 && s.phase==CLOSED);
    puts("PASS 16 child sizes, slot check, heartbeat isolation, both disconnect paths");
}
static void close_trade(void) {
    /* 1. Child close -> Switch disconnects -> DRAINING answers normal & null polls -> timeout */
    linked();
    command(6,(16u<<24)|s.child);
    r[12]=14; r[13]=0x10; r[14]=0xe0; r[15]=0x5f;
    assert(nr_switch(&s,r,104,195,&o) && s.close_seen && !memcmp(o.ds+52,r+12,16));
    command(4,s.child);
    assert(nr_switch(&s,r,16,200,&o) && !o.nds && s.phase==DRAINING);
    assert(!nr_switch(&s,r,16,300,&o)); /* duplicate cannot extend grace */
    size_t pn=wire(4,13,20); put(d+48,73); put(d+52,0x050046);
    assert(nr_ds(&s,d,pn,300,&o) && o.nds==48 && o.ds[32]==4 && !o.nrfu);
    nr_tick(&s,200+CLOSE_GRACE-1,&o); assert(!o.nds && !o.nrfu);
    nr_tick(&s,200+CLOSE_GRACE,&o); assert(o.nds==48 && o.ds[32]==5 && s.phase==CLOSED);
    nr_tick(&s,5000,&o); assert(!o.nds && !o.nrfu);

    /* 2. Parent close (both slot 0 and tagged slot 1 echo) -> Switch goes silent while
          keeping LDN up -> local empty replies keep DS alive until DS sends Leave. */
    for (int slot=0;slot<2;slot++) {
        linked();
        command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10;
        assert(nr_switch(&s,r,104,200,&o));
        size_t n=wire(4,13,20); put(d+48,73); put(d+52,0x050046);
        if (slot==1) d[55+14]=0xa0; /* non-zero child tag bits in echo slot */
        d[56+slot*14]=0x5f;
        assert(nr_ds(&s,d,n,210,&o) && s.close_seen && o.nrfu==104 && !o.nds);
        /* Before CLOSE_QUIET: no synthetic empty reply yet */
        n=wire(4,14,20); put(d+48,73); put(d+52,0x050046);
        assert(nr_ds(&s,d,n,210+CLOSE_QUIET-1,&o) && !o.nds && !s.close_quiet);
        /* At CLOSE_QUIET: Switch silent -> immediate local empty reply! */
        n=wire(4,15,20); put(d+48,73); put(d+52,0x050046);
        assert(nr_ds(&s,d,n,210+CLOSE_QUIET,&o) && o.nds==48 && o.ds[32]==4 && s.close_quiet);
        /* If Switch sends a late child frame, quiet mode clears cleanly */
        command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10;
        assert(nr_switch(&s,r,104,400,&o) && !s.close_quiet);
        /* Switch stops again -> quiet mode resumes, DS cleanly sends Leave */
        n=wire(4,16,20); put(d+48,73); put(d+52,0x050046);
        assert(nr_ds(&s,d,n,400+CLOSE_QUIET,&o) && o.nds==48 && o.ds[32]==4 && s.close_quiet);
        wire(5,17,0);
        assert(nr_ds(&s,d,48,600,&o) && o.rfu[7]==4 && !o.nds && s.phase==CLOSED);
    }

    /* 3. Safety cap: if DS never sends Leave during close silence, CLOSE_SILENCE_MAX closes */
    linked();
    size_t n=wire(4,13,20); put(d+48,73); put(d+52,0x050046); d[56]=0x5f;
    assert(nr_ds(&s,d,n,200,&o) && s.close_seen);
    n=wire(4,14,20); put(d+48,73); put(d+52,0x050046);
    assert(nr_ds(&s,d,n,200+CLOSE_QUIET,&o) && s.close_quiet && o.nds==48);
    nr_tick(&s,200+CLOSE_SILENCE_MAX-1,&o); assert(!o.nds && !o.nrfu && s.phase==LINKED);
    nr_tick(&s,200+CLOSE_SILENCE_MAX,&o); assert(o.nds==48 && o.ds[32]==5 && o.rfu[7]==4 && s.phase==CLOSED);

    /* 4. Unrelated 0x5f byte in block payload must not trigger close_seen */
    linked();
    command(6,(16u<<24)|s.child);
    r[12]=14; r[13]=0x10; r[15]=0x89; r[17]=0x5f;
    assert(nr_switch(&s,r,104,150,&o) && !s.close_seen);
    command(4,s.child);
    assert(nr_switch(&s,r,16,200,&o) && o.nds==48 && s.phase==CLOSED);
    puts("PASS close commands, quiet empty replies, grace deadline, tagged echo, unexpected disconnect");
}
static void close_deadline(void) {
    enum { SILENT, FF_ONLY, IDLE_CHILD, REPEATED_CLOSE, HEARTBEAT_ONLY, NO_CLOSE };
    for (int mode=SILENT;mode<=NO_CLOSE;mode++) {
        linked();
        size_t n=wire(4,13,20); put(d+48,73); put(d+52,0x050046);
        d[69]=0xa0; d[70]=mode==NO_CLOSE ? 0 : 0x5f;
        assert(nr_ds(&s,d,n,200,&o) && s.close_seen==(mode!=NO_CLOSE));
        for(unsigned i=1;i<45;i++) {
            int now=200+100*i;
            if (mode==FF_ONLY) {
                n=wire(4,13+i,2); put(d+48,1); put(d+52,255);
                assert(nr_ds(&s,d,n,now,&o) && o.nds==48 && o.ds[32]==4);
            } else if(mode==IDLE_CHILD || mode==NO_CLOSE) {
                command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10;
                assert(nr_switch(&s,r,104,now,&o));
            } else if(mode==REPEATED_CLOSE) {
                command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10; r[15]=0x5f;
                assert(nr_switch(&s,r,104,now,&o) && s.close_at==200);
            } else if(mode==HEARTBEAT_ONLY) {
                command(7,s.child); assert(nr_switch(&s,r,16,now,&o));
            }
            nr_tick(&s,now,&o);
            assert(s.phase==LINKED && !o.nds && !o.nrfu);
        }
        nr_tick(&s,200+CLOSE_SILENCE_MAX-1,&o);
        assert(s.phase==LINKED && !o.nds && !o.nrfu);
        if(mode==NO_CLOSE) {
            nr_tick(&s,60000,&o);
            assert(s.phase==LINKED && !o.nds && !o.nrfu);
            continue;
        }
        nr_tick(&s,200+CLOSE_SILENCE_MAX,&o);
        assert(s.phase==CLOSED && o.nds==48 && o.ds[32]==5 && o.nrfu==16 && o.rfu[7]==4);
        nr_tick(&s,60000,&o); assert(!o.nds && !o.nrfu);
    }
    /* After Switch disconnect, only the DS needs notification. Never extend the cap. */
    linked();
    command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10; r[15]=0x5f;
    assert(nr_switch(&s,r,104,200,&o) && s.close_seen);
    command(4,s.child);
    assert(nr_switch(&s,r,16,4600,&o) && s.phase==DRAINING);
    nr_tick(&s,4699,&o); assert(!o.nds && !o.nrfu);
    nr_tick(&s,4700,&o); assert(s.phase==CLOSED && o.nds==48 && o.ds[32]==5 && !o.nrfu);
    nr_tick(&s,4800,&o); assert(!o.nds && !o.nrfu);
    linked(); nr_tick(&s,60000,&o);
    assert(s.phase==LINKED && !s.close_seen && !o.nds && !o.nrfu);
    puts("PASS close deadline: silence, FF, idle, heartbeat, retries, draining, no-close and reconnect");
}
static void replay(void) {
    linked();
    for (unsigned i=0;i<18000;i++) {
        int64_t t = 200 + (int64_t)i*1000/60;
        size_t n=wire(4,13+i,5); put(d+48,16); put(d+52,i);
        assert(nr_ds(&s,d,n,t,&o) && !memcmp(o.rfu+12,d+52,16));
        command(6,0x10000000|s.child); put(r+12,i);
        assert(nr_switch(&s,r,104,t,&o) && !memcmp(o.ds+52,r+12,16));
    }
    puts("PASS 18000 synthetic bidirectional rounds (no radio or real-time measurements)");
}
static void manual_leave(void) {
    ready(); assert(!nr_menu_leave(&s,&o) && !o.nds && !o.nrfu);
    linked(); s.close_seen=true; assert(!nr_menu_leave(&s,&o) && s.phase==LINKED);
    s.close_seen=false;
    assert(nr_menu_leave(&s,&o) && s.phase==CLOSED);
    command(4,s.child);
    assert(o.nrfu==16 && !memcmp(r,o.rfu,16) && o.nds==48 && o.ds[32]==5);
    assert(!nr_menu_leave(&s,&o) && !o.nds && !o.nrfu);
    linked();
    puts("PASS manual menu leave: one notification per side, close guard and reconnect");
}
#include "arrival_checks.h"
int main(void) {
    discovery(); handshake(); parent(); child(); close_trade(); close_deadline(); replay();
    manual_leave(); reorder_test();
    /* v0.4.0 REL1 capability negotiation & legacy downgrade */
    join();
    wire(3,12,1); put(d+48,NR_REL_CAP_MAGIC);
    assert(nr_ds(&s,d,52,100,&o) && s.phase==LINKED && s.reliable);
    uint8_t tr[8]={1,0,1,0,0,0,0,0}, outds[DS_MAX]; size_t outn=0;
    uint8_t wbuf[8]={1,0,0,0,255,0,0,0};
    assert(nr_build_rel_frame(&s,wbuf,8,tr,outds,&outn) && outn==64);
    size_t rn=wire(4,13,2); put(d+48,1); put(d+52,255); memcpy(d+rn,tr,8);
    assert(nr_is_rel_payload(&s,d,rn+8));
    uint32_t rs=0,rd=0; const uint8_t *rw=NULL; size_t rwb=0; uint8_t rtr[8];
    assert(nr_ds_rel_accept(&s,d,rn+8,&rs,&rd,&rw,&rwb,rtr) && rwb==8 && rtr[2]==1);
    assert(nr_ds_deliver_payload(&s,rw,rwb,110,&o) && o.nrfu==104 && o.nds==48);
    /* v0.4.0 delayed idle empty-reply: fires at +IDLE_REPLY_MS when Switch is silent,
       cancelled immediately when Switch sends a real child frame. */
    uint8_t pwords[12]={8,0,0,0, 1,2,3,4, 5,6,7,8};
    assert(nr_ds_deliver_payload(&s,pwords,12,200,&o) && o.nrfu==104 && !o.nds && s.idle_reply_pending);
    nr_tick(&s,200+IDLE_REPLY_MS-1,&o); assert(!o.nds && s.idle_reply_pending);
    nr_tick(&s,200+IDLE_REPLY_MS,&o); assert(o.nds==48 && o.ds[32]==4 && !s.idle_reply_pending);
    nr_tick(&s,250,&o); assert(!o.nds);
    assert(nr_ds_deliver_payload(&s,pwords,12,300,&o) && !o.nds && s.idle_reply_pending);
    command(6,(16u<<24)|s.child); r[12]=14; r[13]=0x10;
    assert(nr_switch(&s,r,104,308,&o) && !s.idle_reply_pending);
    nr_tick(&s,300+IDLE_REPLY_MS,&o); assert(!o.nds);
    puts("PASS v0.4.0 REL1 negotiation, frame build/accept, idle empty-reply and legacy downgrade");
    return 0;
}
