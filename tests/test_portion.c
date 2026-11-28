#include "dp_portion.h"
#include <assert.h>
#include <stdio.h>

static void boundary(int32_t net, dp_outcome expected, bool manual) {
    dp_portion p = {0};
    dp_observation o = {.target_g = 500, .target_valid = true, .mass_valid = true, .mass_mg = 250000};
    assert(dp_portion_tare(&p, &o) == DP_PORTION_UNSTABLE);
    o.stable = true;
    assert(dp_portion_tare(&p, &o) == DP_PORTION_OK);
    assert(dp_portion_start(&p, &o) == DP_PORTION_OK);
    o.target_g = 1000;
    o.mass_mg += net;
    o.stable = false;
    dp_record r;
    if (!manual) {
        assert(dp_portion_finish(&p, &o, false, 1, &r) == DP_PORTION_UNSTABLE);
        o.stable = true;
    }
    assert(dp_portion_finish(&p, &o, manual, 1, &r) == DP_PORTION_OK);
    assert(r.target_g == 500 && r.net_mg == net && r.outcome == expected);
    assert(dp_portion_finish(&p, &o, manual, 1, &r) == DP_PORTION_BUSY);
    dp_portion_committed(&p);
    assert(dp_portion_finish(&p, &o, manual, 2, &r) == DP_PORTION_STATE);
    dp_portion_restore(&p, &r);
    assert(p.phase == DP_WAIT_UNLOAD);
    assert(dp_portion_tare(&p, &o) == DP_PORTION_STATE);
    o.mass_mg = 240000;
    o.now_ms = UINT32_MAX - 100;
    dp_portion_update(&p, &o);
    o.now_ms += 999;
    dp_portion_update(&p, &o);
    assert(p.phase == DP_WAIT_UNLOAD);
    o.mass_valid = false;
    dp_portion_update(&p, &o);
    o.mass_valid = true;
    dp_portion_update(&p, &o);
    o.now_ms += 1000;
    dp_portion_update(&p, &o);
    assert(p.phase == DP_READY);
    assert(dp_portion_net(&p, &o) == -10000);
}

static void journal(void) {
    dp_journal j = {0}, reboot = {0};
    uint8_t sectors[DP_JOURNAL_SECTORS][DP_SECTOR_SIZE] = {{0}};
    dp_record r = {.target_g = 500, .net_mg = -1, .outcome = DP_REJECTED_OPERATOR};
    assert(dp_journal_sector(1) == 4096 && dp_journal_sector(33) == 4128);
    for (uint32_t seq = 1; seq <= 66; ++seq) {
        r.seq = seq;
        uint32_t lba = dp_journal_sector(seq);
        uint8_t *s = sectors[lba - DP_JOURNAL_FIRST];
        dp_record_encode(&r, s);
        dp_record roundtrip;
        assert(dp_record_decode(&roundtrip, s) && dp_record_equal(&r, &roundtrip));
        assert(dp_journal_add(&j, &roundtrip, lba));
    }
    /* Sector for seq 66 is torn. Latest intact record is seq 65. */
    sectors[dp_journal_sector(66) - DP_JOURNAL_FIRST][22] ^= 0x10;
    for (unsigned i = 0; i < DP_JOURNAL_SECTORS; ++i)
        if (dp_record_decode(&r, sectors[i])) (void)dp_journal_add(&reboot, &r, i + DP_JOURNAL_FIRST);
    assert(j.latest == 66 && reboot.latest == 65);
    for (unsigned i = 34; i <= 65; ++i) assert(dp_journal_get(&reboot, i));
    assert(!dp_journal_get(&reboot, 33) && !dp_journal_get(&reboot, 66));
    assert(!dp_journal_add(&reboot, &r, dp_journal_sector(r.seq) + 1));
}

int main(void) {
    boundary(489000, DP_REJECTED_TOLERANCE, false);
    boundary(490000, DP_ACCEPTED, false);
    boundary(510000, DP_ACCEPTED, false);
    boundary(511000, DP_REJECTED_TOLERANCE, false);
    boundary(500000, DP_REJECTED_OPERATOR, true);
    journal();
    puts("portion: tolerance/tare/frozen target/unload/rollover; journal: 66 writes/torn CRC/recovery PASS");
}
