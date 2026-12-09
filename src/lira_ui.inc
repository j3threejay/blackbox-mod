/* The LIRA page (mode M_LIRA of the Looper page), included by looper_page.c where its drawing helpers are in scope.
 * Opened by the PAD button (second press on the pad screen). The engine is lira_pad.c's page instance, which the looper's
 * output stage runs: no pad or sample needed.
 *
 * One 8 x 38 px grid carries everything. At the bottom, always: the eight voices in four squares of four, one per pair (two small LEVEL knobs above
 * the pair's two TUNE knobs, in its pair's colour, and a big plate below them: tap = on / off, the top-right switch makes the plates HOLD). The eight hardware
 * buttons are the same plates. Above them one of four tabs (footer), each a row of four panels of four controls:
 *   VOICES   one panel per voice pair: MOD, SHARP, FM source, TOUCH
 *   SOUND    DELAY (time 1, 2, feedback, mix), MOD + SYNC (mod 1, 2 and the tempo sync of the two lines), LFO + SYNC (LFO A, B and their sync), LFO SHAPE (shape, combine, link, delay source)
 *   MIX      OUTPUT (drive, dist, volume, ext in), PITCH (the two pitches, QUANT, VIB), GESTURE, FEEL (SPREAD, DRIFT, the POWER switch)
 *   CHORD    TONAL SPACE (space, root, register, span), VOICING (chord on, tuning, shuffle, rotate), the notes of the voices
 * The four encoders turn the four controls of the active group (orange frame): a voice pair's square, or a panel. A touch on
 * a control makes its group the active one; INFO moves on within the part of the page the
 * group is in (lira_shift: the next panel, or the next pair; the page has no SHIFT mode). PAD (round button 0) is never a
 * plate: it goes back to the pads, and PAD on the pad screen comes back here. Inside a panel the encoders sit like the
 * controls: top-left, top-right, bottom-left, bottom-right.
 */
#include "lira_chord.h"

#define LU_LEVEL  120
#define LU_MAXS   40
#define LU_COL    38                                              /* the grid: eight columns of 38 px from x = 5 */
#define LU_X0     5
#define LU_PANEL  16                                              /* the panels' top (d) and height */
#define LU_PANH   91
#define LU_STRIP  108                                             /* the voice groups' top */
#define LU_LVL    110                                             /* the level knobs' row, above the tune knobs */
#define LU_TUNE   131                                             /* the tune knobs' row */
#define LU_PLATE  173
#define LU_CARD   0x19                                            /* the card behind a control */
#define LU_LINE   0x10                                            /* hairlines, frames */
#define LU_DIM    0x16                                            /* labels */
#define LU_ACC1   0x1a                                            /* the first voice pair's colour (violet), and the third's */
#define LU_ACC2   0x1c                                            /* the second pair's colour (seafoam), and the fourth's */
#define LU_ACC1D  0x1d                                            /* their dark versions: a plate that is on */
#define LU_ACC2D  0x1f
#define LU_SEL    0x20                                            /* the encoders' group (orange): its frame and labels */

/* The page's colours: written into the DMA2D's CLUT while the page shows (looper_page.c clut_write). */
static const struct { uint8_t idx; uint32_t argb; } lu_theme[] = {
    {0x02, 0xff0c0c14},                                           /* background: midnight */
    {0x19, 0xff15151f},                                           /* cards */
    {0x10, 0xff34344a},                                           /* lines */
    {0x09, 0xff767694},                                          /* knob tracks, off plates' numbers */
    {0x16, 0xffb9b9d6},                                           /* labels */
    {0x0f, 0xffffffff},                                           /* highlights, values, pointers: full white */
    {0x1a, 0xff9a82e8},                                           /* violet */
    {0x1c, 0xff6fd1b6},                                           /* seafoam */
    {0x1d, 0xff3b3263},                                           /* dark violet */
    {0x1f, 0xff21493e},                                           /* dark seafoam */
    {0x20, 0xfff09a4a},                                           /* orange: the encoders' group */
    {0x12, 0xfff2d24a},                                           /* yellow: the overload warning's first step */
};
#define LU_NTHEME ((int)(sizeof lu_theme / sizeof lu_theme[0]))

static int lu_dark(int col)
{
    return col == LU_ACC1 ? LU_ACC1D : LU_ACC2D;
}
enum { LK_KNOB, LK_STEP, LK_BTN, LK_NOTE };

struct lu_spec {
    uint16_t id;
    int16_t x, d, w, h;
    int8_t bank, enc;                                             /* the encoder group it belongs to, and which encoder (post-swap: 0 bottom-left, 1 top-left, 2 top-right, 3 bottom-right) */
    uint8_t kind, col, r;
    const char *name;
};
#define LP_VOICES 0
#define LP_SOUND  1
#define LP_MIX    2
#define LP_CHORD  3
#define LP_ENV    4                                               /* CTRL (was ENV): the envelope's times, the velocity, MIDI learn and its status */
#define LU_TABS   5
#define LU_TABW   52                                              /* the footer's tabs: 50 px wide every 52 (the SAVE button has the rest) */
static const char *const lu_tabname[LU_TABS] = {"VOICES", "SOUND", "MIX", "CHORD", "CTRL"};
static const uint8_t lu_taborder[LU_TABS] = {LP_VOICES, LP_SOUND, LP_CHORD, LP_MIX, LP_ENV};   /* the footer's order (the pages keep their numbers) */
static const char *const lu_div[12] = {"OFF", "4 BAR", "2 BAR", "1 BAR", "1/2", "1/4D", "1/4", "1/8D", "1/8", "1/16D", "1/16", "1/16T"};
static const char *const lu_len[4] = {"1 BAR", "2 BAR", "4 BAR", "8 BAR"};
static const char *const lu_gst[7] = {"", "ARMED", "REC", "LOOP", "ARMED", "OVR", "STOP"};
static const char *const lu_lay[9] = {"", "1 LYR", "2 LYR", "3 LYR", "4 LYR", "5 LYR", "6 LYR", "7 LYR", "8 LYR"};
static const char *const lu_lfo_name[4] = {"SHAPE", "COMBINE", "LINK", "DLY SRC"};
static const char *const lu_lfo_val[4][3] = {{"TRI", "SQR", ""}, {"AND", "OR", ""}, {"OFF", "ON", ""}, {"SELF", "OFF", "LFO"}};
static const char *const lu_touch[3] = {"SLOW", "FAST", "EXT"};
static const char *const lu_src[9] = {"SELF", "OFF", "LFO", "EXT", "P1-2", "P3-4", "P5-6", "P7-8", "OUT"};
static const uint8_t lu_pair_col[4] = {LU_ACC1, LU_ACC2, LU_ACC1, LU_ACC2};
static const int8_t lu_enc_cell[4] = {1, 2, 0, 3};                /* a panel's cells (top-left, top-right, bottom-left, bottom-right) -> encoder */
static const int8_t lu_enc_row[4] = {1, 2, 0, 3};                 /* a row of four voices -> encoder: top left, top right, bottom left, bottom right (like a panel's cells) */

#define LU_SP(i, I, X, D, W, H, B, E, K, C, R, N) o[i] = (struct lu_spec){I, X, D, W, H, B, E, K, C, R, N}

