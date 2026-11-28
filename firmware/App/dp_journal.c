#include "dp_journal.h"
#include <string.h>

static void put(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get(const uint8_t *p) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= (uint32_t)p[i] << (8 * i);
    return v;
}

static uint32_t crc32(const uint8_t *p, unsigned n) {
    uint32_t c = UINT32_MAX;
    while (n--) {
        c ^= *p++;
        for (unsigned bit = 0; bit < 8; ++bit)
            c = (c >> 1) ^ ((c & 1u) ? 0xedb88320u : 0);
    }
    return ~c;
}

static void payload(const dp_record *r, uint8_t *p) {
    memcpy(p, "DPJ1", 4);
    p[4] = 1; p[5] = (uint8_t)r->outcome; p[6] = 24; p[7] = 0;
    put(p + 8, r->seq);
    put(p + 12, r->ms);
    put(p + 16, (uint32_t)r->tare_mg);
    put(p + 20, (uint32_t)r->net_mg);
    put(p + 24, r->target_g);
    put(p + 28, r->stable_ms);
}

uint32_t dp_record_crc(const dp_record *r) {
    uint8_t data[DP_RECORD_SIZE - 4];
    payload(r, data);
    return crc32(data, sizeof(data));
}

void dp_record_encode(const dp_record *r, uint8_t sector[DP_SECTOR_SIZE]) {
    memset(sector, 0xff, DP_SECTOR_SIZE);
    payload(r, sector);
    put(sector + 32, crc32(sector, 32));
}

bool dp_record_decode(dp_record *r, const uint8_t sector[DP_SECTOR_SIZE]) {
    if (memcmp(sector, "DPJ1", 4) || sector[4] != 1 ||
        sector[5] < DP_ACCEPTED || sector[5] > DP_REJECTED_OPERATOR ||
        sector[6] != 24 || sector[7] != 0 || get(sector + 32) != crc32(sector, 32))
        return false;
    dp_record decoded = {
        .seq = get(sector + 8), .ms = get(sector + 12),
        .tare_mg = (int32_t)get(sector + 16), .net_mg = (int32_t)get(sector + 20),
        .target_g = get(sector + 24), .stable_ms = get(sector + 28),
        .outcome = (dp_outcome)sector[5],
    };
    if (!decoded.seq || decoded.target_g < 100 || decoded.target_g > 1000 ||
        decoded.tare_mg < -5000000 || decoded.tare_mg > 5000000 ||
        decoded.net_mg < -10000000 || decoded.net_mg > 10000000)
        return false;
    *r = decoded;
    return true;
}

bool dp_record_equal(const dp_record *a, const dp_record *b) {
    return a->seq == b->seq && a->ms == b->ms && a->tare_mg == b->tare_mg &&
           a->net_mg == b->net_mg && a->target_g == b->target_g &&
           a->stable_ms == b->stable_ms && a->outcome == b->outcome;
}

static unsigned slot(uint32_t seq) { return (seq - 1) % DP_JOURNAL_CAP; }

uint32_t dp_journal_sector(uint32_t seq) {
    return DP_JOURNAL_FIRST + (seq - 1) % DP_JOURNAL_SECTORS;
}

bool dp_journal_add(dp_journal *j, const dp_record *r, uint32_t sector) {
    if (!r->seq || dp_journal_sector(r->seq) != sector) return false;
    dp_record *prior = &j->slots[slot(r->seq)];
    if (prior->seq > r->seq) return false;
    *prior = *r;
    if (r->seq > j->latest) j->latest = r->seq;
    return true;
}

const dp_record *dp_journal_get(const dp_journal *j, uint32_t seq) {
    if (!seq || seq > j->latest || j->latest - seq >= DP_JOURNAL_CAP) return 0;
    const dp_record *r = &j->slots[slot(seq)];
    return r->seq == seq ? r : 0;
}
