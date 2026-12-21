/* Test-only host adapter. A byte length precedes each synthetic record. */
#include "native_core.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

int main(void) {
    const uint8_t ap[6] = {2,6,5,4,3,2};
    struct nr_link s = {0};
    struct nr_out o;
    uint8_t p[DS_MAX];
    int n;
    while ((n=getchar()) != EOF) {
        assert(n>=12 && n<=DS_MAX && fread(p,1,(size_t)n,stdin)==(size_t)n);
        if (!memcmp(p,"RFU1",4)) assert(nr_switch(&s,p,(size_t)n,0,&o));
        else assert(nr_ds(&s,p,(size_t)n,0,&o));
        if (s.phase==BEACON) assert(nr_host_ready(&s,ap,2));
        putchar((int)o.nds);
        fwrite(o.ds,1,o.nds,stdout);
        putchar((int)o.nrfu);
        fwrite(o.rfu,1,o.nrfu,stdout);
    }
    return 0;
}
