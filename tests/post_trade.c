/* Standalone replay against the exact C shim used in the firmware. No game data. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "trade_shim.h"

enum { INIT=0x8800, FRAG=0x8900, REQ=0xa100, ROUND=0x6600, CLOSE=0x5f00 };
static unsigned get(const uint8_t *p) { return p[0]+256u*p[1]; }
static void put(uint8_t *p, unsigned v) { p[0]=v; p[1]=v>>8; }
static uint8_t out[73];
static uint8_t sample(unsigned i) { return (uint8_t)(i*71+13); }
static void parent(unsigned cmd,unsigned val,int ms,bool held) {
    uint8_t f[73]={0x46,0,5};
    put(f+3,cmd);
    put(f+5,val);
    if(cmd==INIT) put(f+7,0x80);
    if (held && (cmd&0xff00)==FRAG) {
        for(unsigned j=0;j<12;j++) f[5+j]=sample((cmd&255)*12+j);
        f[5]^=val;
    }
    put(f+17,0xbe00); /* unrelated echo must survive */
    put(f+19,0x12);
    trade_shim_lead_parent(f,sizeof f,ms);
    assert(get(f+17)==0xbe00 && get(f+19)==0x12);
    if (held) assert(!memcmp(f+3,(uint8_t[14]){0},14));
    else assert(get(f+3)==cmd);
}
static void barrier(int ms) {
    uint8_t child[16]={0x0e,0x10,0,0x66,6,0}, reply[146];
    bool forward=false;
    assert(trade_shim_lead_child(child,16,ms,reply,sizeof reply,&forward)==73);
    assert(forward && get(child+4)==0xffff && get(reply+3)==ROUND && get(reply+5)==6);
}
static void prepare(void) {
    trade_shim_reset();
    parent(REQ,4,10,false); /* previous ribbon request */
    parent(INIT,4,20,false);
    for(int i=0;i<4;i++)parent(FRAG+i,10+i,40+i*16,false);
    parent(INIT,2,200,false);
    parent(FRAG,0xdcba,240,false);
    parent(FRAG+1,0,260,false);
    for(int i=1;i<=5;i++)parent(ROUND,i,i*1000,false);
}
static size_t poll(int t) { return trade_shim_lead_inject(t,out,sizeof out); }
static void start(void) {
    parent(REQ,1,5110,true);
    parent(INIT,17,5120,true);
}
static void fill(int missing) {
    for(int i=0;i<17;i++)if(i!=missing)parent(FRAG+i,0,5140+i*17,true);
}
static void release(int t, unsigned request) {
    assert(trade_shim_lead_inject(t,out,72)==0);
    assert(poll(t)==73 && get(out+3)==INIT && get(out+5)==17 && get(out+7)==0x80);
    assert(!memcmp(out+17,(uint8_t[14]){0},14));
    /* A late packet cannot mutate the block that has already been released. */
    parent(FRAG+12,7,t+1,true);
    for(unsigned i=0;i<17;i++) {
        assert(poll(t+(i+1)*17)==73 && get(out+3)==FRAG+i);
        for(unsigned j=0;j<12;j++) assert(out[5+j]==sample(i*12+j));
    }
    assert(poll(t+306)==73 && get(out+3)==REQ && get(out+5)==request);
    assert(!poll(t+307));
}
static void tagged_echo_close(void) {
    for(unsigned tag=0;tag<8;tag++) {
        prepare(); barrier(5100); start(); fill(-1);
        assert(poll(5500)==73);
        uint8_t frame[73]={0x46,0,5};
        put(frame+17,CLOSE | (tag<<5));
        trade_shim_lead_parent(frame,sizeof frame,5501);
        assert(get(frame+17)==(CLOSE | (tag<<5)));
        assert(!poll(5520) && !poll(12000));
        /* A late request must not restart synthetic block traffic. */
        parent(REQ,1,12001,false);
        assert(!poll(19000));
    }
    /* Reject a spurious CLOSE in a short UNI slot, then accept the real
       tagged close. The next new session must be able to replay again. */
    prepare(); barrier(5100); start(); fill(-1); assert(poll(5500)==73);
    {
        uint8_t child[16]={0x0d,0x10,0xe0,0x5f}, reply[146];
        bool forward=false;
        assert(!trade_shim_lead_child(child,16,5501,reply,sizeof reply,&forward));
        assert(forward && poll(5520)==73 && get(out+3)==FRAG);
        child[0]=14;
        assert(!trade_shim_lead_child(child,16,5521,reply,sizeof reply,&forward));
        assert(forward && !poll(5540) && !poll(11000));
    }
    /* Low five bits are significant, and parent slot 0 has no child tag. */
    prepare(); barrier(5100); start(); fill(-1); assert(poll(5500)==73);
    uint8_t other[73]={0x46,0,5};
    put(other+3,0x5fa0); put(other+17,0x5fa1);
    trade_shim_lead_parent(other,sizeof other,5501);
    assert(poll(5520)==73 && get(out+3)==FRAG);
    /* A changed INIT still blocks replay until we know which words may vary. */
    prepare(); barrier(5100); start();
    uint8_t init[73]={0x46,0,5};
    put(init+3,INIT); put(init+5,17); put(init+7,0x80); put(init+15,1);
    trade_shim_lead_parent(init,sizeof init,5121);
    fill(-1); assert(!poll(5500) && !poll(66000));
    puts("PASS 8 tagged close echoes, late request, near misses, conflicting INIT");
}