/* the cell c (0..3) of panel p */
static void lu_cell(int p, int c, int *x, int *d)
{
    *x = LU_X0 + p * 2 * LU_COL + (c & 1) * LU_COL;
    *d = LU_PANEL + 12 + (c >> 1) * 38;
}

/* The encoder group (bank) of voice pair p (0..3): banks 0, 1, 6, 7 (2..5 are the panels). */
static int lu_pb(int p)
{
    return p < 2 ? p : p + 4;
}

static int lu_specs(int sel, struct lu_spec *o)
{
    int page = sel & 15, n = 0;
    static const char *const vn[8] = {"1", "2", "3", "4", "5", "6", "7", "8"};
    static const char *const ln[8] = {"LV 1", "LV 2", "LV 3", "LV 4", "LV 5", "LV 6", "LV 7", "LV 8"};
    for (int v = 0; v < 8; v++) {                                 /* the voice knobs, on every page: a square of four per pair, 2 levels above 2 voices (encoders TL, TR, BL, BR) */
        LU_SP(n, v, LU_X0 + v * LU_COL, LU_TUNE, LU_COL, 38, lu_pb(v >> 1), lu_enc_cell[2 + (v & 1)], LK_KNOB, lu_pair_col[v >> 1], 12, vn[v]);
        n++;
        LU_SP(n, 170 + v, LU_X0 + v * LU_COL, LU_LVL, LU_COL, 21, lu_pb(v >> 1), lu_enc_cell[v & 1], LK_KNOB, lu_pair_col[v >> 1], 8, ln[v]);
        n++;
    }
    int x, d;
    if (page == LP_VOICES) {
        for (int p = 0; p < 4; p++) {
            lu_cell(p, 0, &x, &d);
            LU_SP(n, 108 + p, x, d, LU_COL, 38, 2 + p, lu_enc_cell[0], LK_KNOB, lu_pair_col[p], 11, "MOD");
            n++;
            lu_cell(p, 1, &x, &d);
            LU_SP(n, 130 + p, x, d, LU_COL, 38, 2 + p, lu_enc_cell[1], LK_KNOB, lu_pair_col[p], 11, "SHARP");
            n++;
            lu_cell(p, 2, &x, &d);
            LU_SP(n, 104 + p, x, d, LU_COL, 38, 2 + p, lu_enc_cell[2], LK_BTN, lu_pair_col[p], 0, "FM");
            n++;
            lu_cell(p, 3, &x, &d);
            LU_SP(n, 100 + p, x, d, LU_COL, 38, 2 + p, lu_enc_cell[3], LK_BTN, lu_pair_col[p], 0, "TOUCH");
            n++;
        }
    } else if (page == LP_SOUND) {
        /* DELAY (time 1, 2, feedback, mix) | MOD + SYNC (how far the clocks are modulated, and the tempo sync of each line) |
           LFO + SYNC (the two rates and their tempo sync) | LFO SHAPE (shape, combine, link, and what modulates the delay) */
        static const uint16_t ids[16] = {16, 17, 18, 19, 125, 126, 146, 147, 14, 15, 144, 145, 160, 161, 162, 163};
        static const char *const nm[16] = {"TIME1", "TIME2", "FDBK", "MIX", "MOD1", "MOD2", "SYNC1", "SYNC2",
                                           "LFO A", "LFO B", "SYNCA", "SYNCB", "SHAPE", "COMB", "LINK", "DLYMD"};
        for (int i = 0; i < 16; i++) {
            int btn = ids[i] >= 144;                              /* (tempo sync: how long one cycle / one echo is, in the Blackbox clock's beats) */
            lu_cell(i >> 2, i & 3, &x, &d);
            LU_SP(n, ids[i], x, d, LU_COL, 38, 2 + (i >> 2), lu_enc_cell[i & 3], btn ? LK_BTN : LK_KNOB, ids[i] < 160 && btn ? LU_ACC2 : LU_ACC1, btn ? 0 : 11, nm[i]);
            n++;
        }
    } else if (page == LP_MIX) {                                  /* OUTPUT, PITCH, GESTURE, FEEL */
        static const uint16_t ids[4] = {22, 23, LU_LEVEL, 21};
        static const char *const nm[4] = {"DRIVE", "DIST", "VOL", "EXT"};
        static const uint16_t gid[4] = {190, 148, 191, 193};
        static const char *const gn[4] = {"REC", "LEN", "UNDO", "LOOP"};
        static const uint16_t pid[4] = {123, 124, 195, 153};      /* PITCH: the two global pitches on top, the two buttons below: VIB (the vibrato) and TUNE (EQUAL / JUST: swapped with SHUFFLE in n14) */
        static const char *const pn[4] = {"P 1-4", "P 5-8", "VIB", "TUNE"};
        for (int i = 0; i < 4; i++) {
            lu_cell(0, i, &x, &d);
            LU_SP(n, ids[i], x, d, LU_COL, 38, 2, lu_enc_cell[i], LK_KNOB, LU_ACC1, 11, nm[i]);
            n++;
            lu_cell(1, i, &x, &d);
            LU_SP(n, pid[i], x, d, LU_COL, 38, 3, lu_enc_cell[i], i < 2 ? LK_KNOB : LK_BTN, LU_ACC1, i < 2 ? 11 : 0, pn[i]);
            n++;
            lu_cell(2, i, &x, &d);
            LU_SP(n, gid[i], x, d, LU_COL, 38, 4, lu_enc_cell[i], LK_BTN, LU_ACC1, 0, gn[i]);
            n++;
        }
        lu_cell(3, 0, &x, &d);                                    /* FEEL: the stereo pan (0 = mono, the cheap path), the pitch drift, the send to the Blackbox's own reverb (FX page: type, size, return): three knobs, */
        LU_SP(n, 180, x, d, LU_COL, 38, 5, lu_enc_cell[0], LK_KNOB, LU_ACC2, 11, "SPREAD");
        n++;
        lu_cell(3, 1, &x, &d);
        LU_SP(n, 181, x, d, LU_COL, 38, 5, lu_enc_cell[1], LK_KNOB, LU_ACC2, 11, "DRIFT");
        n++;
        lu_cell(3, 2, &x, &d);
        LU_SP(n, 182, x, d, LU_COL, 38, 5, lu_enc_cell[2], LK_KNOB, LU_ACC2, 11, "VERB");
        n++;
        lu_cell(3, 3, &x, &d);                                    /* then the engine switch, like the buttons at the bottom of the other panels */
        LU_SP(n, 194, x, d, LU_COL, 38, 5, lu_enc_cell[3], LK_BTN, LU_ACC2, 0, "POWER");
        n++;
    } else if (page == LP_ENV) {                                  /* FAST: attack, release | SLOW: attack, release | VELOCITY: amount, source, target | MIDI (to come) */
        static const uint16_t ids[6] = {210, 211, 212, 213, 214, 215};
        static const char *const nm[6] = {"ATTACK", "RELEASE", "ATTACK", "RELEASE", "AMT", "SOURCE"};
        static const uint8_t pan[6] = {0, 0, 1, 1, 2, 2}, cel[6] = {0, 1, 0, 1, 0, 1};
        for (int i = 0; i < 6; i++) {
            lu_cell(pan[i], cel[i], &x, &d);
            LU_SP(n, ids[i], x, d, LU_COL, 38, 2 + pan[i], lu_enc_cell[cel[i]], i < 5 ? LK_KNOB : LK_BTN, pan[i] == 1 ? LU_ACC2 : LU_ACC1, i < 5 ? 11 : 0, nm[i]);
            n++;
        }
        static const char *const mn[3] = {"LEARN", "FORGET", "CLEAR"};      /* MIDI learn (lira_pad.c): LEARN, then a tap on a knob or an encoder turn, then a controller moved; FORGET = the last control touched; CLEAR = all */
        for (int i = 0; i < 3; i++) {
            lu_cell(3, i, &x, &d);
            LU_SP(n, 220 + i, x, d, LU_COL, 38, 5, lu_enc_cell[i], LK_BTN, LU_ACC2, 0, mn[i]);
            n++;
        }
    } else {
        static const char *const nm[8] = {"SPACE", "KEY", "OCT", "SPAN", "CHORD", "SHUFL", "QUANT", "CYCLE"};      /* KEY: the C D E selector (was ROOT); QUANT (the nearest real note) moved here from MIX */
        static const uint16_t ids[8] = {140, 141, 142, 143, 150, 151, 196, 152};
        static const uint8_t cellof[8] = {0, 1, 2, 3, 0, 1, 2, 3};
        for (int i = 0; i < 8; i++) {
            lu_cell(i >> 2, cellof[i], &x, &d);
            LU_SP(n, ids[i], x, d, LU_COL, 38, 2 + (i >> 2), lu_enc_cell[cellof[i]], i < 4 ? LK_STEP : LK_BTN, LU_ACC1, 11, nm[i]);
            n++;
        }
        static const uint8_t vcell[8] = {0, 1, 2, 3, 0, 1, 2, 3};
        for (int v = 0; v < 8; v++) {                             /* the notes of the voices, a display */
            lu_cell(2 + (v >> 2), vcell[v], &x, &d);
            LU_SP(n, 200 + v, x, d, LU_COL, 38, 4 + (v >> 2), lu_enc_cell[vcell[v]], LK_NOTE, lu_pair_col[v >> 1], 0, vn[v]);
            n++;
        }
    }
    return n;
}

