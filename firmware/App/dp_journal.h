#ifndef DP_JOURNAL_H
#define DP_JOURNAL_H
#include <stdbool.h>
#include <stdint.h>

enum { DP_JOURNAL_CAP = 32, DP_JOURNAL_SECTORS = 64, DP_JOURNAL_FIRST = 4096,
       DP_SECTOR_SIZE = 512, DP_RECORD_SIZE = 36 };

typedef enum {
    DP_ACCEPTED = 1, DP_REJECTED_TOLERANCE, DP_REJECTED_OPERATOR
} dp_outcome;

typedef struct {
    uint32_t seq, ms, stable_ms;
    int32_t tare_mg, net_mg;
    uint32_t target_g;
    dp_outcome outcome;
} dp_record;

typedef struct {
    dp_record slots[DP_JOURNAL_CAP];
    uint32_t latest;
} dp_journal;

uint32_t dp_journal_sector(uint32_t seq);
uint32_t dp_record_crc(const dp_record *r);
void dp_record_encode(const dp_record *r, uint8_t sector[DP_SECTOR_SIZE]);
bool dp_record_decode(dp_record *r, const uint8_t sector[DP_SECTOR_SIZE]);
bool dp_record_equal(const dp_record *a, const dp_record *b);
bool dp_journal_add(dp_journal *j, const dp_record *r, uint32_t sector);
const dp_record *dp_journal_get(const dp_journal *j, uint32_t seq);
#endif
