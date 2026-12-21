/* v037 simulated UNI traffic. Only the entry RFU link, no game or save data. */
static unsigned emit(unsigned cmd,unsigned v,unsigned tag,int now,bool expected) {
    uint8_t c[16]={14,16}, reply[146]={0};
    if(cmd){put(c+2,cmd|(tag<<5));put(c+4,v);}
    bool forward=true;
    assert(!trade_shim_lead_child(c,16,now,reply,sizeof reply,&forward));
    assert(forward==expected);
    if(!forward)return 0;
    unsigned op=get(c+2)&0xff1f;
    if(op==REQ)assert(get(c+4)==1);
    if(op==ROUND)assert(get(c+4)==0xffff);
    if(op==FRAG+16)assert(get(c+4)==216);
    return get(c+2);
}
static void pending_block(unsigned gaps) {
    trade_shim_reset();
    parent(ROUND,3,100,false);
    parent(REQ,1,200,false);
    parent(INIT,17,219,false);
    childop(INIT|0x60,17,258);
    for(unsigned i=0;i<17;i++) {
        if(!(gaps&(1u<<i))) parent(FRAG+i,100+i,300+i*55,false);
        if(i<16) childop((FRAG+i)|(((i+4)%8)<<5),200+i,310+i*55);
    }
    emit(FRAG+16,216,4,1220,false);
    assert(!emit(0,0,0,1250,true));
}
static void begin_copy(unsigned gaps) {
    pending_block(gaps);
    assert(emit(FRAG+16,216,5,1350,true)==(ROUND|0x80));
    assert(emit(FRAG+16,216,6,1650,true)==(REQ|0xa0));
    uint8_t f[73]={0x46,0,5};
    put(f+17,REQ);put(f+19,1);
    trade_shim_lead_parent(f,73,1670);
    assert(!get(f+17)); /* the Switch must not get a second request */
}
static void reread(int missing,int changed) {
    uint8_t f[73]={0x46,0,5};
    put(f+3,INIT);put(f+5,17);put(f+7,0x80);
    trade_shim_lead_parent(f,73,1700);
    assert(!get(f+3));
    for(int i=0;i<17;i++) {
        if(i==missing)continue;
        memset(f+3,0,14);
        put(f+3,FRAG+i);put(f+5,100+i+(i==changed));
        put(f+17,0xbe00);
        trade_shim_lead_parent(f,73,1800+55*i);
        assert(!get(f+3) && get(f+17)==0xbe00);
        if(i!=16)assert(!poll(1801+55*i)); /* no partial copy */
    }
}
/* Simulate SendLastBlock repeating tagged commands until the parent echoes
   the last fragment. Feed a fresh parent block only in response to a valid
   request. The host advances only after its own real tail is released. */
static void exchange_loop(unsigned batch,bool loss) {
    trade_shim_reset();
    parent(ROUND,3,100,false);
    int t=200;
    for(unsigned b=1;b<batch;b++) {
        send_group(b,t,true,-1);answer(b,t+650);t+=2000;
    }
    parent(REQ,1,t,false);
    parent(INIT,17,t+30,false);
    childop(INIT|0x60,17,t+55);
    for(unsigned i=0;i<16;i++) {
        if(i!=15 || !loss) parent(FRAG+i,100+i,t+100+55*i,false);
        childop((FRAG+i)|(((i+4)%8)<<5),200+i,t+120+55*i);
    }
    int restart=0,asks=0,restored=0;
    unsigned expect=4;
    for(int k=0;k<100;k++){
        int ms=t+1000+k*55;
        if(k==1)parent(FRAG+16,116,ms-10,false);
        if(restart && k>=restart && k<restart+20){
            int idx=k-restart-3;
            uint8_t f[73]={70,0,5};
            put(f+3,idx<0?INIT:FRAG+idx); put(f+5,idx<0?17:100+idx);
            if(idx<0)put(f+7,0x80);
            trade_shim_lead_parent(f,73,ms-5);
            assert(!get(f+3));
        }
        unsigned cmd=emit(FRAG+16,216,(4+k)%8,ms,k!=0);
        if(k){
            assert((cmd>>5&7)==expect);
            expect=(expect+1)&7;
            cmd &= 0xff1f;
            if(cmd==REQ){assert(loss && !asks++); restart=k+2;}
            else if(cmd==FRAG+16){
                assert(asks==(int)loss && restored==(int)loss);
                assert((emit(0,0,0,ms+30,true)&0xff1f)==FRAG+16);
                assert(!emit(0,0,0,ms+60,true));
                return;
            } else assert(cmd==ROUND);
        }
        if(poll(ms+2)){
            assert(loss && get(out+3)==FRAG+15 && get(out+5)==115);
            ++restored;
        }
    }
    assert(0 && "no release");
}
static void entry_repair(void) {
    for(unsigned b=1;b<=3;b++){exchange_loop(b,false);exchange_loop(b,true);}
    for(unsigned i=0;i<=17;i++){
        unsigned mask=i==17?0x8001u:(1u<<i);
        begin_copy(mask);
        reread(-1,-1);
        assert(!trade_shim_lead_inject(2770,out,72));
        for(unsigned j=0;j<17;j++)if(mask&(1u<<j)){
            assert(poll(2800+17*j)==73 && get(out+3)==FRAG+j && get(out+5)==100+j);
            assert(!memcmp(out+7,(uint8_t[66]){0},66));
        }
        assert(!poll(3100));
        assert(emit(0,0,0,3120,true)==(FRAG+16+0xc0)); /* stored tag and bytes */
        assert(!emit(0,0,0,3140,true));
        send_group(2,4200,true,-1);answer(2,4900);
        send_group(3,6000,true,-1);answer(3,6700);
        send_group(4,8000,true,-1);answer(4,8700);
        send_group(5,10000,true,-1);answer(5,10700);
        assert(!poll(14000));
    }
    pending_block(1u<<15);
    parent(FRAG+15,115,1230+30,false);
    assert(emit(0,0,0,1300,true)==(FRAG+16+0x80)); /* original late, no extra request */
    begin_copy(1u<<15);
    uint8_t orphan[73]={70,0,5};
    put(orphan+3,FRAG+15);put(orphan+5,115);
    trade_shim_lead_parent(orphan,73,1740);
    assert(!get(orphan+3) && !poll(2000));
    begin_copy(1u<<15);reread(-1,16); /* mismatch AFTER the missing data arrived */
    assert(!poll(3000) && emit(FRAG+16,216,7,4300,true)==(ROUND|0xc0));
    begin_copy(1u<<15);reread(0,-1);
    assert(!poll(3000));
    assert(emit(FRAG+16,216,7,4300,true)==(REQ|0xc0));
    assert(emit(FRAG+16,216,0,7300,true)==(ROUND|0xe0));
    assert(!poll(7400));
    assert(!trade_shim_menu_poll(20000,false));
    assert(!trade_shim_menu_poll(20100,true));
    assert(trade_shim_menu_poll(23200,true));
    begin_copy(1u<<15);
    parent(REQ,1,1660,true); /* premature boundary, never mix consecutive teams */
    reread(-1,-1);assert(!poll(3300));
    begin_copy(1u<<15);reread(-1,-1);parent(CLOSE,0,2790,false);
    assert(!poll(2850) && !emit(0,0,0,2880,true));
    begin_copy(1u<<15);reread(-1,-1);trade_shim_reset();
    assert(!poll(2900) && !emit(0,0,0,3000,true));
    puts("PASS v037 entry: all 17 single gaps, 2 gaps, exact 0x17fff, tail, tag, retry limit, conflict, boundary, reset, close");
}