static void lu_plate_rect(int v, int *x, int *d, int *w, int *h)
{
    struct lay L;
    layout(0, &L);
    *x = LU_X0 + v * LU_COL + 1;
    *d = LU_PLATE;
    *w = LU_COL - 2;
    *h = L.foot_y - 4 - LU_PLATE;
}

static void lu_pct(char **q, int v)
{
    *q = put_uint(*q, (unsigned)((v + 5) / 10));
}

static int lu_stepmax(int id)
{
    return id == 140 ? lira_space_count() - 1 : id >= 144 ? 11 : 3 + (id == 141) * 8;
}

/* the knob position (0..1000) a control shows */
static int lu_value(const struct lu_spec *s)
{
    if (s->kind == LK_STEP)
        return lira_ui_chord_get(s->id) * 1000 / lu_stepmax(s->id);
    if (s->kind == LK_KNOB && lira_ui_syncdiv(s->id))                 /* a synced LFO / delay time: the knob shows the division */
        return (lira_ui_syncdiv(s->id) - 1) * 100;
    return lira_ui_get(s->id);
}

/* A knob like a panel's: a dotted track (the arc table of the looper's dial, scaled), the value arc in the colour, a white
 * pointer and a cap. cx / cy = the centre, r = the radius in pixels. */
static void lu_knob(int cx, int cy, int r, int v, int col)
{
    int n = (v * 27 + 500) / 1000;
    for (int i = 0; i < 28; i += 2)
        box(cx + arc[i][0] * r / 11, cy + arc[i][1] * r / 11, 1, 1, C_GREY);
    for (int i = 0; i <= n; i++)
        box(cx + arc[i][0] * r / 11, cy + arc[i][1] * r / 11, 2, 2, col);
    for (int k = 2; k <= r - 3; k++)
        box(cx + arc[n][0] * k / 11, cy + arc[n][1] * k / 11, 1, 1, C_WHITE);
    box(cx - 1, cy - 1, 3, 3, C_GREY);
}

/* a rounded square, as three boxes */
static void lu_round(int x, int d, int w, int h, int col)
{
    box(x + 2, d, w - 4, h, col);
    box(x, d + 2, w, h - 4, col);
    box(x + 1, d + 1, w - 2, h - 2, col);
}

/* a chord voice's pitch: its note name, or (moved off the note by hand) the MIDI number with cents, e.g. 64.37 */
static void lu_pitch_text(int v, char *b)
{
    int h = lira_ui_pitch(v);
    if (h % 100 == 0 && h >= 1200) {
        lira_note_name(h / 100, lira_ui_flats(), b);
        return;
    }
    char *q = b;
    if (h < 0) {
        *q++ = '-';
        h = -h;
    }
    q = put_uint(q, (unsigned)(h / 100));
    *q++ = '.';
    *q++ = (char)('0' + (h % 100) / 10);
    *q++ = (char)('0' + (h % 100) % 10);
    *q = 0;
}