/* Synthetic UNI frames. Match the measured spacing between the first child
   block and the second parent request. The late tail is a fault injection. */
static void childop(unsigned op,unsigned val,int ms) {
    uint8_t f[16]={14,16}, before[16],reply[146]={0};
    put(f+2,op); put(f+4,val);
    if((op&0xff1f)==INIT) put(f+6,0x81);
    memcpy(before,f,16);
    bool forward=false;
    assert(!trade_shim_lead_child(f,16,ms,reply,sizeof reply,&forward));
    assert(forward && !memcmp(before,f,16));
}
static void second_party(int missing) {
    prepare(); barrier(5100); start(); fill(-1); release(5500,1);
    childop(INIT|0x60,17,5886);
    for(int i=0;i<17;i++) if(i!=missing)
        childop((FRAG+i)|((i%8)<<5),i+1,5926+30*i);
    parent(REQ,1,7046,false); parent(INIT,17,7076,false);
    for(int i=0;i<17;i++) parent(FRAG+i,0,7110+64*i,false);
}
static void check_request(int ms) {
    assert(poll(ms)==73 && get(out+3)==REQ && get(out+5)==1);
    assert(!memcmp(out+7,(uint8_t[66]){0},66)); /* never re-send party bytes */
}
static void late_tail(void) {
    for(int tag=0;tag<8;tag++) {
        second_party(-1);
        childop((FRAG+16)|(tag<<5),17,8200);
        assert(!poll(8545)); check_request(8546);
        childop(INIT,17,8600); childop(INIT|0xe0,17,8620);
        childop(FRAG,1,8640); assert(!poll(10900)); /* partial answer */
        for(int i=1;i<17;i++) childop(FRAG+i,i+1,10910+25*i);
        parent(REQ,1,12000,false);
        parent(INIT,17,12040,false);
        for(int i=0;i<16;i++) parent(FRAG+i,0,12050+55*i,false);
        childop(FRAG+16,17,13200);
        assert(!poll(13500)); /* missing one parent fragment */
        parent(FRAG+16,0,13501,false); check_request(13502);
        childop(INIT,17,13530);
        for(int i=0;i<17;i++) childop(FRAG+i,i+1,13560+25*i);
        assert(!poll(17000));
    }
    second_party(-1);
    for(int i=0;i<3;i++){
        childop(0x89f0,17,8520+1500*i); check_request(8546+1500*i);
    }
    assert(!poll(15000) && !poll(25000));
    second_party(-1); childop(0x89f0,18,8200); assert(!poll(12000)); /* different data */
    second_party(3); childop(0x89f0,17,8200); assert(!poll(12000)); /* no proof of completion */
    second_party(-1); childop(0x89f0,17,8200); childop(INIT,17,8240); assert(!poll(12000));
    second_party(-1); childop(0x89f0,17,8200); childop(INIT,4,8240); assert(!poll(12000));
    second_party(-1); childop(0x89f0,17,8200); parent(CLOSE,0,8250,false); assert(!poll(12000));
    second_party(-1); childop(0x89f0,17,8200); trade_shim_reset(); assert(!poll(12000));
    second_party(-1); parent(REQ,99,8200,false); assert(!poll(12000));
    second_party(-1); parent(ROUND,7,8200,false); assert(!poll(12000));
    /* Exact live-hardware bug: Switch resends prior tail (idx 16) AND prior idx 2 with exact
       batch-1 bytes before batch-2 INIT -> both discounted as prior_frag, REQ retry fires! */
    second_party(-1); childop(0x89f0,17,8200); childop(0x8902,3,8201); check_request(8546);
    /* Different bytes on idx 2 (NOT matching batch-1 idx 2) -> uncertain, blocks retry! */
    second_party(-1); childop(0x89f0,17,8200); childop(0x8902,99,8201); assert(!poll(12000));
    /* All 5 post-trade batches (17, 17, 17, 19, 4): late prior_frag crossing into batch 4 (req=3) */
    second_party(-1);
    childop(INIT,17,7500);
    for(int i=0;i<17;i++) childop(FRAG+i,i+1,7520+20*i);
    parent(REQ,1,8100,false); parent(INIT,17,8120,false);
    for(int i=0;i<17;i++) parent(FRAG+i,0,8140+20*i,false);
    childop(INIT,17,8130);
    for(int i=0;i<17;i++) childop(FRAG+i,i+101,8150+20*i);
    parent(REQ,3,8800,false); parent(INIT,19,8820,false);
    for(int i=0;i<19;i++) parent(FRAG+i,0,8840+20*i,false);
    childop(FRAG+5,106,8830); /* exact match to batch-3 idx 5 -> discounted */
    assert(poll(10300)==73 && get(out+3)==REQ && get(out+5)==3);
    childop(INIT,19,10350);
    for(int i=0;i<19;i++) childop(FRAG+i,i+201,10370+20*i);
    parent(REQ,4,11000,false); parent(INIT,4,11020,false);
    for(int i=0;i<4;i++) parent(FRAG+i,0,11040+20*i,false);
    childop(FRAG+18,219,11030); /* exact match to batch-4 idx 18 -> discounted */
    assert(poll(12500)==73 && get(out+3)==REQ && get(out+5)==4);
    childop(INIT,4,12550);
    for(int i=0;i<4;i++) childop(FRAG+i,i+1,12570+20*i);
    assert(!poll(15000));
    second_party(-1); childop(INIT,17,8200); childop(0x89f0,17,8250); assert(!poll(12500));
    second_party(-1); childop(0x89f0,17,8200); parent(INIT,2,8300,false); assert(!poll(12000));
    second_party(-1); childop(0x89f0,17,8200); parent(REQ,3,8300,false);
    childop(INIT,19,8410); assert(!poll(13000)); /* mail transfer */
    second_party(-1); childop(0x89f0,17,8200);
    parent(0,0,10000,false); parent(0,0,10010,false); check_request(10011);
    second_party(-1); check_request(8546); /* lost request with no child traffic */
    puts("PASS post-save batch 2/3, tags, byte preservation, retry cap, partial, stale, reset");
}

