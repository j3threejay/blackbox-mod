/*
 * Screen recorder (diagnostics): the Tools setting "Screen Rec" On writes what the display shows to SCRNnnnn.BBS at the card's root.
 *
 * WHAT IT READS: the LTDC's own registers (layer 1, else layer 2): frame buffer address, window, pitch, pixel format. So every screen the unit shows is covered
 * and no stock drawing code is hooked. The file header says the format; the page (docs/screenrec.html) decodes it. NOT read from the unit yet: which layer
 * and format stock uses (the header records them), whether the buffer is cached (it is invalidated line by line before it is read).
 *
 * FILE: "BBSC", version, bytes a pixel, LTDC format, tile size, width, height, ticks a second x16; then frames: 0xF0, ticks (u32), count (u16), count x (tile index u16, length u16, the tile's pixels
 * run-length coded: a byte c < 128 = c + 1 pixels follow as they are, c >= 128 = the next pixel repeated c - 127 times). Only tiles whose hash changed are written. A frame
 * too big for the buffer continues in the next capture with the SAME ticks (the player shows them together). A new file every ~30 s (a power cut then loses the open one only: no f_sync here).
 *
 * WHERE IT RUNS: the card task's passes (lira_save_service), the only task that may use the card, at most 30 captures a second, at most 4 KB written a call, in pieces of
 * 256 bytes (never 512 or more at once: the card driver is only safe with FatFs' own buffers). Any card error stops the recording (state 2) until the setting is Off.
 * It never starts by itself: it needs to have seen the setting Off since boot.
 */
#include "screenrec.h"
#include "tools.h"
#include "looper.h"

#define FN(a) ((a) | 1u)
#define FF_OPEN  ((int (*)(void *, const char *, unsigned))FN(0x08086534))
#define FF_WRITE ((int (*)(void *, const void *, unsigned, unsigned *))FN(0x08086a06))
#define FF_CLOSE ((int (*)(void *))FN(0x08086d76))
#define LTDC_L(n, o) (*(volatile uint32_t *)(0x50001084u + (n) * 0x80u + (o)))
#define DCIMVAC (*(volatile uint32_t *)0xe000ef5cu)
#define TICKS_FRAME 6u                       /* 187.5 ticks a second: up to ~30 frames a second (what the card task's passes allow) */
#define TICKS_SEG   5625u                    /* 30 s */
#define FA_NEW_W    0x06u                    /* write, create new (FR_EXIST = 8 when the name is taken) */

static int geometry(struct screenrec *s)
{
    for (int l = 0; l < 2; l++) {
        if (!(LTDC_L(l, 0x00) & 1u))
            continue;
        uint32_t wh = LTDC_L(l, 0x04), wv = LTDC_L(l, 0x08), pf = LTDC_L(l, 0x10) & 7u, fl = LTDC_L(l, 0x2c);
        static const uint8_t bpp[8] = {4, 3, 2, 2, 2, 1, 1, 2};
        uint32_t w = ((wh >> 16) & 0xfffu) - (wh & 0xfffu) + 1u, h = ((wv >> 16) & 0x7ffu) - (wv & 0x7ffu) + 1u, pitch = (fl >> 16) & 0x1fffu;
        uint32_t fb = LTDC_L(l, 0x28);
        if (!fb || w < 16 || h < 16 || w > 640 || h > 480 || pitch < w * bpp[pf] || (w + 15) / 16 * ((h + 15) / 16) > SR_MAXT)
            return 0;
        s->fb = fb;                          /* (an address alone changing is a buffer swap: the tile hashes cope) */
        if (w != s->w || h != s->h || pitch != s->pitch || bpp[pf] != s->bpp || pf != s->fmt) {
            s->w = (uint16_t)w; s->h = (uint16_t)h; s->pitch = (uint16_t)pitch; s->bpp = bpp[pf]; s->fmt = (uint8_t)pf;
            return 2;                        /* changed: the header is stale */
        }
        return 1;
    }
    return 0;
}