static void lu_draw_spec(const struct lu_spec *s, int bank, int chord)
{
    int cx = s->x + s->w / 2, hot = s->bank == bank && s->bank >= 0;
    char b[10], *q = b;
    box(s->x + 2, s->d, s->w - 4, s->h, LU_CARD);
    if (s->kind == LK_KNOB || s->kind == LK_STEP) {
        int v = lu_value(s), cy = s->d + s->r + 2;
        lu_knob(cx, cy, s->r, v, chord && s->id < 8 ? C_GREY : s->col);
        if (s->id < 8 && chord) {                                 /* chord mode: the voice's note */
            lu_pitch_text(s->id, b);
            text_c(s->x, cy + s->r + 3, s->w, b, C_WHITE, 1);
        } else if (s->id < 8) {                                   /* the note the knob is on: its name on a note, else the MIDI number with a tenth (51.1, 51.2 ...) */
            int h = lira_ui_tunepitch(s->id), nn = (h + 50) / 100;
            if (h == nn * 100) {                                    /* (the name only when the value is exactly the note) */
                lira_note_name(nn, lira_ui_flats(), b);
            } else {
                q = put_uint(b, (unsigned)(h / 100));
                *q++ = '.';
                *q++ = (char)('0' + (h % 100) / 10);
                *q = 0;
            }
            text_c(s->x, cy + s->r + 3, s->w, b, hot ? LU_SEL : LU_DIM, 1);
        } else if (s->kind == LK_STEP && s->id != 140) {          /* a stepped knob shows its setting */
            int k = lira_ui_chord_get(s->id);
            const char *t = b;
            if (s->id >= 144) {
                t = lu_div[k];
            } else if (s->id == 141) {
                t = lira_root_name(k);
            } else if (s->id == 142) {
                lira_note_name(36 + 12 * k, 0, b);
            } else {
                b[0] = (char)('1' + k);
                b[1] = ' ';
                b[2] = 'O';
                b[3] = 'C';
                b[4] = 'T';
                b[5] = 0;
            }
            text_c(s->x, cy + s->r + 3, s->w, t, hot ? LU_SEL : LU_DIM, 1);
        } else if (s->id >= 210 && s->id < 214) {                 /* ENV: the time itself, A(ttack) / R(elease) and the value */
            char t[10];
            t[0] = (char)((s->id & 1) ? 'R' : 'A');            /* (six characters fit under a knob) */
            lira_ui_env_text(s->id, t + 1);
            text_c(s->x, cy + s->r + 3, s->w, t, hot ? LU_SEL : LU_DIM, 1);
        } else if (s->kind == LK_KNOB && lira_ui_syncdiv(s->id)) {     /* synced: the division (1/4, 1/8 ...) in place of the name */
            text_c(s->x, cy + s->r + 3, s->w, lu_div[lira_ui_syncdiv(s->id)], hot ? LU_SEL : LU_DIM, 1);
        } else if (s->r != 8) {                                   /* (the small level knobs carry no label) */
            text_c(s->x, cy + s->r + 3, s->w, s->name, hot ? LU_SEL : LU_DIM, 1);
        }
    } else if (s->kind == LK_BTN) {                               /* two lines: what it is, what it is set to */
        const char *st = "";
        int on = 1;
        if (s->id >= 100 && s->id < 104)
            st = lu_touch[lira_ui_get(s->id)], on = lira_ui_get(s->id) != 0;
        else if (s->id >= 104 && s->id < 108)
            st = lu_src[lira_ui_get(s->id)], on = lira_ui_get(s->id) != 1;
        else if (s->id >= 144 && s->id < 148)
            st = lu_div[lira_ui_chord_get(s->id)], on = lira_ui_chord_get(s->id) != 0;
        else if (s->id == 148)
            st = lu_len[lira_ui_chord_get(148)], on = 0;
        else if (s->id == 190)
            st = lu_gst[lira_ui_chord_get(158)], on = lira_ui_chord_get(158) != 0;
        else if (s->id == 191)
            st = lu_lay[lira_ui_chord_get(149)], on = lira_ui_chord_get(149) != 0;
        else if (s->id == 194)
            st = lira_ui_chord_get(194) ? "OFF" : "ON", on = !lira_ui_chord_get(194);
        else if (s->id == 195)
            st = lira_ui_chord_get(195) ? "ON" : "OFF", on = lira_ui_chord_get(195);
        else if (s->id == 193)
            st = lira_ui_chord_get(167) ? "NEXT" : lira_ui_chord_get(158) == 6 ? "PLAY" : "STOP", on = lira_ui_chord_get(158) == 6;
        else if (s->id >= 160 && s->id < 164) {
            int k = lira_ui_chord_get(s->id);
            st = lu_lfo_val[s->id - 160][k];
            on = s->id == 163 ? k != 1 : k != 0;
        } else if (s->id == 150)
            st = lira_ui_chord_get(150) ? "ON" : "OFF", on = lira_ui_chord_get(150);
        else if (s->id == 153)
            st = lira_ui_chord_get(153) ? "JUST" : "EQUAL", on = lira_ui_chord_get(153);
        else if (s->id == 215) {
            static const char *const sn[4] = {"STEADY", "TOUCH", "SLIDE", "MIDI"};
            st = sn[lira_ui_get(215) & 3], on = lira_ui_get(215) != 0;
        }
        else if (s->id == 220)
            st = lira_ui_learn(0, 0) & 1 ? "ON" : "OFF", on = lira_ui_learn(0, 0) & 1;
        else if (s->id == 221)
            st = "LAST", on = 0;
        else if (s->id == 222) {
            int mapped = lira_ui_learn(0, 0) >> 8;
            b[0] = (char)('0' + mapped / 10 % 10);
            b[1] = (char)('0' + mapped % 10);
            b[2] = 0;
            st = mapped > 9 ? b : b + 1;
            on = mapped != 0;
        } else
            on = 0;
        if (on)
            box(s->x + 3, s->d + 3, s->w - 6, s->h - 6, lu_dark(s->col));
        frame(s->x + 2, s->d + 2, s->w - 4, s->h - 4, on ? s->col : LU_LINE, 1);
        text_c(s->x, s->d + 8, s->w, s->name, hot ? LU_SEL : LU_DIM, 1);
        if (*st)
            text_c(s->x, s->d + 21, s->w, st, on ? C_WHITE : LU_DIM, 1);
    } else {                                                      /* a note of a voice */
        lu_pitch_text(s->id - 200, b);
        if (lira_ui_pitch(s->id - 200) % 100 || lira_ui_pitch(s->id - 200) < 1200)
            text_c(s->x, s->d + 10, s->w, b, chord ? C_WHITE : C_GREY, 1);       /* moved off the note: the number */
        else {                                                    /* the letter big, the sharp and octave small */
            int rest = 0;
            while (b[1 + rest])
                rest++;
            int x0 = s->x + (s->w - 12 - 6 * rest) / 2;
            char l1[2] = {b[0], 0};
            text(x0, s->d + 6, l1, chord ? C_WHITE : C_GREY, 2);
            text(x0 + 12, s->d + 14, b + 1, chord ? C_WHITE : C_GREY, 1);
        }
        q = put_uint(b, (unsigned)(s->id - 200 + 1));
        *q = 0;
        text_c(s->x, s->d + 26, s->w, b, s->col, 1);
    }
    if (s->kind != LK_NOTE) {                                     /* MIDI learn: a dot on a control that has a controller; a frame on the one waiting for one */
        if (lira_ui_learn(5, s->id))
            box(s->x + s->w - 8, s->d + 3, 3, 3, LU_SEL);
        if (lira_ui_learn(6, 0) == s->id)
            frame(s->x + 2, s->d, s->w - 4, s->h, LU_SEL, 1);
    }
}