#include "menu_recovery.h"
#include "entry_repair.h"
int main(void) {
    recoveries(); escape_test(); entry_repair();
    late_tail();
    tagged_echo_close();
    prepare(); barrier(5100);
    assert(!poll(5251) && !poll(10500)); /* previous ribbons and confirmation discarded */
    prepare(); barrier(5100); parent(REQ,1,5200,true);
    assert(!poll(5251) && !poll(10700)); /* never issue a bare request */
    prepare(); start(); fill(-1);
    assert(!poll(11000)); /* timeout cannot stand in for the Switch */
    barrier(11100); assert(!poll(11249)); release(11250,1);
    prepare(); start(); fill(-1); barrier(5500);
    assert(!poll(5649)); release(5650,1);
    prepare(); barrier(5100); parent(REQ,0,5110,true); parent(INIT,17,5120,true);
    fill(-1); release(5500,0);
    for (int missing=0;missing<17;missing++) {
        prepare(); barrier(5100); start(); fill(missing);
        assert(!poll(5600) && !poll(10050));
        parent(REQ,1,10060,true); parent(INIT,17,10070,true);
        parent(FRAG+missing,0,10080,true);
        parent(FRAG+missing,0,10090,true);
        release(10100,1);
    }
    prepare(); barrier(5100); start();
    for (unsigned k=0;k<17;k++) parent(FRAG+(7*k)%17,0,5140+k*17,true);
    release(5500,1);
    prepare(); barrier(5100); start(); fill(-1); parent(FRAG+3,1,5500,true);
    assert(!poll(5501) && !poll(11000));
    prepare(); barrier(5100); start(); parent(FRAG+17,0,5130,true); fill(-1);
    assert(!poll(11000));
    prepare(); barrier(5100); parent(REQ,4,5120,true); start(); fill(-1);
    assert(!poll(11000));
    prepare(); barrier(5100); parent(REQ,1,5120,true); parent(INIT,2,5130,true);
    fill(-1); assert(!poll(11000));
    prepare(); barrier(5100); start(); fill(-1); assert(poll(5500)==73);
    parent(CLOSE,6,5501,false); assert(!poll(5510) && !poll(12000));
    prepare(); barrier(5100); start(); fill(-1); trade_shim_reset();
    assert(!poll(12000));
    /* Verbatim 14-byte INIT slot replay (preserves gSendCmd[2..6] exactly). */
    prepare(); barrier(5100); parent(REQ,1,5110,true);
    {
        uint8_t f[73]={0x46,0,5};
        put(f+3,INIT); put(f+5,17); put(f+7,0x80); put(f+9,0x1234);
        trade_shim_lead_parent(f,sizeof f,5120);
        assert(!memcmp(f+3,(uint8_t[14]){0},14));
        fill(-1);
        assert(poll(5500)==73 && get(out+3)==INIT && get(out+5)==17 && get(out+7)==0x80 && get(out+9)==0x1234);
    }
    puts("PASS post-trade: old requests, 17 gap positions, duplicates, verbatim INIT, byte integrity, close/reset");
}