static void put16(struct screenrec *s, uint32_t v) { s->buf[s->n++] = (uint8_t)v; s->buf[s->n++] = (uint8_t)(v >> 8); }
static void put32(struct screenrec *s, uint32_t v) { put16(s, v); put16(s, v >> 16); }

static void header(struct screenrec *s)
{
    s->buf[0] = 'B'; s->buf[1] = 'B'; s->buf[2] = 'S'; s->buf[3] = 'C'; s->buf[4] = 2; s->buf[5] = s->bpp; s->buf[6] = s->fmt; s->buf[7] = SR_TILE;
    s->n = 8;
    put16(s, s->w); put16(s, s->h); put16(s, 3000);
}

static int open_next(struct screenrec *s)
{
    for (unsigned tries = 0; tries < 40; tries++) {
        char name[16] = "0:/SCRN0000.BBS";
        unsigned q = s->seq;
        for (int i = 0; i < 4; i++, q /= 10)
            name[10 - i] = (char)('0' + q % 10);
        for (unsigned i = 0; i < sizeof s->fil / 4; i++)
            s->fil[i] = 0;
        int rc = FF_OPEN(s->fil, name, FA_NEW_W);
        if (rc == 0) { s->open = 1; s->seq++; return 0; }
        if (rc != 8 || s->seq >= 9999)
            return rc;
        s->seq++;
    }
    return -1;                               /* all 40 taken: try the next numbers on the next call */
}

static void stop(struct screenrec *s)
{
    if (s->open)
        FF_CLOSE(s->fil);
    s->open = 0; s->state = 0; s->n = s->wr = 0;
}

static int drain(struct screenrec *s)
{
    unsigned left = 4096;
    while (s->wr < s->n && left) {
        unsigned want = s->n - s->wr < 256u ? s->n - s->wr : 256u, w1 = 0;
        int rc = FF_WRITE(s->fil, s->buf + s->wr, want, &w1);
        if (rc || w1 != want)
            return 1;
        s->wr += want;
        left = left > want ? left - want : 0;
    }
    if (s->wr >= s->n)
        s->n = s->wr = 0;
    return 0;
}

static uint32_t tile_hash(const struct screenrec *s, unsigned x0, unsigned y0, unsigned tw, unsigned th)
{
    uint32_t h = 2166136261u;
    for (unsigned y = 0; y < th; y++) {
        const volatile uint8_t *p = (const volatile uint8_t *)(s->fb + (y0 + y) * s->pitch + x0 * s->bpp);
        for (unsigned i = 0; i < tw * s->bpp; i++)
            h = (h ^ p[i]) * 16777619u;
    }
    return h ? h : 1u;
}

static const volatile uint8_t *pix(const struct screenrec *s, unsigned x0, unsigned y0, unsigned tw, unsigned i)
{
    return (const volatile uint8_t *)(s->fb + (y0 + i / tw) * s->pitch + (x0 + i % tw) * s->bpp);
}

static int same_px(const struct screenrec *s, const volatile uint8_t *a, const volatile uint8_t *b)
{
    for (unsigned k = 0; k < s->bpp; k++)
        if (a[k] != b[k])
            return 0;
    return 1;
}

static void put_px(struct screenrec *s, const volatile uint8_t *a)
{
    for (unsigned k = 0; k < s->bpp; k++)
        s->buf[s->n++] = a[k];
}

static void encode_tile(struct screenrec *s, unsigned x0, unsigned y0, unsigned tw, unsigned th)
{
    unsigned m = tw * th, i = 0;
    while (i < m) {
        unsigned r = 1;
        while (i + r < m && r < 128 && same_px(s, pix(s, x0, y0, tw, i), pix(s, x0, y0, tw, i + r)))
            r++;
        if (r >= 2) {
            s->buf[s->n++] = (uint8_t)(127 + r);
            put_px(s, pix(s, x0, y0, tw, i));
            i += r;
            continue;
        }
        unsigned c = 1;                       /* literals up to the next run of two or the end */
        while (i + c < m && c < 128 && !(i + c + 1 < m && same_px(s, pix(s, x0, y0, tw, i + c), pix(s, x0, y0, tw, i + c + 1))))
            c++;
        s->buf[s->n++] = (uint8_t)(c - 1);
        for (unsigned k = 0; k < c; k++)
            put_px(s, pix(s, x0, y0, tw, i + k));
        i += c;
    }
}

