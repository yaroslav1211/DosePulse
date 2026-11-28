#include "dp_card_step.h"

void dp_card_init(dp_card_io *io, uint32_t now) {
    *io = (dp_card_io){.phase=DP_CLOCKS, .next=now+2, .deadline=now+1500};
}
void dp_card_transfer(dp_card_io *io, bool write, uint32_t sector, uint32_t now) {
    *io = (dp_card_io){.phase=write ? DP_WRITE_CMD : DP_READ_CMD,
        .sector=sector, .next=now, .deadline=now+900};
}
static dp_result finish(dp_card_io *io, dp_spi *spi, dp_result result) {
    dp_sd_end(spi);
    io->phase=DP_DONE;
    io->result=result;
    return result;
}
static uint32_t read_word(dp_spi *s) {
    uint32_t result=0;
    for (unsigned i=0; i<4; ++i) result=(result<<8)|s->exchange(s->ctx,0xff);
    return result;
}
dp_result dp_card_step(dp_card_io *io, dp_spi *s, uint8_t data[512], uint32_t now) {
    if (io->phase==DP_DONE) return io->result;
    if ((int32_t)(now-io->deadline)>=0) return finish(io,s,DP_TIMEOUT);
    if ((int32_t)(now-io->next)<0) return DP_NOT_READY;
    switch (io->phase) {
        case DP_CLOCKS:
            s->select(s->ctx,0);
            for (unsigned i=0; i<10; ++i) s->exchange(s->ctx,0xff);
            io->phase=DP_RESET;
            break;
        case DP_RESET:
            if (dp_sd_command(s,0,0)!=1) return finish(io,s,DP_TIMEOUT);
            io->phase=DP_ECHO;
            break;
        case DP_ECHO:
            if (dp_sd_command(s,8,0x1aa)!=1 || read_word(s)!=0x1aa) return finish(io,s,DP_ID);
            io->phase=DP_APP;
            break;
        case DP_APP:
            if (dp_sd_command(s,55,0)>1) return finish(io,s,DP_ID);
            io->phase=DP_POWER;
            break;
        case DP_POWER: {
            uint8_t response=dp_sd_command(s,41,0x40000000);
            if (response>1) return finish(io,s,DP_ID);
            if (response && ++io->index>=100) return finish(io,s,DP_TIMEOUT);
            io->phase=response ? DP_APP : DP_OCR;
            if (response) io->next=now+10;
            break;
        }
        case DP_OCR:
            if (dp_sd_command(s,58,0)!=0 || (read_word(s)&0xc0000000u)!=0xc0000000u) return finish(io,s,DP_ID);
            return finish(io,s,DP_OK);
        case DP_READ_CMD:
            if (dp_sd_command(s,17,io->sector)!=0) return finish(io,s,DP_NACK);
            io->phase=DP_TOKEN;
            break;
        case DP_TOKEN: {
            uint8_t token=s->exchange(s->ctx,0xff);
            if (token==0xfe) io->phase=DP_READ_PAYLOAD;
            else if (token!=0xff) return finish(io,s,DP_TIMEOUT);
            break;
        }
        case DP_WRITE_CMD:
            if (dp_sd_command(s,24,io->sector)!=0) return finish(io,s,DP_NACK);
            s->exchange(s->ctx,0xff);
            s->exchange(s->ctx,0xfe);
            io->phase=DP_WRITE_PAYLOAD;
            break;
        case DP_READ_PAYLOAD:
        case DP_WRITE_PAYLOAD: {
            bool write=io->phase==DP_WRITE_PAYLOAD;
            for (unsigned i=0; i<8; ++i,++io->index) {
                if (write) s->exchange(s->ctx,data[io->index]);
                else data[io->index]=s->exchange(s->ctx,0xff);
            }
            if (io->index<512) break;
            s->exchange(s->ctx,0xff);
            s->exchange(s->ctx,0xff);
            if (!write) return finish(io,s,DP_OK);
            if ((s->exchange(s->ctx,0xff)&0x1f)!=5) return finish(io,s,DP_NACK);
            io->phase=DP_WRITE_BUSY;
            break;
        }
        case DP_WRITE_BUSY:
            if (s->exchange(s->ctx,0xff)==0xff) return finish(io,s,DP_OK);
            break;
        default:
            return finish(io,s,DP_ID);
    }
    return DP_NOT_READY;
}