static void draw_lira(void)
{
    struct lay L;
    layout(0, &L);
    int sel = lira_ui_sel(-1), page = sel & 15, bank = (sel >> 4) & 7, chord = lira_ui_chord_get(150);
    struct lu_spec sp[LU_MAXS];
    int n = lu_specs(sel, sp);
    char b[40], *q;
    static const char *const ptitle[LU_TABS][4] = {{"PAIR 1-2", "PAIR 3-4", "PAIR 5-6", "PAIR 7-8"},
                                                   {"DELAY", "DLY MOD/SYNC", "LFO + SYNC", "LFO SHAPE"},
                                                   {"OUTPUT", "PITCH", "GESTURE", "FEEL"},
                                                   {"TONAL SPACE", "VOICING", "VOICES 1-4", "VOICES 5-8"},
                                                   {"FAST", "SLOW", "VELOCITY", "MIDI LEARN"}};
    box(1, 1, P->w - 2, TOPBAR, C_BG);
    int learn = lira_ui_learn(0, 0) & 1;
    text(6, 4, learn ? "MIDI LEARN!" : "ELIRA-8", learn ? LU_SEL : C_WHITE, 1);          /* (the version follows below, only while no knob value is shown there) */
    int last = lira_ui_last(-1);
    q = b;
    *q = 0;
    if (page == LP_CHORD) {                                       /* the tonal space and its root */
        for (const char *t = lira_ui_space_name(); *t;)
            *q++ = *t++;
        *q++ = ' ';
        for (const char *t = lira_root_name(lira_ui_chord_get(141)); *t;)
            *q++ = *t++;
        *q = 0;
    } else {
        for (int i = 0; i < n; i++)
            if (sp[i].id == last && sp[i].kind == LK_KNOB) {
                if (last < 8) {
                    char *t = b;
                    *t++ = 'V';
                    *t++ = (char)('1' + last);
                    q = t;
                } else if (last >= 210 && last < 214) {             /* (the top bar holds 8 characters: FA / FR / SA / SR and the time) */
                    static const char ab[4][3] = {"FA", "FR", "SA", "SR"};
                    *q++ = ab[last - 210][0];
                    *q++ = ab[last - 210][1];
                } else {
                    for (const char *t = sp[i].name; *t;)
                        *q++ = *t++;
                }
                *q++ = ' ';
                if (lira_ui_env_text(last, q))
                    while (*q)
                        q++;
                else
                    lu_pct(&q, lira_ui_get(last));
                *q = 0;
            }
    }
    /* (the governor's SHED and the load readouts that stood here: docs/diagnostics.md) */
    b[8] = 0;                                                     /* (it must stay clear of the switches) */
    if (!learn)
        text(54, 4, b, *b ? C_WHITE : C_GREY, 1);
    if (!learn && !*b)
        text(48, 4, " v" VER_DRONE, C_WHITE, 1);                   /* (the knob value takes this room: 54 px on) */
    draw_load(P->w - 10);                                         /* the overload warning at the right, as on the other pages (looper_page.c draw_load) */
    int mom = lira_ui_momentary(0), sine = lira_ui_chord_get(154), fr = lira_ui_chord_get(157), xs = lira_ui_chord_get(156), gm = lira_ui_chord_get(158);
    /* six switches at the right, 32 px wide every 33, from the right: LATCH / HOLD, TRI / SINE, X:IN / X:MIX / X:ALL, STEP / FREE, REC, BTN */
#define LU_SW(k) (P->w - 45 - 33 * (k))                           /* (the overload warning sits right of them) */
    frame(LU_SW(0), 2, 32, TOPBAR - 2, mom ? LU_ACC2 : LU_LINE, 1);
    text_c(LU_SW(0), 4, 32, mom ? "HOLD" : "LATCH", LU_DIM, 1);
    frame(LU_SW(1), 2, 32, TOPBAR - 2, sine ? LU_ACC1 : LU_LINE, 1);
    text_c(LU_SW(1), 4, 32, sine ? "SINE" : "TRI", sine ? C_WHITE : LU_DIM, 1);
    frame(LU_SW(2), 2, 32, TOPBAR - 2, xs ? LU_ACC2 : LU_LINE, 1);
    text_c(LU_SW(2), 4, 32, xs == 0 ? "X:IN" : xs == 1 ? "X:MIX" : "X:ALL", xs ? C_WHITE : LU_DIM, 1);
    frame(LU_SW(3), 2, 32, TOPBAR - 2, fr ? LU_ACC1 : LU_LINE, 1);                    /* what the encoders do to a chord voice: a semitone a click, or free */
    text_c(LU_SW(3), 4, 32, fr ? "FREE" : "STEP", fr ? C_WHITE : LU_DIM, 1);
    {                                                             /* the gesture recorder (like SAMPLR's): armed, recording (the bar fills), looping (a marker goes round), stopped */
        int pr = lira_ui_chord_get(166);
        if (gm == 2 || gm == 5)
            box(LU_SW(4), 2, 4 + 28 * pr / 8, TOPBAR - 2, LU_SEL);
        frame(LU_SW(4), 2, 32, TOPBAR - 2, gm == 3 ? LU_ACC2 : gm == 2 || gm == 5 || gm == 1 || gm == 4 ? LU_SEL : LU_LINE, 1);
        if (gm == 3)
            box(LU_SW(4) + 2 + 26 * pr / 8, 4, 3, TOPBAR - 6, C_WHITE);
        text_c(LU_SW(4), 4, 32, gm == 3 ? "LOOP" : gm == 1 || gm == 4 ? "ARM" : gm == 5 ? "OVR" : lira_ui_chord_get(167) ? "NEXT" : gm == 6 ? "STOP" : "REC", gm ? C_WHITE : LU_DIM, 1);
    }
    int bt = lira_ui_chord_get(165);                              /* the eight round buttons: the voice plates, or the stock buttons */
    frame(LU_SW(5), 2, 32, TOPBAR - 2, bt ? LU_ACC2 : LU_LINE, 1);
    text_c(LU_SW(5), 4, 32, "BTN", bt ? C_WHITE : LU_DIM, 1);
    box(1, TOPBAR + 2, P->w - 2, L.foot_y - TOPBAR - 3, C_BG);

    for (int p = 0; p < 4; p++) {                                 /* the four panels (OUTPUT is one wide panel) */
        int x = LU_X0 + p * 2 * LU_COL, hot = bank == 2 + p, pw = 2 * LU_COL;
        frame(x + 1, LU_PANEL, pw - 2, LU_PANH, hot ? LU_SEL : LU_LINE, 1);
        text_c(x, LU_PANEL + 4, pw, ptitle[page][p], hot ? LU_SEL : LU_DIM, 1);
        if (page == LP_VOICES)
            box(x + 6, LU_PANEL + 13, 2 * LU_COL - 12, 1, lu_pair_col[p]);
    }
    for (int g = 0; g < 4; g++)                                   /* the voice squares: pair g's 2 levels over its 2 voices (the colour bars first, so the encoders' frame lies over them) */
        box(LU_X0 + g * 2 * LU_COL + 6, LU_STRIP, 2 * LU_COL - 12, 2, lu_pair_col[g]);
    for (int i = 0; i < n; i++)
        lu_draw_spec(&sp[i], bank, chord);
    if (page == LP_ENV) {                                         /* VELOCITY's free fourth cell: what the SOURCE chosen means, in a few words */
        static const char *const hint[4][4] = {{"EVERY", "PLATE", "PLAYS", "FULL"}, {"HIT", "HEIGHT", "TOP=", "LOUD"}, {"SLIDE", "UP/DN", "WHILE", "HELD"}, {"MIDI", "NOTE", "VELO-", "CITY"}};
        int hx, hd;
        lu_cell(2, 2, &hx, &hd);                                  /* (the bottom row of the panel: two lines across both cells) */
        for (int i = 0; i < 2; i++) {
            char hb[14], *hq = hb;
            for (const char *w = hint[lira_ui_get(215) & 3][2 * i]; *w; w++)
                *hq++ = *w;
            *hq++ = ' ';
            for (const char *w = hint[lira_ui_get(215) & 3][2 * i + 1]; *w; w++)
                *hq++ = *w;
            *hq = 0;
            text_c(hx, hd + 8 + 11 * i, 2 * LU_COL, hb, LU_DIM, 1);
        }
    }
    if (page == LP_ENV) {                                         /* the MIDI panel's fourth cell: what has arrived since boot (J jack, U USB, C raw USB packets): tells whether USB reaches the unit at all */
        int sx, sd;
        lu_cell(3, 3, &sx, &sd);
        char t1[12], t2[12], *w;
        int vals[3] = {lira_ui_learn(7, 0), lira_ui_learn(8, 0), lira_ui_learn(9, 0)};
        for (int k = 0; k < 3; k++)
            vals[k] = vals[k] > 999 ? 999 : vals[k] < 0 ? 0 : vals[k];
        w = t1;
        *w++ = 'J';
        w = put_uint(w, (unsigned)vals[0]);
        *w = 0;
        w = t2;
        *w++ = 'U';
        w = put_uint(w, (unsigned)vals[1]);
        *w++ = ' ';
        *w++ = 'C';
        w = put_uint(w, (unsigned)vals[2]);
        *w = 0;
        text_c(sx, sd + 10, 2 * LU_COL / 2, "IN", LU_DIM, 1);
        text_c(sx, sd + 19, LU_COL, t1, vals[0] ? C_WHITE : LU_DIM, 1);
        text_c(sx - 4, sd + 28, LU_COL + 8, t2, vals[1] || vals[2] ? C_WHITE : LU_DIM, 1);
    }
    for (int g = 0; g < 4; g++) {                                 /* the squares' frames, over everything of theirs: the one the encoders are on is orange */
        int x = LU_X0 + g * 2 * LU_COL;
        frame(x + 1, LU_STRIP, 2 * LU_COL - 2, LU_PLATE - LU_STRIP - 3, bank == lu_pb(g) ? LU_SEL : LU_LINE, 1);
    }
    for (int v = 0; v < 8; v++) {                                 /* the plates */
        int x, d, w, h, on = lira_ui_key_get(v), col = lu_pair_col[v >> 1];
        lu_plate_rect(v, &x, &d, &w, &h);
        lu_round(x, d, w, h, on ? col : LU_LINE);
        lu_round(x + 2, d + 2, w - 4, h - 4, on ? lu_dark(col) : LU_CARD);
        q = put_uint(b, (unsigned)(v + 1));
        *q = 0;
        text_c(x, d + h / 2 - 8, w, b, on ? C_WHITE : C_GREY, 2);
        if (lira_ui_learn(5, 300 + v))                            /* MIDI learn: a dot on a plate that has a controller, a frame on the one waiting for one */
            box(x + w - 8, d + 4, 3, 3, LU_SEL);
        if (lira_ui_learn(6, 0) == 300 + v)
            frame(x, d, w, h, LU_SEL, 1);
    }
    for (int k = 0; k < 6; k++) {                                 /* ... and on the top bar's switches */
        if (lira_ui_learn(5, 310 + k))
            box(LU_SW(k) + 28, 3, 3, 3, LU_SEL);
        if (lira_ui_learn(6, 0) == 310 + k)
            frame(LU_SW(k), 2, 32, TOPBAR - 2, LU_SEL, 1);
    }
    if (learn && (looper_ticks() >> 5 & 1u))                     /* MIDI learn: the frame flashes, like INFO's */
        frame(0, 0, P->w, P->hg, LU_SEL, 2);
}

