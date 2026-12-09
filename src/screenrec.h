#ifndef SCREENREC_H
#define SCREENREC_H
#include <stdint.h>
/* Screen recorder: state lives in the lira pool (src/lira_pad.c), code in src/screenrec.c. */
#define SR_BUF   6144u
#define SR_TILE  16u
#define SR_MAXT  600u                    /* tiles: up to 640 x 240 */
struct screenrec {
    uint32_t fil[0xc0];                  /* a FatFs FIL (as the pool's own) */
    uint32_t hash[SR_MAXT];              /* per tile, 0 = not sent yet */
    uint32_t n, wr;                      /* bytes in buf / already written */
    uint32_t t_last, t_seg, t_frame;              /* looper ticks of the last capture / the segment's start */
    uint32_t fb;
    uint16_t w, h, pitch;
    uint8_t bpp, fmt, state, armed;      /* state 0 idle, 1 recording, 2 failed (until the setting goes Off) */
    uint8_t more, open, seq_lo, pad_;
    uint16_t seq;                        /* next file number */
    uint8_t buf[SR_BUF];
};
void screenrec_init(struct screenrec *s);
void screenrec_service(struct screenrec *s);   /* from the card task's passes */
#endif
