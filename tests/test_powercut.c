/* Fake persistent sector store: simulate loss at every byte boundary in an
 * actual encoded journal overwrite, then boot-scan surviving media. */
#include "dp_journal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t media[DP_JOURNAL_SECTORS][DP_SECTOR_SIZE];
static uint8_t initial[DP_JOURNAL_SECTORS][DP_SECTOR_SIZE];
static void recover(dp_journal *j) {
    *j=(dp_journal){0};
    for(unsigned i=0;i<DP_JOURNAL_SECTORS;i++) {
        dp_record r;
        if(dp_record_decode(&r,media[i]))(void)dp_journal_add(j,&r,DP_JOURNAL_FIRST+i);
    }
}
int main(void) {
    dp_record r={.target_g=500,.net_mg=500000,.stable_ms=1200,.outcome=DP_ACCEPTED};
    for(unsigned n=1;n<=64;n++) {
        r.seq=n;r.ms=n*60000;
        dp_record_encode(&r,initial[dp_journal_sector(n)-DP_JOURNAL_FIRST]);
    }
    r.seq=65;r.ms+=60000;
    uint8_t next[512];dp_record_encode(&r,next);
    unsigned old=0,new=0;
    for(unsigned cut=0;cut<=512;cut++) {
        memcpy(media,initial,sizeof(media));
        memcpy(media[dp_journal_sector(65)-DP_JOURNAL_FIRST],next,cut);
        dp_journal boot;recover(&boot);
        assert(boot.latest==64 || boot.latest==65);
        if(boot.latest==65) { new++;assert(cut>=DP_RECORD_SIZE); }
        else old++;
        for(unsigned seq=boot.latest-31;seq<=boot.latest;seq++)assert(dp_journal_get(&boot,seq));
        assert(dp_record_equal(dp_journal_get(&boot,64),&(dp_record){.seq=64,.ms=64*60000,.target_g=500,.net_mg=500000,.stable_ms=1200,.outcome=DP_ACCEPTED}));
    }
    memcpy(media,initial,sizeof(media));
    memcpy(media[0],next,512);
    for(unsigned bit=0;bit<DP_RECORD_SIZE*8;bit++) {
        media[0][bit/8]^=(uint8_t)(1u<<(bit%8));
        dp_journal boot;recover(&boot);assert(boot.latest==64);
        media[0][bit/8]^=(uint8_t)(1u<<(bit%8));
    }
    printf("PASS fake-storage powercut513 byte boundaries old=%u new=%u;288 singlebit corruptions;previous32 intact\n",old,new);
}