/* the footer: the page tabs (the stock FX button sits at the right, drawn by the caller) */
static void lira_footer(const struct lay *L)
{
    int page = lira_ui_sel(-1) & 15;
    for (int i = 0; i < LU_TABS; i++) {                          /* in the footer CHORD comes before MIX (the pages keep their numbers) */
        int q = lu_taborder[i];
        frame(LU_X0 + LU_TABW * i, L->foot_y + 2, LU_TABW - 2, FOOT - 3, page == q ? C_WHITE : LU_LINE, 1);
        text_c(LU_X0 + LU_TABW * i, L->foot_y + 4, LU_TABW - 2, lu_tabname[q], page == q ? C_WHITE : LU_DIM, 1);
    }
    save_button(LU_X0 + LU_TABW * LU_TABS + 2, L->foot_y + 2, P->w - LU_X0 - LU_TABW * LU_TABS - 6, FOOT - 3);     /* SAVE TO PROJECT (bbmod.bin and bbgen.bin) */
}

static void lira_page_set(int p, int bank)
{
    lira_ui_sel((p & 15) | (bank & 7) << 4);
    P->entered = 0;
    P->sig = 0;
}

static int lira_footer_hit(int x)
{
    int i = (x - LU_X0) / LU_TABW;
    if (x >= LU_X0 + LU_TABW * LU_TABS) {                      /* the end of the footer: SAVE TO PROJECT (not in learn mode: it is no control to learn) */
        lira_ui_save(0);
        P->sig = 0;
        return 1;
    }
    if (x < LU_X0 || i >= LU_TABS || (x - LU_X0) % LU_TABW >= LU_TABW - 2)
        return 0;
    lira_page_set(lu_taborder[i], 2);                          /* a new tab: its first panel is the encoder group */
    return 1;
}

/* BACK: the encoders go to the other four voices (from a panel: to voices 1-4) */
static void lira_back(void)
{
    int sel = lira_ui_sel(-1), bank = (sel >> 4) & 7;
    lira_page_set(sel & 15, bank == 0 ? 1 : 0);
}

static void lu_bank(int bank);

/* INFO (SHIFT elsewhere): the encoders move on within the part of the page they are in. The panels above: the next panel of the tab
   that has encoder controls (four, or three); the voice squares: the next pair. */
static void lira_shift(void)
{
    int sel = lira_ui_sel(-1), bank = (sel >> 4) & 7;
    if (bank <= 1 || bank >= 6) {                                 /* the voice squares: pair 1-2, 3-4, 5-6, 7-8, round */
        int p = bank <= 1 ? bank : bank - 4;
        bank = lu_pb((p + 1) & 3);
    } else {
        struct lu_spec sp[LU_MAXS];
        int n = lu_specs(sel, sp);
        for (int k = 1; k <= 4; k++) {
            int b = 2 + (bank - 2 + k) % 4, has = 0;
            for (int i = 0; i < n; i++)
                has |= sp[i].bank == b;
            if (has) {
                bank = b;
                break;
            }
        }
    }
    lu_bank(bank);
}

static void lu_bank(int bank)
{
    int sel = lira_ui_sel(-1);
    if (((sel >> 4) & 7) != bank) {
        lira_ui_sel((sel & 15) | bank << 4);
        P->entered = 0;
        P->sig = 0;
    }
}

/* a control set to a position (0..1000) */
static void lu_set(const struct lu_spec *s, int v)
{
    v = v < 0 ? 0 : v > 1000 ? 1000 : v;
    if (s->kind == LK_STEP) {
        int mx = lu_stepmax(s->id);
        lira_ui_chord_set(s->id, (v * mx + 500) / 1000);
    } else if (s->kind == LK_KNOB && lira_ui_syncdiv(s->id)) {
        lira_ui_syncpos(s->id, v);
    } else if (s->kind == LK_KNOB && !(s->id < 8 && lira_ui_chord_get(150))) {
        lira_ui_set(s->id, v);
    }
}

/* the buttons that cycle through choices and have a first one to go back to (FM, TOUCH, the sync divisions, LEN, the velocity switches) */
static int lu_btn_resets(int id)
{
    return (id >= 100 && id < 108) || id == 148 || id == 215;
}

/* a control back to its default (the double tap) */
static void lu_reset(const struct lu_spec *s)
{
    if (s->kind == LK_BTN) {
        if (s->id >= 144 && s->id < 149)
            lira_ui_chord_set(s->id, 0);
        else
            lira_ui_set(s->id, 0);
    } else if (s->kind == LK_STEP) {
        static const uint8_t def[4] = {0, 0, 1, 2};
        lira_ui_chord_set(s->id, s->id >= 144 ? 0 : def[s->id - 140]);
    } else if (s->kind == LK_KNOB && !(s->id < 8 && lira_ui_chord_get(150))) {
        lira_ui_set(s->id, lira_ui_default(s->id));
    }
}

