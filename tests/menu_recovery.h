/* Included by post_trade.c to reuse the same synthetic two-peer fixtures. */
static const unsigned sizes[] = {0,17,17,17,19,4};
static const unsigned types[] = {0,1,1,1,3,4};

static void answer(unsigned b,int t) {
    childop(INIT|0x60,sizes[b],t);
    for(unsigned i=0;i<sizes[b];i++)
        childop((FRAG+i)|((i%8)<<5),100*b+i,t+20+19*i);
}
static void send_group(unsigned b,int t,bool req,int lost) {
    if(req)parent(REQ,types[b],t,false);
    parent(INIT,sizes[b],t+40,false);
    parent(INIT,sizes[b],t+60,false);
    for(unsigned i=0;i<sizes[b];i++) if((int)i!=lost)
        parent(FRAG+i,b*100+i,t+90+24*i,false);
}
static void finish_first(void) {
    prepare(); barrier(5100); start(); fill(-1); release(5500,1);
    answer(1,5900);
}
static void full_series(unsigned missing,bool saved) {
    if(saved) {
        prepare(); barrier(5100);
        if(missing!=1)parent(REQ,1,5110,true);
        parent(INIT,17,5120,true); fill(-1);
        release(5500,1);
        answer(1,5900);
    } else {
        trade_shim_reset();
        parent(ROUND,3,4100,false);
    }
    for(unsigned b=saved?2:1;b<=5;b++) {
        int t=5000+3000*b;
        send_group(b,t,missing!=b,-1);
        assert(!poll(t+600));
        if(missing==b){
            assert(!poll(t+1539));
            assert(poll(t+1540)==73 && get(out+3)==REQ && get(out+5)==types[b]);
            assert(!memcmp(out+7,(uint8_t[66]){0},66));
            assert(!poll(t+1541));
        }
        answer(b,t+(missing==b?1600:620));
        assert(!poll(t+2400));
    }
    assert(!poll(55000) && !trade_shim_menu_poll(56000,false));
    assert(!trade_shim_menu_poll(56100,true) && !trade_shim_menu_poll(61000,true));
}
static void recoveries(void) {
    for(unsigned i=0;i<=5;i++) {
        full_series(i,false); full_series(i,true);
    }
    /* Index-by-index loss cannot trigger a bare inferred request. */
    for(unsigned b=2;b<=5;b++)for(unsigned gap=0;gap<sizes[b];gap++) {
        finish_first();
        int t=7000;
        for(unsigned j=2;j<b;j++) {
            send_group(j,t,true,-1);answer(j,t+650);t+=2000;
        }
        send_group(b,t,false,gap);
        assert(!poll(t+2000) && !poll(t+5500));
        parent(FRAG+gap,100*b+gap,t+5600,false);
        assert(poll(t+5610)==73 && get(out+3)==REQ && get(out+5)==types[b]);
    }
    /* Phase, owner and a genuinely different block are all required. */
    trade_shim_reset(); send_group(1,6000,false,-1); assert(!poll(15500));
    finish_first();
    uint8_t wrong[73]={0x46,0,5};
    put(wrong+3,INIT);put(wrong+5,17);put(wrong+7,0x81);
    trade_shim_lead_parent(wrong,73,6800);
    for(int i=0;i<17;i++)parent(FRAG+i,15,6900+i*20,false);
    assert(!poll(11900));
    finish_first(); send_group(2,7000,false,-1); parent(FRAG+2,444,7600,false);
    assert(!poll(11000));
    finish_first(); send_group(2,7000,false,-1); childop(INIT,17,7700);
    childop(FRAG,123,7750); assert(!poll(12000));
    finish_first(); send_group(2,7000,false,-1); parent(REQ,1,7600,false);
    answer(2,7800); assert(!poll(11800));
    finish_first(); send_group(2,7000,false,-1); parent(CLOSE,0,7900,false);
    assert(!poll(12000));
    finish_first(); send_group(2,7000,false,-1); trade_shim_reset();assert(!poll(12000));
    finish_first(); send_group(2,7000,false,-1);
    childop(0x89f0,116,7700);childop(FRAG+2,102,7750);
    for(int i=0;i<3;i++)check_request(8540+i*1500);
    assert(!poll(15000));
    finish_first(); send_group(2,7000,false,-1);
    childop(FRAG+2,999,7700);assert(!poll(11500));
    trade_shim_reset(); parent(ROUND,3,4200,false);
    send_group(1,4500,true,-1);answer(1,5200);
    send_group(1,6500,false,-1); /* exact prior block: no advance on a guess */
    assert(!poll(8900));
    parent(REQ,1,9000,false); check_request(10500);
    answer(2,10600);
    /* Real subsequent request after a missing parent fragment (seen on v032). */
    finish_first(); send_group(2,7000,true,0);answer(2,7800);
    send_group(3,9000,true,-1);answer(3,9600);
    send_group(4,10700,false,-1);
    assert(poll(12240)==73 && get(out+3)==REQ && get(out+5)==3);
    /* A true INIT must allow recovery after a quarantined unclassified frame. */
    finish_first(); send_group(2,7000,false,-1); childop(FRAG+1,456,7790);
    assert(!poll(9050)); answer(2,9200);
    send_group(3,10300,false,-1); check_request(11840);
    /* A long gap and missing owner metadata never cause a stale injection. */
    finish_first(); send_group(2,7000,false,-1); assert(!poll(40000));
    prepare();barrier(5100);parent(INIT,17,5120,true);parent(REQ,0,5122,true);
    fill(-1);release(5500,0);
    puts("PASS v036 entry and post-save: all five missing requests, 57 individual gaps, stale, ambiguous, partial, close, reset");
}
static void escape_test(void) {
    prepare();start();fill(-1);
    assert(!trade_shim_menu_poll(30000,false)); /* no extra handshake */
    assert(!trade_shim_menu_poll(31000,true) && !trade_shim_menu_poll(37000,true));
    prepare();barrier(5100);start();fill(0);
    assert(!trade_shim_menu_poll(30000,true) && !trade_shim_menu_poll(35000,true));
    assert(!trade_shim_menu_poll(35100,false) && !trade_shim_menu_poll(35200,true));
    parent(FRAG,0,37100,true);  /* fresh progress cancels the press */
    assert(!trade_shim_menu_poll(38500,true));release(39000,1);
    finish_first();send_group(2,7000,false,0);
    assert(!trade_shim_menu_poll(10000,false)); /* independent diagnostic */
    assert(!trade_shim_menu_poll(22000,false) && !trade_shim_menu_poll(23000,true));
    assert(!trade_shim_menu_poll(27000,true));
    assert(!trade_shim_menu_poll(27100,false) && !trade_shim_menu_poll(27200,true));
    assert(!trade_shim_menu_poll(30199,true));
    assert(trade_shim_menu_poll(30200,true));
    assert(!trade_shim_menu_poll(34000,true) && !poll(36000));
    finish_first(); /* session reusable */
    puts("PASS v036 BOOT escape: save guard, fresh press, progress cancellation, single exit and restart");
}
