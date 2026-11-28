#ifndef DP_CARD_STEP_H
#define DP_CARD_STEP_H
#include <stdbool.h>
#include "dp_sd.h"
typedef enum {
    DP_CLOCKS, DP_RESET, DP_ECHO, DP_APP, DP_POWER, DP_OCR,
    DP_READ_CMD, DP_TOKEN, DP_READ_PAYLOAD, DP_WRITE_CMD, DP_WRITE_PAYLOAD,
    DP_WRITE_BUSY, DP_DONE
} dp_card_phase;
typedef struct {
    dp_card_phase phase;
    uint16_t index;
    uint32_t sector, deadline, next;
    dp_result result;
} dp_card_io;
void dp_card_init(dp_card_io *io, uint32_t now);
void dp_card_transfer(dp_card_io *io, bool write, uint32_t sector, uint32_t now);
dp_result dp_card_step(dp_card_io *io, dp_spi *spi, uint8_t data[512], uint32_t now);
#endif
