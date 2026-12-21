#include "menu_trace.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    struct mt_log a={0};
    uint8_t p[73]={0x46,0,5,0,0xa1,1}, c[16]={14,16,0xe0,0x88,17};
    mt_start(&a,100);
    for (int i=0;i<73;i++) mt_observe(&a,true,p,i,101);
    for (int i=0;i<16;i++) mt_observe(&a,false,c,i,101);
    assert(!a.written);
    mt_observe(&a,true,p,73,110); mt_observe(&a,true,p,73,115);
    assert(a.written==1 && a.events[0].arg==1 && a.events[0].ms==10);
    mt_observe(&a,false,c,16,120);
    c[3]=0x89;
    for(int i=16;i>=0;i--) if(i!=3){
        c[2]=0xe0|i;
        mt_observe(&a,false,c,16,150);
        mt_observe(&a,false,c,16,151);
    }
    assert(a.c.mask==0x1fff7 && !a.p.mask && a.written==2);
    c[2]=0x83; mt_observe(&a,false,c,16,300);
    assert(a.c.mask==0x1ffff && a.written==3 && a.c.gap==149);
    p[4]=0x88; p[5]=32; mt_observe(&a,true,p,73,330);
    p[4]=0x89; for(unsigned i=0;i<32;i++){p[3]=i;mt_observe(&a,true,p,73,331);}
    assert(a.p.mask==UINT32_MAX);
    for(unsigned i=0;i<80;i++){
        c[2]=0xe0; c[3]=i%2?0xed:0xee; mt_observe(&a,false,c,16,400+i);
    }
    assert(a.written==85 && a.events[84%MT_CAP].op==0xed00);
    mt_start(&a,500); assert(!a.written && !a.c.mask && !a.p.gap);
    p[3]=0; p[4]=0x88; p[5]=1;
    mt_observe(&a,true,p,73,510);
    p[4]=0x89; mt_observe(&a,true,p,73,520);
    c[2]=0xe0; c[3]=0x88; c[4]=1; mt_observe(&a,false,c,16,530);
    c[3]=0x89; mt_observe(&a,false,c,16,540);
    assert(a.p.mask==1 && a.c.mask==1);
    p[4]=0xa1; mt_observe(&a,true,p,73,550);
    mt_observe(&a,false,c,16,560);
    assert(!a.c.mask && !a.p.mask && !a.c.count && !a.p.count && a.c.gap==30);
    c[3]=0x88; mt_observe(&a,false,c,16,570);
    c[3]=0x89; mt_observe(&a,false,c,16,580);
    assert(a.c.mask==1 && !a.p.mask);
    puts("PASS menu trace: short frames, tagged slots, duplicate, gap, reorder, 32 fragments, wrap and reset");
}