static void capture(struct screenrec *s, uint32_t now)
{
    uint32_t cnt_at, count = 0, tx = (s->w + 15u) / 16u, ty = (s->h + 15u) / 16u;
    uint32_t lo = (s->fb + 31u) & ~31u, hi = (s->fb + (uint32_t)s->pitch * s->h) & ~31u;
    for (uint32_t a = lo; a < hi; a += 32u)  /* the buffer is written by the DMA2D, never by the CPU: drop stale cache lines */
        DCIMVAC = a;
    __asm volatile("dsb" ::: "memory");
    s->buf[s->n++] = 0xF0; put32(s, now); cnt_at = s->n; put16(s, 0);
    s->more = 0;
    for (uint32_t t = 0; t < tx * ty; t++) {
        unsigned x0 = (t % tx) * SR_TILE, y0 = (t / tx) * SR_TILE, tw = s->w - x0 < SR_TILE ? s->w - x0 : SR_TILE, th = s->h - y0 < SR_TILE ? s->h - y0 : SR_TILE;
        uint32_t hs = tile_hash(s, x0, y0, tw, th);
        if (hs == s->hash[t])
            continue;
        if (SR_BUF - s->n < 4u + tw * th * s->bpp + (tw * th + 127u) / 128u + 1u) { s->more = 1; break; }
        s->hash[t] = hs;
        put16(s, t);
        uint32_t len_at = s->n;
        put16(s, 0);
        encode_tile(s, x0, y0, tw, th);
        uint32_t len = s->n - len_at - 2u;
        s->buf[len_at] = (uint8_t)len; s->buf[len_at + 1] = (uint8_t)(len >> 8);
        count++;
    }
    if (!count) { s->n = cnt_at - 5u; return; }
    s->buf[cnt_at] = (uint8_t)count; s->buf[cnt_at + 1] = (uint8_t)(count >> 8);
}

void screenrec_init(struct screenrec *s)
{
    for (unsigned i = 0; i < SR_MAXT; i++)
        s->hash[i] = 0;
    s->n = s->wr = 0; s->t_last = s->t_seg = s->t_frame = 0; s->fb = 0; s->w = s->h = s->pitch = 0; s->bpp = s->fmt = 0;
    s->state = s->armed = s->more = s->open = 0; s->seq = 1;
}

void screenrec_service(struct screenrec *s)
{
    if (!tools_get(T_SCREENREC)) {
        s->armed = 1;
        if (s->state)
            stop(s);
        return;
    }
    if (!s->armed || s->state == 2)
        return;
    uint32_t now = looper_ticks();
    int g = geometry(s);
    if (s->state == 0) {
        if (g == 0)
            return;
        if (g == 2)
            g = 1;
        for (unsigned i = 0; i < SR_MAXT; i++)
            s->hash[i] = 0;
        int rc = open_next(s);
        if (rc == -1)
            return;
        if (rc) { s->state = 2; return; }
        header(s);
        s->state = 1; s->t_seg = now; s->t_last = now - TICKS_FRAME;
    }
    if (drain(s)) { stop(s); s->state = 2; return; }
    if (g != 1 && s->n == 0) {               /* the format or the buffer changed (or the display went off): a new file with its own header */
        FF_CLOSE(s->fil); s->open = 0; s->state = 0;
        return;
    }
    if (s->n == 0 && (s->more || now - s->t_last >= TICKS_FRAME)) {
        s->t_last = now;
        if (now - s->t_seg >= TICKS_SEG) {   /* roll over: a power cut loses only the open file */
            FF_CLOSE(s->fil); s->open = 0; s->state = 0;
            return;
        }
        if (!s->more)
            s->t_frame = now;                 /* a frame that continues keeps its time */
        capture(s, s->t_frame);
    }
}