/* tapping a button, or stepping it with an encoder */
static void lu_press(const struct lu_spec *s, int dir)
{
    int id = s->id;
    if (id >= 100 && id < 104)
        lira_ui_set(id, (lira_ui_get(id) + (dir < 0 ? 2 : 1)) % 3);
    else if (id >= 104 && id < 108)
        lira_ui_set(id, (lira_ui_get(id) + (dir < 0 ? 8 : 1)) % 9);
    else if (id >= 160 && id < 164)
        lira_ui_action(10 + id - 160);
    else if (id >= 144 && id < 148)                               /* a tap (or a MIDI press): sync on / off (the knob beside it chooses the division) */
        lira_ui_sync_toggle(id);
    else if (id == 148)
        lira_ui_chord_set(148, (lira_ui_chord_get(148) + (dir < 0 ? 3 : 1)) & 3);
    else if (id == 190)
        lira_ui_action(7);
    else if (id == 191)
        lira_ui_action(9);
    else if (id == 193)
        lira_ui_action(15);
    else if (id == 194)
        lira_ui_action(18);
    else if (id == 195)
        lira_ui_action(19);
    else if (id == 196)
        lira_ui_action(20);
    else if (id == 150)
        lira_ui_action(0);
    else if (id == 151)
        lira_ui_action(1);
    else if (id == 152)
        lira_ui_action(2);
    else if (id == 153)
        lira_ui_action(3);
    else if (id == 215)                                           /* VELOCITY SOURCE: STEADY, TOUCH, SLIDE, MIDI */
        lira_ui_set(id, (lira_ui_get(id) + (dir < 0 ? 3 : 1)) % 4);
    else if (id == 220)
        lira_ui_learn(1, 0);
    else if (id == 221)
        lira_ui_learn(3, -1);
    else if (id == 222)
        lira_ui_learn(4, 0);
}

/* MIDI learn on buttons (lira_pad.c lira_midi_msg calls these from the audio task): a learned controller crossing 64 upward presses the button (cycling
 * buttons step on, toggles flip); a plate in HOLD follows the controller (down at 64 and over, up below). Ids: the spec ids of the buttons, 300 + voice for
 * a plate, 310 + k for the top bar's switches (0 LATCH / HOLD, 1 TRI / SINE, 2 X:, 3 STEP / FREE, 4 REC, 5 BTN). */
int lira_btn_press(int id, int down)
{
    if (id >= 300 && id < 308) {
        int v = id - 300;
        if (lira_ui_momentary(0))
            lira_ui_key(v, down);
        else if (down)
            lira_ui_key(v, !lira_ui_key_get(v));
    } else if (id >= 310 && id < 316 && down) {
        int k = id - 310;
        if (k == 0)
            lira_ui_momentary(1);
        else
            lira_ui_action(k == 1 ? 4 : k == 2 ? 5 : k == 3 ? 6 : k == 4 ? 7 : 8);
    } else if (down) {
        struct lu_spec sp = {0};
        sp.id = (uint16_t)id;
        lu_press(&sp, 1);
    }
    P->sig = 0;
    return 0;
}

int lira_step_max(int id)                                           /* a stepped control's highest step (the chord page's SPACE, KEY, OCT, SPAN) */
{
    return lu_stepmax(id);
}

/* what MIDI learn can take: every control but the note displays and the learn buttons themselves */
static int lu_learnable(const struct lu_spec *s)
{
    return s->kind != LK_NOTE && !(s->id >= 220 && s->id <= 222);
}

/* kind 0 down, 1 move, 2 up; x / d in page pixels. A knob turns by 80 px of travel up or down from where it was touched. */
static void lira_touch(int kind, int id, int x, int d)
{
    int sel = lira_ui_sel(-1);
    struct lu_spec sp[LU_MAXS];
    int n = lu_specs(sel, sp);
    if (kind == 2) {
        if (lira_ui_drag(id, 1, 0, 0, 0, 0) == 1)
            lira_ui_key(lira_ui_drag(id, 2, 0, 0, 0, 0), 0);
        lira_ui_drag(id, 0, 0, 0, 0, 0);
        return;
    }
    if (kind == 1) {
        int dk = lira_ui_drag(id, 1, 0, 0, 0, 0);
        if ((dk == 1 || dk == 4) && lira_ui_get(215) == 2) {         /* VELOCITY SOURCE = SLIDE: a plate held follows the finger's height, live (top full, bottom soft) */
            int v = lira_ui_drag(id, 2, 0, 0, 0, 0), px, pd, pw, ph;
            lu_plate_rect(v, &px, &pd, &pw, &ph);
            int hgt = ph > 0 ? 1000 - (d - pd) * 1000 / ph : 1000;
            lira_ui_tapvel(v, hgt < 0 ? 0 : hgt > 1000 ? 1000 : hgt);
            return;
        }
        if (lira_ui_drag(id, 1, 0, 0, 0, 0) == 3) {
            int i = lira_ui_drag(id, 2, 0, 0, 0, 0), dy = lira_ui_drag(id, 3, 0, 0, 0, 0) - d;
            if (dy > -4 && dy < 4 && !(i < n && sp[i].id < 8 && lira_ui_chord_get(150)))
                return;                                           /* a tap (finger jitter) moves nothing: the double tap then resets cleanly */
            lira_ui_tap(0xffff, 0, 0);                            /* a drag is not the first half of a double tap */
            if (i < n && sp[i].id < 8 && lira_ui_chord_get(150)) {     /* chord mode: the voice's pitch, free (60 semitones over 80 px), with a detent on every note */
                int r = lira_ui_pitch_unstall(lira_ui_drag(id, 4, 0, 0, 0, 0)) + dy * 75;      /* (every value reachable; a short flat spot at each exact note) */
                lira_ui_pitch_set(sp[i].id, lira_ui_pitch_stall(r));
            } else if (i < n) {
                lu_set(&sp[i], lira_ui_drag(id, 4, 0, 0, 0, 0) + (lira_ui_drag(id, 3, 0, 0, 0, 0) - d) * 1000 / 80);
                if (sp[i].id < 8 && sp[i].kind == LK_KNOB)
                    lira_ui_tune_detent(sp[i].id);                /* a detent on every note */
            }
        }
        return;
    }
    if (lira_ui_drag(id, 1, 0, 0, 0, 0) == 1)                     /* this finger's slot still holds a plate (its lift never came): let it go */
        lira_ui_key(lira_ui_drag(id, 2, 0, 0, 0, 0), 0);
    lira_ui_drag(id, 0, 0, 0, 0, 0);
    if (d <= TOPBAR + 1) {
        int k = x < P->w - 13 ? (P->w - 13 - x) / 33 : -1;                              /* the switches: 0 LATCH, 1 TRI / SINE, 2 X:, 3 STEP / FREE, 4 REC, 5 BTN */
        if (k >= 0 && k <= 5 && (lira_ui_learn(0, 0) & 1)) {      /* MIDI learn: the switch is chosen */
            lira_ui_learn(2, 310 + k);
            lira_ui_last(310 + k);                                 /* (so FORGET knows it) */
            return;
        }
        if (k == 0)
            lira_ui_momentary(1);
        else if (k == 1)
            lira_ui_action(4);
        else if (k == 2)
            lira_ui_action(5);
        else if (k == 3)
            lira_ui_action(6);
        else if (k == 4)
            lira_ui_action(7);
        else if (k == 5)
            lira_ui_action(8);
        return;
    }
    for (int v = 0; v < 8; v++) {                                 /* plates */
        int px, pd, pw, ph;
        lu_plate_rect(v, &px, &pd, &pw, &ph);
        if (x >= px - 1 && x < px + pw + 1 && d >= pd && d < pd + ph + 4) {
            if (lira_ui_learn(0, 0) & 1) {                        /* MIDI learn: the plate is chosen */
                lira_ui_learn(2, 300 + v);
                lira_ui_last(300 + v);
                return;
            }
            lira_ui_tapvel(v, ph > 0 ? 1000 - (d - pd) * 1000 / ph : 1000);   /* (velocity TAP: the top of the plate is full, its bottom soft) */
            if (lira_ui_momentary(0)) {
                lira_ui_key(v, 1);
                lira_ui_drag(id, 0, 1, v, 0, 0);
            } else {
                lira_ui_key(v, !lira_ui_key_get(v));
                if (lira_ui_get(215) == 2)
                    lira_ui_drag(id, 0, 4, v, 0, 0);                  /* (a latched plate can be slid while the finger stays on it: the lift does not switch it off) */
            }
            return;
        }
    }
    for (int pass = 0, i = 0, hit = -1; pass < 2 && hit < 0; pass++)       /* (pass 1: a finger a few pixels outside a control, in the gaps between them, still takes the nearest) */
        for (i = 0; i < n; i++) {
            int m = pass ? 4 : 0;
            if (!(x >= sp[i].x - m && x < sp[i].x + sp[i].w + m && d >= sp[i].d - m && d < sp[i].d + sp[i].h + m && sp[i].kind != LK_NOTE))
                continue;
            hit = i;
            lu_bank(sp[i].bank);
            if (sp[i].id != 221)                                      /* (FORGET acts on the control touched last: it must not become that one) */
                lira_ui_last(sp[i].id);
            if (lu_learnable(&sp[i]) && (lira_ui_learn(0, 0) & 1)) {  /* MIDI learn: the control (knob or button) is chosen, the next controller moved is its */
                lira_ui_learn(2, sp[i].id);
                return;
            }
            if (sp[i].kind == LK_BTN && lu_btn_resets(sp[i].id) && lira_ui_tap(sp[i].id, looper_ticks(), DTAP))
                lu_reset(&sp[i]);                                 /* a double tap on a cycling button: back to its first choice (it has cycled twice by then) */
            else if (sp[i].kind == LK_BTN)
                lu_press(&sp[i], 1);
            else if (lira_ui_tap(sp[i].id, looper_ticks(), DTAP))
                lu_reset(&sp[i]);                                 /* a double tap: back to the default */
            else
                lira_ui_drag(id, 0, 3, i, d, sp[i].id < 8 && lira_ui_chord_get(150) ? lira_ui_pitch(sp[i].id) : lu_value(&sp[i]));
            return;
        }
    for (int p = 0; p < 4; p++)                                   /* the empty part of a panel or voice group: just makes it the encoders' */
        if (x >= LU_X0 + p * 2 * LU_COL && x < LU_X0 + (p + 1) * 2 * LU_COL && d >= LU_PANEL && d < LU_PANEL + LU_PANH) {
            lu_bank(2 + p);
            return;
        }
    if (d >= LU_STRIP && d < LU_PLATE - 1 && x >= LU_X0)
        lu_bank(lu_pb(x < LU_X0 ? 0 : (x - LU_X0) / (2 * LU_COL) > 3 ? 3 : (x - LU_X0) / (2 * LU_COL)));
}

