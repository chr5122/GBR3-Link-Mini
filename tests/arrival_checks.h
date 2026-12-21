#include "arrival.h"

static struct packet payload(unsigned seq) {
    struct packet p={0};
    p.n=wire(4,seq,2);
    put(d+48,4);put(d+52,seq);
    memcpy(p.data,d,p.n);
    return p;
}
static void accept_packet(const struct packet *p,int t) {
    assert(nr_ds(&s,p->data,p->n,t,&o));
    assert(s.rxseq==pkt_seq(p) && !memcmp(o.rfu+12,p->data+52,4));
}
static void reorder_test(void) {
    linked();
    struct arrivals a={0};
    struct packet q,first=payload(13),last=payload(14),bad=last;
    bad.data[40]^=1;
    assert(!arrival_wait(&a,&s,&bad,101,true) && !a.n);
    assert(!arrival_wait(&a,&s,&last,101,false) && !a.n);
    assert(arrival_wait(&a,&s,&last,102,true) && a.n==1);
    assert(arrival_wait(&a,&s,&last,104,true) && a.n==1 && a.until==112);
    assert(!arrival_pop(&a,&s,&q,108));
    assert(!arrival_wait(&a,&s,&first,108,true));
    accept_packet(&first,108);
    assert(arrival_pop(&a,&s,&q,108) && pkt_seq(&q)==14);
    accept_packet(&q,108);
    assert(!a.n && a.recovered==1 && !a.expired && !s.seq_gaps);
    assert(!nr_ds(&s,first.data,first.n,109,&o));
    struct packet later=payload(18),early=payload(16),middle=payload(17);
    assert(arrival_wait(&a,&s,&later,110,true));
    assert(arrival_wait(&a,&s,&early,111,true));
    assert(arrival_wait(&a,&s,&middle,112,true));
    assert(!arrival_pop(&a,&s,&q,119));
    for(unsigned k=16;k<=18;k++){
        assert(arrival_pop(&a,&s,&q,120) && pkt_seq(&q)==k);
        accept_packet(&q,120);
    }
    assert(!a.n && a.expired==1 && s.seq_gaps==1);
    for(unsigned k=22;k>=20;k--){
        q=payload(k);assert(arrival_wait(&a,&s,&q,125,true));
    }
    q=payload(23);assert(arrival_wait(&a,&s,&q,126,true));
    assert(a.n==4 && arrival_pop(&a,&s,&q,126) && pkt_seq(&q)==20);
    s.phase=CLOSED;
    assert(!arrival_pop(&a,&s,&q,127) && !a.n);
    linked();
    s.rxseq=UINT32_MAX-1;
    q=payload(1);assert(arrival_wait(&a,&s,&q,130,true));
    first=payload(UINT32_MAX);assert(!arrival_wait(&a,&s,&first,132,true));
    accept_packet(&first,132);
    assert(arrival_pop(&a,&s,&q,140) && pkt_seq(&q)==1);
    accept_packet(&q,140);
    puts("PASS v037 reorder: late +6 ms, duplicate, bad address, sorted expiry, capacity, close and wrap");
}