/* The four encoders turn the controls of the active group. */
static void lira_knob(int knob, int counts)
{
    struct lu_spec sp[LU_MAXS];
    int sel = lira_ui_sel(-1), bank = (sel >> 4) & 7, n = lu_specs(sel, sp);
    for (int i = 0; i < n; i++)
        if (sp[i].bank == bank && sp[i].enc == knob) {
            if (lu_learnable(&sp[i]) && (lira_ui_learn(0, 0) & 1)) {  /* MIDI learn: turning an encoder chooses its control, it does not change it */
                lira_ui_learn(2, sp[i].id);
                lira_ui_last(sp[i].id);
                return;
            }
            int d = counts / 8, chord = lira_ui_chord_get(150);
            if (d == 0)
                d = counts > 0 ? 1 : -1;
            if (sp[i].kind == LK_NOTE || (sp[i].kind == LK_KNOB && sp[i].id < 8 && chord)) {
                int v = sp[i].kind == LK_NOTE ? sp[i].id - 200 : sp[i].id;
                if (chord && lira_ui_chord_get(157)) {               /* FREE: 0.05 semitone per unit, like the tune knob's own encoder feel */
                    lira_ui_pitch_enc(v, d * 5);                         /* (through the same detent) */
                } else if (chord) {                                  /* STEP: a semitone every ~100 counts; off a note, the next one in that direction */
                    int st = lira_ui_accum(knob, counts, 100);
                    for (int k = 0; k < (st < 0 ? -st : st); k++) {
                        int h = lira_ui_pitch(v), nh = st > 0 ? (h / 100 + 1) * 100 : h % 100 ? (h / 100) * 100 : h - 100;
                        lira_ui_pitch_set(v, nh < 3300 && nh < h ? (h < 3300 ? nh : 3300) : nh > 9300 && nh > h ? (h > 9300 ? nh : 9300) : nh);   /* STEP stays within A1..A6 (FREE and the drag go the oscillator's whole range) */
                    }
                }
            } else if (sp[i].kind == LK_KNOB && lira_ui_syncdiv(sp[i].id)) {     /* a synced LFO / delay time: a click per division, no wrap */
                lira_ui_chord_set(sp[i].id + 130, lira_ui_syncdiv(sp[i].id) + lira_ui_accum(knob, counts, 300));
                if (!lira_ui_chord_get(sp[i].id + 130))
                    lira_ui_chord_set(sp[i].id + 130, 1);                   /* (stepping below 1/... stays on: the button switches it off) */
            } else if (sp[i].kind == LK_BTN && sp[i].id >= 144 && sp[i].id < 148) {   /* the SYNC button's own encoder: also steps the division (on / off stays the button's) */
                int st = lira_ui_accum(knob, counts, 300), v = lira_ui_chord_get(sp[i].id);
                if (st && v)
                    lira_ui_chord_set(sp[i].id, v + st < 1 ? 1 : v + st);
                else if (st > 0)
                    lira_ui_sync_toggle(sp[i].id);
            } else if (sp[i].kind == LK_BTN || sp[i].kind == LK_STEP) {   /* like the stock lists: a step per ~300 counts */
                int st = lira_ui_accum(knob, counts, 300);
                if (sp[i].kind == LK_STEP && st)
                    lira_ui_chord_set(sp[i].id, lira_ui_chord_get(sp[i].id) + st);
                for (int k = 0; sp[i].kind == LK_BTN && sp[i].id < 190 && k < (st < 0 ? -st : st) && k < 3; k++)
                    lu_press(&sp[i], st > 0 ? 1 : -1);
            } else if (sp[i].id < 8 && !lira_ui_chord_get(157)) {     /* STEP (top bar), outside chord mode: a click is a semitone (a step per ~100 counts) */
                int st = lira_ui_accum(knob, counts, 100);
                for (int k = 0; k < (st < 0 ? -st : st); k++)
                    lira_ui_tune_step(sp[i].id, st > 0 ? 1 : -1);
            } else if (!(sp[i].id < 8 && chord)) {
                lira_ui_set(sp[i].id, lira_ui_get(sp[i].id) + d);
            }
            lira_ui_last(sp[i].id);
            return;
        }
}
