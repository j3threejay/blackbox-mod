/*
 * LIRA-8 on a pad. Original 1010music Blackbox, firmware 3.1.9. The engine is src/lira.c (port of Mike Moreno DSP's
 * LIRA-8); this file puts it on Sample pads.
 *
 * Selecting: the pad's Fidelity list (filter.c) gains "LIRA" as its last entry. A Sample pad set to LIRA still plays
 * its sample's voices (load any sample, Loop Mode on so the voice lasts while the pad is held), but each voice's
 * audio is replaced by the LIRA output where the sample reader hands it to the voice render (FUN_08055bb8: Level,
 * ADSR, filter, mix; reached by tail calls at 0x080572ba and 0x0805825e), so the pad's Level, envelope, filter,
 * saturation, pan, FX sends and sequencer all apply to it. (3.1.o put it after the ADSR, at the filter: no Level, no
 * envelope, a hard cut when the voice ended.)
 *
 * Playing: every live voice of the pad holds LIRA sensors down. Which sensors comes from the voice's pitch relative to
 * the sample (the rate filter.c parks for the voice reader): the root note holds all eight; 1..8 semitones above it
 * hold sensor 1..8 alone; any other note holds all eight. So a pad tap is the full drone, and the Keys screen (C# to
 * G# above the root) plays the sensors one by one, like LIRA-8's own C1..G1 keys.
 * The LIRA's sound comes out of one voice of the pad (the "owner", the first that plays); the others stay silent and
 * only hold sensors. Its own touch envelopes (Touch: Fast 100 ms / Slow 200 ms in, 8 s out) shape the sound; keep the
 * pad's Sustain up.
 *
 * Settings: 25 new pad parameters (0x1db..0x1f3), shown on the pad's pages 2, 3 and 4 in place of the loop, LFO and
 * (empty) fourth page while Fidelity is LIRA (page 2 keeps Loop Mode first). A Sample pad's store (cell type 3) holds
 * 59 of its 64 entries, so the new values do not live there: they are kept per pad position in the pool (below) and the
 * firmware's store getter / setter (0x08093e9c / 0x08093ecc, lira_thunk.S) answer for them. They are NOT saved with
 * the project: a power cycle returns them to LIRA-8's defaults. Fixed at LIRA-8's defaults: LFO combine (sum), LFO link
 * (on), FM switch, total feedback, delay LFO shape (triangle), quantize, volume.
 *
 * Memory: LIRA_MAX instances (state + two 44,000-entry delay memories each, ~0.7 MB in all) are taken from the SDRAM heap once,
 * at boot, while the parameter table is built (the stock delay takes its lines from the same allocator). The pointer
 * is kept in backup SRAM at 0x38800bf0 and rewritten every boot. An instance stays with its pad while the pad plays;
 * when all are taken, a new LIRA pad takes the one silent longest (over ~50 ms), which starts afresh. CPU: about 1400 instructions per sample per playing instance
 * (Unicorn count), nothing while silent.
 */
#include "crash.h"
#include <stdint.h>
#include "lira.h"
#include "lira_ui.h"
#include "lira_chord.h"
#include "looper.h"
#include "t2m_bb.h"
#include "screenrec.h"

#pragma GCC optimize("O2", "no-tree-loop-distribute-patterns")

#define FN(addr) ((addr) | 1u)

typedef void *(*alloc_fn)(unsigned bytes);
typedef void (*register_list_fn)(void *table, int param, const char *label, const char *const *names, int count,
                                 const char *xml);
typedef void (*register_num_fn)(void *table, int param, int type, const char *label, int min, int max, const char *xml);
typedef void (*store_add_fn)(void *store, int param, int value);
typedef int (*setting_fn)(const void *store, unsigned param);
typedef int (*pages_fn)(uint8_t *app, uint8_t *cell, void *list, int page);
typedef uint8_t *(*pad_record_fn)(uint8_t *app, uint8_t *cell);
typedef void (*list_clear_fn)(void *list);
typedef void (*list_add_fn)(void *list, unsigned param, int value);
typedef int (*buf_chans_fn)(void *buf, float **left, float **right);
typedef int (*buf_int_fn)(void *buf);
typedef int (*render_fn)(const uint8_t *pad, void *voice, void *out, void *src);

#define fw_alloc         ((alloc_fn)FN(0x0804436c))          /* permanent SDRAM bump allocator (0xc0000000 up) */
#define fw_register_list ((register_list_fn)FN(0x0808c0d8))
#define fw_register_num  ((register_num_fn)FN(0x0808c12c))
#define fw_store_add     ((store_add_fn)FN(0x08093ef6))
#define fw_setting       ((setting_fn)FN(0x08093e9c))
#define fw_set           ((store_add_fn)FN(0x08093ecc))      /* settings-store setter (store, id, value) */
#define fw_pages         ((pages_fn)FN(0x08098d40))          /* a cell's settings page -> list */
#define fw_pad_record    ((pad_record_fn)FN(0x08098d0c))
#define fw_list_clear    ((list_clear_fn)FN(0x080a4fc2))
#define fw_list_add      ((list_add_fn)FN(0x080a5038))
#define fw_buf_chans     ((buf_chans_fn)FN(0x0804d944))
#define fw_buf_frames    ((buf_int_fn)FN(0x0804d8e8))
#define fw_render        ((render_fn)FN(0x08055bb8))         /* voice render: Level, ADSR, filter, mix out into src */

void bkp_enable(void);                                 /* od.c */
unsigned pad_param(const uint8_t *pad, unsigned param); /* filter.c: app setting of an engine pad */
const uint8_t *pad_store(const uint8_t *pad);          /* filter.c: the app's settings store of an engine pad */
float park_rate(const uint8_t *pad);                   /* filter.c: rate of the voice just read for this pad */

#define FS          48000.0f
#define LIRA_MAX    2
#define DLEN        LIRA_DL_LEN                        /* one PT2399's 44,000-entry memory per delay line */
#define CELL_PAD    3                                  /* store type of a full pad (59 ids) */
#define CELL_PAD2   0x4c                               /* the reduced pad store (37 ids) */
#define APP_PADS    (0x24020088u + 0x1840u)
#define P_MODE      0x8b                               /* pad mode: 0 = Sample */
#define P_LOOP      0x8e                               /* Loop Mode */
#define TYPE_INT    1
#define TYPE_PCT    8

#define DWT_CTRL   (*(volatile uint32_t *)0xe0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xe0001004u)
#define DEMCR      (*(volatile uint32_t *)0xe000edfcu)
#define DWT_LAR    (*(volatile uint32_t *)0xe0001fb0u)
#define HOLD_CYCLES  12000000u                         /* a sensor stays down this long after its voice was seen */
#define CLEAR_STEPS  8                                 /* blocks to clear a fresh instance's delay lines in */
#define C_FEEDBACK   18                                /* ctls[] index of Feedback, Dly Mix: held at 0 while clearing */
#define C_DELMIX     19
#define C_MODDEP 11                                    /* ctls[] indexes the page sets per pair instead */
#define C_SOURCE 12
#define C_TOUCH  24
#define C_PITCH  8                                     /* ... and these, which the page splits (two Holds, two Pitches, Dly Mod 1 / 2, Sharp per pair) */
#define C_SHARP  9
#define C_HOLD   10
#define C_DLYMOD 20
#define C_VIBRATO 13
#define IDLE_CYCLES  25000000u                         /* ~50 ms without a voice: the instance may go to another pad */

/* ---- the 25 controls ---- */
enum { K_PCT, K_LIST };
struct ctl {
    uint16_t id;
    uint8_t kind, n, lira[4];
    int16_t def;                                       /* stored value: 0..1000 for K_PCT, index for K_LIST */
    const char *label, *xml;
    const char *const *names;
    uint8_t names_n;
};
static const char *const source_names[9] = {"Self", "Off", "LFO", "Ext", "Pair1", "Pair2", "Pair3", "Pair4", "Out"};
static const char *const touch_names[3] = {"Slow", "Fast", "Ext"};
#define PCT(x) ((int16_t)((x) * 1000.0f / 127.0f + 0.5f))
#define P0 0x1db
static const struct ctl ctls[] = {
    {P0 + 0, K_PCT, 1, {LIRA_TUNE1}, PCT(63.5f), "Tune 1:", "liratune1", 0, 0},
    {P0 + 1, K_PCT, 1, {LIRA_TUNE2}, PCT(63.5f), "Tune 2:", "liratune2", 0, 0},
    {P0 + 2, K_PCT, 1, {LIRA_TUNE3}, PCT(63.5f), "Tune 3:", "liratune3", 0, 0},
    {P0 + 3, K_PCT, 1, {LIRA_TUNE4}, PCT(63.5f), "Tune 4:", "liratune4", 0, 0},
    {P0 + 4, K_PCT, 1, {LIRA_TUNE5}, PCT(63.5f), "Tune 5:", "liratune5", 0, 0},
    {P0 + 5, K_PCT, 1, {LIRA_TUNE6}, PCT(63.5f), "Tune 6:", "liratune6", 0, 0},
    {P0 + 6, K_PCT, 1, {LIRA_TUNE7}, PCT(63.5f), "Tune 7:", "liratune7", 0, 0},
    {P0 + 7, K_PCT, 1, {LIRA_TUNE8}, PCT(63.5f), "Tune 8:", "liratune8", 0, 0},
    {P0 + 8, K_PCT, 2, {LIRA_PITCH1234, LIRA_PITCH5678}, PCT(66), "Drone Pitch:", "lirapitch", 0, 0},
    {P0 + 9, K_PCT, 4, {LIRA_SHARP12, LIRA_SHARP34, LIRA_SHARP56, LIRA_SHARP78}, PCT(58), "Sharp:", "lirasharp", 0, 0},
    {P0 + 10, K_PCT, 2, {LIRA_HOLD1234, LIRA_HOLD5678}, PCT(0), "Hold:", "lirahold", 0, 0},
    {P0 + 11, K_PCT, 4, {LIRA_MOD12, LIRA_MOD34, LIRA_MOD56, LIRA_MOD78}, PCT(0), "FM Depth:", "liramod", 0, 0},
    {P0 + 12, K_LIST, 4, {LIRA_SOURCE12, LIRA_SOURCE34, LIRA_SOURCE56, LIRA_SOURCE78}, 0, "FM Source:", "lirasource",
     source_names, 9},
    {P0 + 13, K_PCT, 1, {LIRA_VIBRATO}, PCT(1), "Vibrato:", "liravibrato", 0, 0},
    {P0 + 14, K_PCT, 1, {LIRA_F_A}, PCT(42), "LFO A:", "liralfoa", 0, 0},
    {P0 + 15, K_PCT, 1, {LIRA_F_B}, PCT(64), "LFO B:", "liralfob", 0, 0},
    {P0 + 16, K_PCT, 1, {LIRA_TIME1}, PCT(94.5745f), "Time 1:", "liratime1", 0, 0},
    {P0 + 17, K_PCT, 1, {LIRA_TIME2}, PCT(56.7447f), "Time 2:", "liratime2", 0, 0},
    {P0 + 18, K_PCT, 1, {LIRA_FEEDBACK}, PCT(54.0426f), "Feedback:", "lirafeedback", 0, 0},
    {P0 + 19, K_PCT, 1, {LIRA_DEL_MIX}, PCT(67.5532f), "Dly Mix:", "liradelmix", 0, 0},
    {P0 + 20, K_PCT, 2, {LIRA_MOD1, LIRA_MOD2}, PCT(44.3f), "Dly Mod:", "liradelmod", 0, 0},
    {P0 + 21, K_PCT, 1, {LIRA_EXT}, PCT(0), "Ext In:", "liraext", 0, 0},
    {P0 + 22, K_PCT, 1, {LIRA_DRV}, PCT(86), "Drive:", "liradrive", 0, 0},
    {P0 + 23, K_PCT, 1, {LIRA_DST_MIX}, PCT(69), "Dist Mix:", "liradistmix", 0, 0},
    {P0 + 24, K_LIST, 4, {LIRA_FAST12, LIRA_FAST34, LIRA_FAST56, LIRA_FAST78}, 1, "Touch:", "liratouch", touch_names, 3},
};
#define NCTL ((int)(sizeof ctls / sizeof ctls[0]))
_Static_assert(P0 + NCTL - 1 <= 0x1f3, "parameter ids must stay below the table's 500 slots");

/* A pad has four pages (Main, Loop, LFO, Pad) and the screen shows eight entries of a page: LIRA takes the first three.
   Values >= 1000 are stock ids (+1000), the others index ctls[]. Left at their defaults: Tune 8, Dly Mod, Vibrato. */
static const int16_t page_a[] = {1004, 16, 17, 18, 19, 22, 23, 21};
static const int16_t page_b[] = {1000 + P_LOOP, 0, 1, 2, 3, 4, 5, 6};
static const int16_t page_c[] = {24, 9, 8, 10, 11, 12, 14, 15};

/* ---- instances, in SDRAM ---- */
struct slot {
    const uint8_t *pad;          /* engine pad object, 0 = free */
    const void *owner;           /* the voice (its filter object) that carries the sound */
    uint32_t owner_t;            /* cycle count when the owner last played */
    uint32_t seen[8];            /* cycle count when a voice last held each sensor */
    uint8_t valid[8], on[8];
    int16_t vals[NCTL];          /* last applied control values, -1 = apply */
    uint8_t ticks;
    uint8_t clearing;            /* 1..CLEAR_STEPS: delay lines still being cleared, a slice per block; 0 = done */
    lira_t l;
};
#define NPADS 20                                       /* 4 rows x 5 columns of pad stores */
struct pg {                      /* the LIRA page's own instance (Mixer screen page, no pad): see lira_page_run */
    struct slot s;
    int16_t row[NCTL];           /* its controls, as a pad's side[] row */
    int8_t tfrac[8];             /* a voice's tune between two units of its knob (hundredths of a unit: a unit is 0.1 % of the range, about 11 cents), so QUANT and STEP can land exactly on a note; not saved */
    int16_t mod[4], level;       /* FM depth per pair (0..1000), output level */
    int16_t tone[3];             /* MIX tab, SPACE panel: stereo pan spread, drift, send to the stock reverb (0..1000) */
    int16_t ex[18];              /* the plugin's split controls: Hold 1234 / 5678, Pitch 1234 / 5678, Dly Mod 1 / 2, Sharp per pair, then the eight voice levels */
    uint8_t touch[4], src[4];    /* Touch and FM Source per pair (list indexes) */
    uint8_t want[8], keyed[8];   /* sensors held on the page; sensors the engine has been told */
    uint8_t init, momentary, sel, ticks;
    uint8_t rec_src;             /* the pad recorder's Rec Input: 0 the stock choices, 1 DRONE (this synth alone), 2 LOOPER (the looper's tracks alone), 3 SAMPLR (alone) */
    uint8_t ext_src;             /* what Ext In listens to: 0 the audio input, 1 the Blackbox's mix (without this synth), 2 both */
    uint8_t chord_on, space, root, oct, range, just, wave, seed;   /* chord mode: tonal space, root 0..11, register 0..3, span 1..4 octaves, just tuning, waveform */
    int8_t notes[8];             /* the voices' MIDI notes in chord mode */
    int8_t fine[8];              /* ... and how far each lies above its note, in cents (-50..49; 0 = exactly the note) */
    uint8_t sync_on;             /* which of them were synced at the last tick */
    uint8_t sync[4];             /* tempo sync of LFO A, LFO B, delay 1, delay 2: 0 off, else an index into div_beats */
    uint8_t gmode, rp;           /* gesture recorder: 0 idle, 1 armed for the next bar line, 2 recording the first take, 3 looping, 4 armed to overdub at the loop start, 5 overdubbing; rp = replaying (events are not recorded again) */
    uint8_t glen_i, glayers;     /* take length (1 2 4 8 bars), layers in the loop (up to LAYERS_MAX) */
    uint8_t pend;                /* a STOP (16) or PLAY (17) of the loop waiting for the next bar line */
    uint8_t off;                 /* the engine switch: the synth does not run at all (no modulation, no tail, no delay lines) */
    uint8_t btn_on;              /* the eight round buttons are the voice plates (else they are the stock buttons) */
    uint16_t gn, gi;             /* events recorded, the next to play */
    double gridf;                /* the free-running grid, in frames, never wrapped */
    float gt, gtot, sph;         /* position in the take / loop and its length (frames), the free-running bar grid's phase */
    uint8_t free_enc;            /* the encoders move a chord voice freely (0.05 semitone) instead of a semitone a click */
    uint8_t lfo[4];              /* LFO shape (tri / square), combine (product / sum), link, delay modulation source (self / off / LFO) */
    int16_t kacc[4];             /* encoder counts not yet worth a step */
    uint16_t tap_id;             /* the last knob tapped, and when (the double tap resets a knob) */
    uint32_t tap_t;
    uint16_t last;               /* the control last touched or turned (ui id), 0xffff = none: its value is shown in the top bar */
    uint8_t dkind[8], didx[8];   /* per finger: what it is dragging (0 none, 1 plate, 2 FM slider, 3 dial) and which */
    int16_t dy0[8], dv0[8];      /* ... and where the drag began */
    uint32_t btn_t[8];           /* when each hardware button last toggled its voice (a press and its release can both arrive) */
    uint32_t tail;               /* samples left to keep running after the last sensor went up */
    uint32_t t_last, blk, shed_blk;   /* load governor: cycle count of the last block, block counter, when it last stepped */
    float ld, pk;                /* smoothed load of the audio task so far (permille), near misses lately */
    uint16_t dsp;                /* this synth's own share of a block (permille, smoothed) */
    uint32_t per;                /* the last sane block period in cycles */
    uint8_t shed;                /* 0 full, 1 one delay line, 2 no delay, 3 muted: steps taken when the audio task nears its deadline */
    uint16_t wn;                 /* the whole audio task, from cpu.c: its block count and load sum when last read, */
    uint32_t wsum;
    float wl, wpk;               /* ... its smoothed load (permille) and near misses lately */
    float mf0, mf1;              /* the mute is a fade (0 sounding .. 1 silent): where it was at the start of this block and where it is at the end */
    float dhold;                 /* this synth's share of the audio task (per mille) when it went out: the load with it back is the load now plus this */
    uint16_t sp_hold;            /* the in-block check: blocks it stays out after a spike (looper_drone_spike) */
    uint16_t sp_back, sp_quiet;  /* ... how long the next one keeps it out (8, doubled for each one soon after the last, up to ~1 s), blocks since the last */
    float sc0, sc1;              /* ... and its fade back (0 sounding .. 1 out), at the start / end of this block */
    float lastl, lastr;          /* the last frame this synth added (a cut dies away from it instead of stepping to 0) */
    uint8_t nv_hold;             /* voices sounding when it went out (dhold was their cost) */
    int16_t env[4];              /* ENV tab (ids 210..213): FAST attack, FAST release, slow attack, slow release (0..1000, see env_secs) */
    int16_t vel_amt;             /* ... VELOCITY: how much the velocity counts (214) */
    uint8_t vel_src, vel_to;     /* ... where it comes from (215: 0 STEADY = none, 1 TOUCH = where on the plate it was hit, 2 SLIDE = the finger's height while held, 3 MIDI = the note's velocity) and what it changes (vel_to: always 1, the level only; the SOUND / BOTH choices of n15 are gone, kept for the file format) */
    uint8_t vel[8];              /* each voice's touch height (0..255), live while held when SLIDE */
    uint8_t mvel[8], mflag[8];   /* the velocity of the last MIDI note on a plate (0..255) and that it is waiting to be used by the engine */
    uint8_t env_set;             /* the ENV values have been given their defaults (pools made before them start at 0) */
};
#define GEV_MAX 1024
#define LAYERS_MAX 8             /* gesture layers (the layer is kept in bits 11..13 of an event's id) */
struct gev {                     /* one recorded gesture: when (frames from the bar line), what (a control id, or 300 + voice for a plate, 400 + voice a chord pitch, 500 + stepped id, 600 + action; the layer in bits 11..13) and its value */
    uint32_t t;
    uint16_t id;
    int16_t val;
};
#define ML_MAX 24
struct mlearn {                  /* MIDI learn: a control (ui id) follows a controller number on a channel */
    uint8_t on, n;               /* learn mode, mappings in use */
    uint8_t stuck;               /* (not MIDI learn: the free-tune detent's memory, one bit a voice: it sits on a note and holds it) */
    uint8_t sreq, sstate, sok, scm, scg, sroot;   /* ... scm / scg: why bbmod.bin / bbgen.bin did not go out (0 ok, see put_file), sroot: one of them went to the card's root */
      /* SAVE TO PROJECT: requested by a page, state 0 idle / 1 waiting for the file task / 2 saved / 3 failed, the last save's result */
    uint16_t gl_t;               /* the general file's load: when it was last tried (looper_ticks, low 16 bits) and how often */
    uint8_t gl_n;
    uint16_t st_t;               /* when the state became 2 or 3 (low 16 bits of looper_ticks): shown for 2 s */
    uint32_t cjack, cqueue, craw, cusb;   /* messages seen: from the jack's ring, from the software queue, packets in the USB callback, messages taken from its ring (the MIDI panel's J / U / C) */
    uint32_t hi;                 /* per mapping: the controller was at 64 or over at its last message (a button presses on the way up) */
    uint8_t snote[8];
    uint8_t sretry;              /* disk errors a save or load got over by trying again (counter, for the tests)
    */
    uint8_t sdiv[4];             /* the division each tempo sync had when it was switched off (it comes back on at that one; 0 = 1/4) */
    int16_t raw[8];              /* the FREE encoder's catch: clicks still to absorb at a note (sign = direction) */            /* the note each voice's detent holds */
    uint8_t rwr, rrd;            /* controller changes from the USB interrupt, waiting for the audio task */
    uint16_t seq;                /* counts the values MIDI has set (the page redraws when it moves) */
    uint8_t rq[64][3];
    uint16_t target;             /* the control waiting for a controller to be moved (0xffff none) */
    struct { uint8_t cc, ch; uint16_t id; } m[ML_MAX];
};
struct pool {
    uint32_t magic;
    int16_t side[NPADS][NCTL];   /* the 25 controls of every pad position (stored value: 0..1000 or list index) */
    struct slot s[LIRA_MAX];
    struct pg pg;
    int16_t dl[LIRA_MAX][2][DLEN];
    int16_t pdl[2][DLEN];        /* the page instance's delay lines */
    float rec[3][2][1024];       /* what the recorder can take instead of the input: [DRONE, LOOPER (the tracks alone), SAMPLR][left, right], the last block */
    float scr[2][1024];          /* the bus as it was before the looper added its audio */
    struct gev ev[GEV_MAX];      /* the recorded gestures */
    struct screenrec sr;         /* the screen recorder (src/screenrec.c) */
    uint32_t fil[0xc0];          /* a FatFs FIL for bbmod.bin (0x300 bytes: FIL is about 0x250) */
    uint8_t blob[1280];          /* the settings file as written / read */
    struct mlearn ml;            /* MIDI learn (saved in the general file, bbgen.bin) */
    uint8_t gen_loaded;          /* the general file has been read this boot */
};
#define POOL       (*(struct pool *volatile *)0x38800bf0u)
#define POOL_CHECK (*(volatile uint32_t *)0x38800bf4u)
#define MAGIC 0x4c495241u        /* "LIRA" */

static struct pool *pool(void)
{
    struct pool *p = POOL;
    if (!p || POOL_CHECK != (MAGIC ^ (uint32_t)p) || p->magic != MAGIC)
        return 0;
    return p;
}

static void fr_boot(void);
static void env_defaults(struct pg *g);
static void gstep(struct pool *p, struct pg *g, int n);
static void apply_sync(struct pg *g, struct slot *s);
static void gdrop(struct pool *p, struct pg *g, int layer);
static void grel(struct pool *p, struct pg *g, int layer);
static void gclose(struct pool *p, struct pg *g, unsigned layer);
float looper_bpm(void);
int looper_grid_exact(float beats, float sph, int n);
float looper_beat_frames(void);
double looper_clock_now(void);
void looper_guard_want(int e, int share);
int looper_page_leader(void);
int looper_drone_spike(uint32_t own);     /* looper.c: no time for this synth in this block (spikes: what is used, its own cost, the engines after it that outrank it) */
int looper_soft_threshold(int e);          /* looper.c: the mark on the averaged load where engine e (2 = this synth) starts to give way: the engine that gives way first the lowest, the one whose page was opened last the highest */

static void grec(struct pg *g, int id, int val)
{
    struct pool *p = (struct pool *)((uint8_t *)g - __builtin_offsetof(struct pool, pg));
    if ((g->gmode != 2 && g->gmode != 5) || g->rp || g->gn >= GEV_MAX)
        return;
    uint32_t t = g->gt < 0.0f ? 0u : (uint32_t)g->gt;
    unsigned k = g->gn;
    while (k > 0 && p->ev[k - 1].t > t) {                 /* kept in time order: an overdub goes between the old events */
        p->ev[k] = p->ev[k - 1];
        k--;
    }
    p->ev[k].t = t;
    p->ev[k].id = (uint16_t)(id | (g->gmode == 5 ? g->glayers : 0) << 11);
    p->ev[k].val = (int16_t)val;
    g->gn++;
}

/* A store's value for id, or def when the store has no entry (pads made before 3.1.o: fw_setting would say 0, and
   all-zero settings put every oscillator far below hearing, which 3.1.o users heard as clicks). */
static int store_value(const uint8_t *store, unsigned id, int def)
{
    if (!store)
        return def;
    unsigned n = *(const uint16_t *)(store + 0xa);
    const uint8_t *e = *(const uint8_t *const *)(store + 4);
    for (unsigned i = 0; i < n; i++, e += 8)
        if (*(const uint16_t *)e == id)
            return *(const int32_t *)(e + 4);
    return def;
}

/* Which pad position (row * 5 + col) a settings store is, -1 if it is not one of the 20 pad stores. */
static int pad_index(const uint8_t *store)
{
    uint32_t d = (uint32_t)store - APP_PADS;
    if (d >= 4u * 0xf0u)
        return -1;
    uint32_t row = d / 0xf0u, rem = d - row * 0xf0u;
    if (rem % 0x30u)
        return -1;
    return (int)(row * 5u + rem / 0x30u);
}

/* The firmware's store getter (0x08093e9c): the value of id, 0 when absent. LIRA's ids on a pad store come from the pool. */
int lira_get_c(const uint8_t *store, unsigned id)
{
    if (id - P0 < (unsigned)NCTL) {
        struct pool *p = pool();
        int pi = pad_index(store);
        if (p && pi >= 0)
            return p->side[pi][id - P0];
    }
    return store_value(store, id, 0);
}

/* ... and the setter (0x08093ecc): changes an existing entry (nothing when absent). */
void lira_set_c(uint8_t *store, unsigned id, int value)
{
    if (id - P0 < (unsigned)NCTL) {
        struct pool *p = pool();
        int pi = pad_index(store);
        if (p && pi >= 0) {
            p->side[pi][id - P0] = (int16_t)value;
            return;
        }
    }
    unsigned n = *(const uint16_t *)(store + 0xa);
    uint8_t *e = *(uint8_t *const *)(store + 4);
    for (unsigned i = 0; i < n; i++, e += 8)
        if (*(const uint16_t *)e == id) {
            *(int32_t *)(e + 4) = value;
            return;
        }
}

/* Free SDRAM in KB (the allocator's top - floor), for the guard below and the page's readout. */
unsigned lira_free_kb(void)
{
    uint32_t top = *(volatile uint32_t *)0x24000088u, floor_ = *(volatile uint32_t *)0x2400008cu;
    return top > floor_ ? (top - floor_) >> 10 : 0;
}

/* Called from interp_register (filter.c) while the parameter table is built at boot: register the controls, take
   the instances' memory. */
void lira_register(void *table)
{
    for (int i = 0; i < NCTL; i++) {
        const struct ctl *c = &ctls[i];
        if (c->kind == K_LIST)
            fw_register_list(table, c->id, c->label, c->names, c->names_n, c->xml);
        else
            fw_register_num(table, c->id, TYPE_PCT, c->label, 0, 1000, c->xml);
    }
    /* the firmware's SDRAM allocator: free bytes = top - floor (0x24000088 - 0x2400008c). It aborts when they meet, and sample loading
       and recording take their buffers from what is left, so the synth takes its memory only if 1.5 MB would remain. */
    bkp_enable();
    fr_boot();
    struct pool *p = lira_free_kb() * 1024u > sizeof(struct pool) + 1536u * 1024u ? (struct pool *)fw_alloc(sizeof(struct pool)) : 0;
    if (!p) {
        POOL = 0;
        return;
    }
    for (int i = 0; i < LIRA_MAX; i++)
        p->s[i].pad = 0;
    for (int k = 0; k < NPADS; k++)
        for (int i = 0; i < NCTL; i++)
            p->side[k][i] = ctls[i].def;
    for (int i = 0; i < 1024; i++)                       /* the allocator's memory is not zeroed: the recorder reads these buffers before the first block fills them */
        p->rec[0][0][i] = p->rec[0][1][i] = p->rec[1][0][i] = p->rec[1][1][i] = p->rec[2][0][i] = p->rec[2][1][i] = p->scr[0][i] = p->scr[1][i] = 0.0f;
    p->ml.on = p->ml.n = p->ml.stuck = p->ml.rwr = p->ml.rrd = 0;
    p->ml.seq = 0;
    p->ml.hi = 0;
    p->ml.sreq = p->ml.sstate = p->ml.sok = 0;
    p->ml.gl_t = 0;
    p->ml.gl_n = 0;
    p->ml.cjack = p->ml.cqueue = p->ml.craw = p->ml.cusb = 0;
    p->gen_loaded = 0;
    screenrec_init(&p->sr);
    p->ml.target = 0xffff;
    struct pg *g = &p->pg;
    for (unsigned i = 0; i < sizeof *g; i++)             /* the allocator's memory is not zeroed: every field starts from 0 */
        ((volatile uint8_t *)g)[i] = 0;
    g->init = 0;
    g->momentary = 0;
    g->sel = 0;
    g->last = 0xffff;
    g->chord_on = 0;
    g->space = 0;
    g->root = 0;
    g->oct = 1;
    g->range = 3;
    g->just = 0;
    g->wave = 0;
    g->ext_src = 0;
    g->rec_src = 0;
    g->seed = 1;
    lira_voicing(0, 0, 48, 36, 1, g->notes);
    g->free_enc = 0;
    g->btn_on = 0;                                        /* (the page starts with the stock buttons: BTN is switched on by the player) */
    g->tail = 0;
    g->level = 700;
    env_defaults(g);
    g->tone[0] = 0;                                       /* (mono: the cheaper path until it is opened) */
    g->tone[1] = 400;
    g->tone[2] = 0;
    for (int i = 0; i < NCTL; i++)
        g->row[i] = ctls[i].def;
    g->row[C_FEEDBACK] = PCT(30);                         /* the page opens gentler than a pad: less feedback, less delay, less drive (a double tap still goes to LIRA-8's) */
    g->row[C_DELMIX] = PCT(35);
    g->row[22] = PCT(45);
    for (int k = 0; k < 2; k++) {
        g->ex[k] = ctls[C_HOLD].def;
        g->ex[2 + k] = ctls[C_PITCH].def;
        g->ex[4 + k] = ctls[C_DLYMOD].def;
    }
    for (int k = 0; k < 4; k++) {
        g->ex[6 + k] = ctls[C_SHARP].def;
        g->touch[k] = (uint8_t)ctls[C_TOUCH].def;
        g->src[k] = 0;
        g->mod[k] = 0;
    }
    for (int k = 0; k < 8; k++) {
        g->want[k] = g->keyed[k] = 0;
        g->btn_t[k] = 0;
        g->ex[10 + k] = 1000;
        g->tfrac[k] = 0;
    }
    g->lfo[0] = g->lfo[1] = g->lfo[2] = 0;
    g->lfo[3] = 2;
    for (int k = 0; k < 4; k++)
        g->kacc[k] = 0;
    g->tap_id = 0xffff;
    g->tap_t = 0;
    for (int k = 0; k < 8; k++) {
        g->dkind[k] = g->didx[k] = 0;
        g->dy0[k] = g->dv0[k] = 0;
    }
    p->magic = MAGIC;
    POOL = p;
    POOL_CHECK = MAGIC ^ (uint32_t)p;
}

extern const unsigned interp_lira;                      /* filter.c: the "LIRA" entry of the Fidelity list */

/* Replaces the six calls of the settings page builder: a LIRA pad's pages 2, 3 and 4 (index 1..3) list its controls. */
int lira_pages(uint8_t *app, uint8_t *cell, void *list, int page)
{
    int r = fw_pages(app, cell, list, page);
    if (page < 0 || page > 2 || !cell)
        return r;
    unsigned id = *(const uint16_t *)(cell + 4);
    if (id == 0x40 || id == 0x41 || id == 0x42 || ((id >> 8) & 0x1f) != 0)
        return r;
    uint8_t *rec = fw_pad_record(app, cell);
    if (!rec)
        return r;
    int (*cell_type)(void *) = **(int (***)(void *))rec;    /* vtable slot 0, as the page builder asks it */
    int t = cell_type(rec);
    if (t != CELL_PAD && t != CELL_PAD2)
        return r;
    if (fw_setting(rec, P_MODE) != 0 || (unsigned)fw_setting(rec, 0xf1) != interp_lira)
        return r;
    const int16_t *order = page == 0 ? page_a : page == 1 ? page_b : page_c;
    int n = 8;
    fw_list_clear(list);
    for (int i = 0; i < n; i++) {
        unsigned pid = order[i] >= 1000 ? (unsigned)order[i] - 1000 : ctls[order[i]].id;
        fw_list_add(list, pid, fw_setting(rec, pid));
    }
    return r;
}

/* ---- audio task ---- */
static void apply_row(const int16_t *row, struct slot *s, int force, int page)
{
    int chord = page == 2;                                 /* page 2: the page's instance in chord mode (the voices' tune comes from the chord) */
    page = page != 0;
    for (int i = 0; i < NCTL; i++) {
        const struct ctl *c = &ctls[i];
        if (chord && i < 8)
            continue;
        if (s->clearing && (i == C_FEEDBACK || i == C_DELMIX))
            continue;
        if (page && (i == C_MODDEP || i == C_SOURCE || i == C_TOUCH || i == C_PITCH || i == C_SHARP || i == C_HOLD || i == C_DLYMOD))
            continue;
        int v = row ? row[i] : c->def;
        if (!force && v == s->vals[i])
            continue;
        s->vals[i] = (int16_t)v;
        float x = c->kind == K_PCT ? (float)v * (127.0f / 1000.0f) : (float)v;
        for (int k = 0; k < c->n; k++)
            lira_param(&s->l, c->lira[k], x);
    }
}

static void apply(struct pool *p, struct slot *s, int force)
{
    int pi = pad_index(pad_store(s->pad));
    apply_row(p && pi >= 0 ? p->side[pi] : 0, s, force, 0);
}

/* The pad's instance; else a free one; else the one idle longest (over IDLE_CYCLES), which starts afresh. */
static struct slot *claim(struct pool *p, const uint8_t *pad, uint32_t now)
{
    struct slot *fr = 0;
    uint32_t idle = IDLE_CYCLES;
    for (int i = 0; i < LIRA_MAX; i++) {
        struct slot *s = &p->s[i];
        if (s->pad == pad)
            return s;
        if (!s->pad) {
            if (!fr || fr->pad)
                fr = s;
        } else if ((!fr || fr->pad) && now - s->owner_t > idle) {
            idle = now - s->owner_t;
            fr = s;
        }
    }
    if (!fr)
        return 0;
    int idx = (int)(fr - p->s);
    /* no 576 KB clear inside one audio block: the lines are cleared a slice per block (lira_pad_voice), with Feedback
       and Dly Mix held at 0 until then, so nothing of the previous pad's tail comes back */
    lira_reset(&fr->l, FS, p->dl[idx][0], p->dl[idx][1], DLEN, 0x9e3779b9u ^ (uint32_t)pad);
    fr->clearing = 1;
    for (int k = 0; k < 8; k++)
        fr->valid[k] = fr->on[k] = 0;
    fr->pad = pad;
    fr->owner = 0;
    fr->owner_t = now;
    fr->ticks = 0;
    apply(p, fr, 1);
    lira_param(&fr->l, LIRA_FEEDBACK, 0.0f);
    lira_param(&fr->l, LIRA_DEL_MIX, 0.0f);
    lira_settle(&fr->l);
    return fr;
}

static float log2_(float x)
{
    union { float f; uint32_t u; } v;
    v.f = x;
    float e = (float)((int)((v.u >> 23) & 255) - 127);
    v.u = (v.u & 0x7fffffu) | 0x3f800000u;
    float m = v.f;
    return e + (-1.7417939f + (2.8212026f + (-1.4699568f + (0.44717955f - 0.056570851f * m) * m) * m) * m);
}

static unsigned sensors(const uint8_t *pad)
{
    float rate = park_rate(pad);
    if (rate < 0.0f)
        rate = -rate;
    if (!(rate > 1e-6f))
        return 0xff;
    float st = 12.0f * log2_(rate);
    int semi = (int)(st + (st >= 0.0f ? 0.5f : -0.5f));
    int k = ((semi % 12) + 12) % 12;
    return k >= 1 && k <= 8 ? 1u << (k - 1) : 0xffu;
}

static void clear(void *buf)
{
    float *ch[2] = {0, 0};
    int n = fw_buf_frames(buf);
    fw_buf_chans(buf, &ch[0], &ch[1]);
    for (int c = 0; c < 2; c++)
        if (ch[c])
            for (int i = 0; i < n; i++)
                ch[c][i] = 0.0f;
}

int lira_is_on(const uint8_t *pad)
{
    return pad && pad_param(pad, P_MODE) == 0 && pad_param(pad, 0xf1) == interp_lira;
}

static void lira_pad_voice(const void *voice, void *buf, const uint8_t *pad);

/* Replaces the tail calls of the voice render (b.w @0x080572ba, 0x0805825e): out holds the voice's sample audio,
   about to get Level, ADSR, filter and be mixed into src. For a LIRA pad, LIRA's audio goes in instead. */
int lira_render(const uint8_t *pad, void *voice, void *out, void *src)
{
    if (lira_is_on(pad)) {
        int n = fw_buf_frames(src), cap = *(const int32_t *)out;
        if (n > cap)
            n = cap;
        if (n > 0 && *(const int32_t *)((const uint8_t *)out + 4) < n)
            *(int32_t *)((uint8_t *)out + 4) = n;           /* as the render's own setlen does next */
        lira_pad_voice(voice, out, pad);
    }
    return fw_render(pad, voice, out, src);
}

/* The mute is a fade, never a cut: at step 3 the synth goes on running (as at step 2, so the load comes down at once) while its output fades
   out over ~0.5 s, and it stops only when it is silent; coming back (the step goes down) it fades in over ~0.3 s. A block's gain is a ramp from
   where the fade was at its start to where it is at its end (mf0, mf1; once a block, in fade_step). */
static void fade_step(struct pg *g, int n)
{
    g->mf0 = g->mf1;
    float step = (float)n / (2.5f * FS), back = (float)n / (2.5f * FS);
    if (g->shed >= 3)
        g->mf1 = g->mf1 + step > 1.0f ? 1.0f : g->mf1 + step;
    else
        g->mf1 = g->mf1 - back < 0.0f ? 0.0f : g->mf1 - back;
}

static void mute_ramp_part(const struct pg *g, float *x, int m, int i0, int n)   /* frames i0.. of the block's n */
{
    if (g->mf0 <= 0.0f && g->mf1 <= 0.0f)
        return;
    float a = 1.0f - g->mf0, b = 1.0f - g->mf1, d = (b - a) / (float)n;
    for (int i = 0; i < m; i++)
        x[i] *= a + d * (float)(i0 + i + 1);
}

static void mute_ramp(const struct pg *g, float *x, int n)
{
    mute_ramp_part(g, x, n, 0, n);
}

/* For every voice of a LIRA pad: voice = the engine voice. */
static void lira_pad_voice(const void *voice, void *buf, const uint8_t *pad)
{
    struct pool *p = pool();
    if (!p) {
        clear(buf);
        return;
    }
    if (!(DWT_CTRL & 1u)) {
        DEMCR |= 1u << 24;
        DWT_LAR = 0xc5acce55u;
        DWT_CTRL |= 1u;
    }
    uint32_t now = DWT_CYCCNT;
    struct slot *s = claim(p, pad, now);
    if (!s) {
        clear(buf);                                  /* every instance is busy: this pad stays silent */
        return;
    }
    if (p->pg.mf0 >= 1.0f && p->pg.mf1 >= 1.0f) {   /* the audio task is out of time, and this synth has faded out */
        clear(buf);
        return;
    }
    s->l.shed = p->pg.shed >= 3 ? 2 : p->pg.shed;    /* (while it fades out it runs as at step 2) */
    unsigned mask = sensors(pad);
    for (int k = 0; k < 8; k++)
        if (mask & (1u << k)) {
            s->seen[k] = now;
            s->valid[k] = 1;
        }
    if (s->owner && s->owner != voice && now - s->owner_t < HOLD_CYCLES) {
        clear(buf);
        return;
    }
    s->owner = voice;
    s->owner_t = now;
    for (int k = 0; k < 8; k++) {
        int on = s->valid[k] && now - s->seen[k] < HOLD_CYCLES;
        if (!on)
            s->valid[k] = 0;
        if (on != s->on[k]) {
            s->on[k] = (uint8_t)on;
            lira_key(&s->l, k, on);
        }
    }
    if (s->clearing) {
        int idx = (int)(s - p->s), a = (s->clearing - 1) * (DLEN / CLEAR_STEPS);
        int b = s->clearing == CLEAR_STEPS ? DLEN : a + DLEN / CLEAR_STEPS;
        for (int ln = 0; ln < 2; ln++)
            for (int i = a; i < b; i++)
                p->dl[idx][ln][i] = 0;
        if (++s->clearing > CLEAR_STEPS) {
            s->clearing = 0;
            s->vals[C_FEEDBACK] = s->vals[C_DELMIX] = -1;     /* apply them now: they fade in over 23 ms */
            apply(p, s, 0);
        }
    }
    if ((s->ticks++ & 3) == 0)
        apply(p, s, 0);
    float *ch[2] = {0, 0};
    int n = fw_buf_frames(buf);
    fw_buf_chans(buf, &ch[0], &ch[1]);
    if (!ch[0] || n <= 0)
        return;
    uint32_t eng = *(volatile uint32_t *)0x38800bf8u;     /* audio engine object, captured by lira_in_capture */
    s->l.ext_n = 0;
    if (eng >= 0x20000000u && eng < 0xe0000000u && !(eng & 3u)) {
        const float *el = *(const float *const *)(eng + 0x8fb0), *er = *(const float *const *)(eng + 0x8fb4);
        int en = (int)*(volatile uint32_t *)0x38800bfcu;
        if (el && er && ((uint32_t)el & 3u) == 0 && ((uint32_t)er & 3u) == 0 && en > 0 && en <= 1024) {
            s->l.ext_l = el;
            s->l.ext_r = er;
            s->l.ext_n = en < n ? en : n;
        }
    }
    lira_process(&s->l, ch[0], n);
    mute_ramp(&p->pg, ch[0], n);
    if (ch[1])
        for (int i = 0; i < n; i++)
            ch[1][i] = ch[0][i];
}

/* "LIRA" as a sixth pad-mode choice (the stock list has Sample, Clip, Slicer, Granular, New Rec). Behind it the pad is
   a Sample pad with Fidelity LIRA and Loop Mode on, which is what the rest of this file keys on. */
static const char *const mode_names[6] = {"Sample", "Clip", "Slicer", "Granular", "New Rec", "ELIRA-8"};

void mode_register(void *table, int param, const char *label, const char *const *names, int count, const char *xml)
{
    (void)names;
    (void)count;
    fw_register_list(table, param, label, mode_names, 5, xml);   /* (the sixth, DRONE-8 as a pad mode, is not offered: the DRONE-8 page is the synth) */
}

/* Replaces the setter call that copies a chosen pad-mode value (0x8c) into the pad's mode (0x8b). */
void lira_mode_set(void *store, unsigned id, int value)
{
    if (value == 5) {
        fw_set(store, P_MODE, 0);
        fw_set(store, 0xf1, (int)interp_lira);
        fw_set(store, P_LOOP, 1);
        return;
    }
    if (value == 0 && (unsigned)fw_setting(store, 0xf1) == interp_lira)
        fw_set(store, 0xf1, 0);                              /* back to Sample: Fidelity Normal */
    fw_set(store, id, value);
}

/* ---- the LIRA page: one more instance, run by the looper's output stage (looper_stage), so it needs no pad or sample.
   The page's UI (looper_page.c, lira_ui.inc) reads and writes it through these. Controls: 0..NCTL-1 are ctls[] (the
   per-pair FM Depth, FM Source and Touch are 100+pair, 104+pair, 108+pair), 120 = level. */
static int tune_hund(const struct pg *g, int v);
static void tune_to(struct pg *g, int v, float midi);

/* ---- the ENV tab: knob (0..1000) -> time. FAST attack 2 ms .. 300 ms (default 3 ms, a snap), slow attack 50 ms .. 3 s (0.6 s), the releases a
   factor 0.2 .. 5 on each voice's own time (1 = as built: FAST ~0.15 s, slow ~3.3 s to 1/e). */
static float exp2_(float x)
{
    int i = (int)x - (x < 0.0f);
    float f = x - (float)i, p = 1.0f + f * (0.6565f + f * 0.3435f);
    union { float f; uint32_t u; } v = {p};
    v.u += (uint32_t)i << 23;
    return v.f;
}
static const float env_lo[4] = {0.002f, 0.2f, 0.05f, 0.2f}, env_oct[4] = {7.2288f, 4.6439f, 5.9069f, 4.6439f};   /* (log2 of the range) */
static const int16_t env_def[4] = {81, 500, 607, 500};
static float env_val(const struct pg *g, int i)
{
    return env_lo[i] * exp2_(env_oct[i] * (float)g->env[i] * 0.001f);
}

static void env_defaults(struct pg *g)
{
    for (int i = 0; i < 4; i++)
        g->env[i] = env_def[i];
    g->vel_amt = 700;
    g->vel_src = 0;
    g->vel_to = 1;
    for (int k = 0; k < 8; k++)
        g->vel[k] = 255;
    g->env_set = 1;
}

static char *put_u(char *p, unsigned v)
{
    char d[6];
    int n = 0;
    do
        d[n++] = (char)('0' + v % 10u);
    while ((v /= 10u) && n < 6);
    while (n)
        *p++ = d[--n];
    return p;
}

/* An ENV control's value as shown: "3MS", "0.60S", "2.4S", "X1.0" (b >= 8 bytes); 0 if c is not one. */
int lira_ui_env_text(int c, char *b)
{
    struct pool *p = pool();
    if (!p || c < 210 || c > 213)
        return 0;
    float v = env_val(&p->pg, c - 210);
    char *q = b;
    if (c == 211 || c == 213) {
        *q++ = 'X';
        unsigned t = (unsigned)(v * 10.0f + 0.5f);
        q = put_u(q, t / 10u);
        *q++ = '.';
        *q++ = (char)('0' + t % 10u);
    } else if (v < 0.1f) {
        q = put_u(q, (unsigned)(v * 1000.0f + 0.5f));
        *q++ = 'M';
        *q++ = 'S';
    } else if (v < 1.0f) {                               /* 0.10S .. 0.99S */
        unsigned t = (unsigned)(v * 100.0f + 0.5f);
        q = put_u(q, t / 100u);
        *q++ = '.';
        *q++ = (char)('0' + t / 10u % 10u);
        *q++ = (char)('0' + t % 10u);
        *q++ = 'S';
    } else {
        unsigned t = (unsigned)(v * 10.0f + 0.5f);
        q = put_u(q, t / 10u);
        *q++ = '.';
        *q++ = (char)('0' + t % 10u);
        *q++ = 'S';
    }
    *q = 0;
    return 1;
}

/* A plate touched at a height (0 its bottom .. 1000 its top): the voice's velocity when the source is TAP. */
/* The velocity a voice plays at (1 = full): STEADY 1; TOUCH / SLIDE the touch height; MIDI the note's velocity (once, at its note on: `consume`), a touch plays full. Then the amount. */
static float vel_x(struct pg *g, int k, int consume)
{
    float v = 1.0f;
    if (g->vel_src == 1 || g->vel_src == 2) {
        v = (float)g->vel[k] * (1.0f / 255.0f);
    } else if (g->vel_src == 3 && g->mflag[k]) {
        v = (float)g->mvel[k] * (1.0f / 255.0f);
        if (consume)
            g->mflag[k] = 0;
    }
    return 1.0f - (float)g->vel_amt * 0.001f * (1.0f - v);
}

/* the effect now (0..1000) a plate would play at, for the page's tests and hints */
int lira_ui_vel_eff(int k)
{
    struct pool *p = pool();
    return p && k >= 0 && k < 8 ? (int)(vel_x(&p->pg, k, 0) * 1000.0f + 0.5f) : 0;
}

void lira_ui_midivel(int k, int v127)                    /* a MIDI note on a plate: its velocity (1..127), for SOURCE = MIDI */
{
    struct pool *p = pool();
    if (p && k >= 0 && k < 8) {
        p->pg.mvel[k] = (uint8_t)(v127 * 255 / 127);
        p->pg.mflag[k] = 1;
    }
}

void lira_ui_tapvel(int k, int v)
{
    struct pool *p = pool();
    if (p && k >= 0 && k < 8)
        p->pg.vel[k] = (uint8_t)((v < 0 ? 0 : v > 1000 ? 1000 : v) * 255 / 1000);
}

int lira_ui_vel(int k)                                   /* a voice's last velocity (0..255: the touch height or the MIDI note's velocity) */
{
    struct pool *p = pool();
    return p && k >= 0 && k < 8 ? p->pg.vel[k] : 0;
}

int lira_ui_get(int c)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    struct pg *g = &p->pg;
    if (c >= 0 && c < 8 && g->chord_on)                  /* chord mode: the knob shows where the note lies in the voice's range */
        return (int)(lira_tune_for_midi(c, (float)g->notes[c] + (float)g->fine[c] * 0.01f) * (1000.0f / 127.0f) + 0.5f);
    if (c >= 0 && c < NCTL)
        return g->row[c];
    if (c >= 100 && c < 104)
        return g->touch[c - 100];
    if (c >= 104 && c < 108)
        return g->src[c - 104];
    if (c >= 108 && c < 112)
        return g->mod[c - 108];
    if (c >= 121 && c < 127)
        return g->ex[c - 121];
    if (c >= 130 && c < 134)
        return g->ex[6 + c - 130];
    if (c >= 170 && c < 178)
        return g->ex[10 + c - 170];
    if (c >= 180 && c < 183)
        return g->tone[c - 180];
    if (c >= 210 && c < 214)
        return g->env[c - 210];
    if (c == 214)
        return g->vel_amt;
    if (c == 215)
        return g->vel_src;
    if (c == 216)
        return 1;                                             /* (the EFFECT choice is gone: velocity is the volume) */
    return c == 120 ? g->level : 0;
}

void lira_ui_set(int c, int v)
{
    struct pool *p = pool();
    if (!p)
        return;
    struct pg *g = &p->pg;
    if (c >= 0 && c < 8 && g->chord_on)
        return;
    if (c >= 0 && c < 8 && g->tfrac[c]) {
        g->tfrac[c] = 0;
        g->s.vals[c] = -1;
    }
    if (c >= 0 && c < NCTL)
        g->row[c] = (int16_t)(v < 0 ? 0 : v > (ctls[c].kind == K_LIST ? ctls[c].names_n - 1 : 1000) ? (ctls[c].kind == K_LIST ? ctls[c].names_n - 1 : 1000) : v);
    else if (c >= 100 && c < 104)
        g->touch[c - 100] = (uint8_t)(v < 0 ? 0 : v > 2 ? 2 : v);
    else if (c >= 104 && c < 108)
        g->src[c - 104] = (uint8_t)(v < 0 ? 0 : v > 8 ? 8 : v);
    else if (c >= 108 && c < 112)
        g->mod[c - 108] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c == 120)
        g->level = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c >= 121 && c < 127)
        g->ex[c - 121] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c >= 130 && c < 134)
        g->ex[6 + c - 130] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c >= 170 && c < 178)
        g->ex[10 + c - 170] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c >= 180 && c < 183)
        g->tone[c - 180] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c >= 210 && c < 214)
        g->env[c - 210] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c == 214)
        g->vel_amt = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    else if (c == 215)
        g->vel_src = (uint8_t)(v < 0 ? 0 : v > 3 ? 3 : v);
    grec(g, c, lira_ui_get(c));
}

/* what a double tap puts a control back to (0..1000, or the list index) */
int lira_ui_default(int c)
{
    if (c >= 0 && c < NCTL)
        return ctls[c].def;
    if (c >= 100 && c < 104)
        return ctls[C_TOUCH].def;
    if (c >= 104 && c < 112)
        return 0;
    if (c == 120)
        return 700;
    if (c == 121 || c == 122)
        return ctls[C_HOLD].def;
    if (c == 123 || c == 124)
        return ctls[C_PITCH].def;
    if (c == 125 || c == 126)
        return ctls[C_DLYMOD].def;
    if (c >= 130 && c < 134)
        return ctls[C_SHARP].def;
    if (c >= 170 && c < 178)
        return 1000;
    if (c >= 180 && c < 183)
        return c == 180 ? 0 : c == 181 ? 400 : 0;
    if (c >= 210 && c < 214)
        return env_def[c - 210];
    if (c == 214)
        return 700;
    return 0;
}

/* a second tap on the same control within `window` ticks of the first */
int lira_ui_tap(int id, uint32_t now, uint32_t window)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    struct pg *g = &p->pg;
    int dbl = g->tap_id == (uint16_t)id && now - g->tap_t <= window;
    g->tap_id = dbl ? 0xffff : (uint16_t)id;
    g->tap_t = now;
    return dbl;
}

/* encoder counts into steps of `thr` counts (the rest is kept for the next message) */
int lira_ui_accum(int knob, int counts, int thr)
{
    struct pool *p = pool();
    if (!p || knob < 0 || knob > 3)
        return 0;
    int a = p->pg.kacc[knob] + counts, steps = a / thr;
    p->pg.kacc[knob] = (int16_t)(a - steps * thr);
    return steps;
}

int lira_ui_key_get(int k)
{
    struct pool *p = pool();
    return p && k >= 0 && k < 8 ? p->pg.want[k] : 0;
}

void lira_ui_key(int k, int on)
{
    struct pool *p = pool();
    if (p && k >= 0 && k < 8) {
        p->pg.want[k] = (uint8_t)(on != 0);
        grec(&p->pg, 300 + k, on != 0);
    }
}

int lira_ui_momentary(int toggle)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    if (toggle)
        p->pg.momentary ^= 1;
    return p->pg.momentary;
}

int lira_ui_sel(int set)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    if (set >= 0)
        p->pg.sel = (uint8_t)set;
    return p->pg.sel;
}

/* Signature of what the page shows that the engine changes by itself: the sensors' state (for the repaint test). */
/* ---- MIDI learn. The stock firmware's incoming-message poll (0x0804495e, three call sites in the render, the audio task) is replaced by lira_midi_get,
 * which calls it and then looks at the message: a controller change (0xBn cc value). In learn mode with a control waiting (the page's LEARN button, then a
 * tap on a knob or a turn of an encoder), the first controller moved is bound to it; otherwise a bound controller sets its control (0..127 -> 0..1000). The
 * message goes on to the stock firmware either way. The bindings are kept in the pool (lost at power-off). */

typedef int (*midi_get_fn)(void *mgr, uint8_t *out, uint8_t *flag);
#define stock_midi_get ((midi_get_fn)0x0804495fu)

static void ml_unbind(struct mlearn *m, int id)
{
    m->hi = 0;
    for (int i = 0; i < m->n; i++)
        if (m->m[i].id == id) {
            m->m[i] = m->m[--m->n];
            i--;
        }
}

void lira_ui_pitch_set(int v, int h);
int lira_btn_press(int id, int down);                    /* src/lira_ui.inc (looper_page.c): a button pressed by MIDI */
int lira_step_max(int id);

/* A controller's value onto a control: through the path a touch takes. A voice's pitch knob (ids 0..7) is the special one: outside chord mode it is the knob with
 * its note detent; in chord mode the knob is the voice's note (lira_ui_set does nothing there), so the controller sweeps the range (A1..A6 in STEP,
 * the oscillator's whole range in FREE; whole notes in STEP). */
static void ml_apply(struct pool *p, int id, unsigned val)
{
    if (id >= 0 && id < 8 && p->pg.chord_on) {
        float lo, hi;
        lira_tune_range(id, &lo, &hi);
        if (!p->pg.free_enc) {
            lo = 33.f;
            hi = 93.f;
        } else if (hi > 127.f) {
            hi = 127.f;
        }
        int h = (int)(lo * 100.f + (hi - lo) * 100.f * (float)val * (1.f / 127.f) + .5f);
        if (!p->pg.free_enc)
            h = (h + 50) / 100 * 100;
        lira_ui_pitch_set(id, h);
    } else if (lira_ui_syncdiv(id)) {
        lira_ui_syncpos(id, (int)((val * 1000u + 63u) / 127u));   /* a synced knob: the controller picks the division */
    } else {
        lira_ui_set(id, (int)((val * 1000u + 63u) / 127u));
        if (id >= 0 && id < 8)
            lira_ui_tune_detent(id);                      /* (a touch drag does the same) */
    }
    p->ml.seq++;
}

static int ml_is_button(int id)
{
    return (id >= 100 && id < 108) || (id >= 144 && id < 154) || (id >= 160 && id < 164) || (id >= 190 && id < 197) || id == 215 || id >= 300;
}

#define ML_NOTE 0x10u                                      /* in a mapping's ch byte: the mapping is a note (else a controller); bits 0..3 the channel */

/* One incoming message: a controller change (0xBn cc value) or a note (0x9n / 0x8n note velocity). In learn mode with a control waiting, the first controller
 * moved is bound to it; a button also takes a note (note on = press, note off = release). Otherwise a bound message acts on its control. */
void lira_midi_msg(unsigned st, unsigned cc, unsigned val)
{
    unsigned ty = st & 0xf0u;
    struct pool *p = pool();
    if (!p || cc > 127u || (ty != 0xb0u && ty != 0x90u && ty != 0x80u))
        return;
    struct mlearn *m = &p->ml;
    unsigned ch = st & 15u, note = ty != 0xb0u, kind = note ? ML_NOTE : 0u;
    if (ty == 0xb0u && (cc == 123u || cc == 120u)) {      /* all notes off / all sound off (any channel): every plate lets go, held, latched or MIDI */
        for (int v = 0; v < 8; v++)
            lira_ui_key(v, 0);
        m->seq++;
        return;
    }
    if (m->on) {
        int id = m->target;
        if (id != 0xffff && (!note || (ty == 0x90u && val > 0u && ml_is_button(id)))) {      /* (a note only for a button; note off never binds) */
            ml_unbind(m, id);
            m->hi = 0;
            for (int i = 0; i < m->n; i++)               /* a message drives one control */
                if (m->m[i].cc == cc && m->m[i].ch == (ch | kind)) {
                    m->m[i] = m->m[--m->n];
                    break;
                }
            if (m->n < ML_MAX) {
                m->m[m->n].cc = (uint8_t)cc;
                m->m[m->n].ch = (uint8_t)(ch | kind);
                m->m[m->n].id = (uint16_t)id;
                m->n++;
            }
            m->target = 0xffff;                           /* learned: the next control can be chosen */
        }
        return;
    }
    int off = note && (ty == 0x80u || val == 0u);
    for (int pass = 0; pass < 1 + off; pass++)             /* (pass 1, for a note off only: the same note on any channel: an off that came on another channel than its on still lets go) */
    for (int i = 0; i < m->n; i++) {
        if (m->m[i].cc != cc || (pass ? (m->m[i].ch & ~15u) != kind : m->m[i].ch != (ch | kind)))
            continue;
        int id = m->m[i].id;
        if (note) {                                       /* a note on a button: on = press, off = release (only a plate in HOLD uses the release) */
            if (ml_is_button(id)) {
                if (ty == 0x90u && val > 0u && id >= 300 && id < 308)
                    lira_ui_midivel(id - 300, (int)val);                         /* the note's velocity: VELOCITY SOURCE = MIDI uses it (a touch plays full then) */
                lira_btn_press(id, ty == 0x90u && val > 0u);              /* (a plate in LATCH toggles on the note on and ignores the off; in HOLD it follows the key) */
                m->seq++;
            }
        } else if (ml_is_button(id)) {
            int hi = val >= 64u, was = m->hi >> i & 1u;           /* a button: it presses on the way up through 64 (a plate in HOLD also lets go on the way down) */
            m->hi = (m->hi & ~(1u << i)) | (uint32_t)hi << i;
            if (hi != was && (hi || (id >= 300 && id < 308)))
                lira_btn_press(id, hi);
            m->seq++;
        } else if (id >= 140 && id < 144) {                       /* a stepped knob (SPACE, KEY, OCT, SPAN): the controller's range over its steps */
            int mx = lira_step_max(id);
            lira_ui_chord_set(id, (int)((val * (unsigned)mx + 63u) / 127u));
            m->seq++;
        } else {
            ml_apply(p, id, val);
        }
        return;
    }
}

#define LIRA_USB_ON lira_usb_hook
const volatile uint8_t lira_usb_hook = 1;                  /* 1: the USB host receive callback is looked at (a switch: 0 leaves it to the stock firmware alone) */

static inline int bkp_ok(void)                             /* the pool pointer is in the backup SRAM: only once its clock and write access are on (an interrupt can come before that) */
{
    return (*(volatile uint32_t *)0x580244e0u & (1u << 28)) && (*(volatile uint32_t *)0x58024800u & (1u << 8));
}

typedef void (*usb_rx_fn)(void *mgr, const uint8_t *buf, uint32_t len, uint32_t z);
#define stock_usb_rx ((usb_rx_fn)0x080446dbu)

/* The stock USB host MIDI class driver (the class code at 0x08046630: FindInterface 1 / 3, then receive transfers of 512 bytes) hands every received buffer
 * to the callback at 0x08044f1c, which copies it into the stock slot ring with 0x080446da (the render turns the slots into messages in the software queue,
 * where the poll finds them). This hook (patches/lira.py, the call at 0x08044f2c) runs first, in interrupt context: it counts the packets, puts controller
 * changes and notes into a small ring for the audio task, and calls the stock copy unchanged. Nothing happens when no device is attached (no buffers come). */
void lira_usb_rx(void *mgr, const uint8_t *buf, uint32_t len, uint32_t z)
{
    struct pool *p = LIRA_USB_ON && bkp_ok() ? pool() : 0;
    if (p) {
        for (uint32_t i = 0; i + 4 <= len && (buf[i] & 0x0fu); i += 4) {
            unsigned cin = buf[i] & 0x0fu;
            p->ml.craw++;
            if (cin != 0x8u && cin != 0x9u && cin != 0xbu)
                continue;
            uint8_t w = p->ml.rwr, n = (uint8_t)((w + 1u) & 63u);
            unsigned used = (unsigned)(w - p->ml.rrd) & 63u;
            if (n == p->ml.rrd || (used >= 48u && cin == 0xbu && buf[i + 2] != 123u && buf[i + 2] != 120u))
                continue;                                     /* (full: dropped; nearly full: only controller changes go, never a note off / on or all-notes-off) */
            p->ml.rq[w][0] = buf[i + 1];
            p->ml.rq[w][1] = buf[i + 2];
            p->ml.rq[w][2] = buf[i + 3];
            __asm volatile("dmb" ::: "memory");
            p->ml.rwr = n;
        }
    }
    stock_usb_rx(mgr, buf, len, z);
}

int lira_midi_get(void *mgr, uint8_t *out, uint8_t *flag)
{
    struct pool *q = pool();
    while (q && q->ml.rrd != q->ml.rwr) {                    /* what the USB callback left */
        uint8_t r0 = q->ml.rrd;
        q->ml.cusb++;
        lira_midi_msg(q->ml.rq[r0][0], q->ml.rq[r0][1], q->ml.rq[r0][2]);
        q->ml.rrd = (uint8_t)((r0 + 1u) & 63u);
    }
    int r = stock_midi_get(mgr, out, flag);
    if (r && q) {
        if (*flag == 0) {                                    /* the jack's ring */
            q->ml.cjack++;
            lira_midi_msg(out[0], out[1], out[2]);
        } else {                                             /* the software queue (USB host, Trigger2MIDI's INT) or the stock's other rings: counted; acted on only while the USB callback has never been seen
                                                              (else the same message would be handled twice: once from the callback's ring, once here) */
            q->ml.cqueue++;
            if (q->ml.craw == 0)
                lira_midi_msg(out[0], out[1], out[2]);
        }
    }
    return r;
}

/* op 0: the state (bit 0 learn on, bits 8.. the mappings), 1: toggle learn mode (clears the waiting control), 2: choose the control to learn (only in learn mode),
 * 3: forget the control arg's mapping (arg < 0: the one last touched), 4: forget all, 5: arg's mapping as cc / note + 1 (0 none), 6: the waiting control (0xffff none), 7: messages from the jack, 8: from USB (queue or callback ring, the larger), 9: USB packets in the callback */
int lira_ui_learn(int op, int arg)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    struct mlearn *m = &p->ml;
    switch (op) {
    case 0: return m->on | m->n << 8;
    case 1: m->on ^= 1; m->target = 0xffff; return m->on;
    case 2: if (m->on) m->target = (uint16_t)arg; return m->target;
    case 3: ml_unbind(m, arg < 0 ? p->pg.last : arg); return m->n;
    case 4: m->n = 0; return 0;
    case 5:
        for (int i = 0; i < m->n; i++)
            if (m->m[i].id == arg)
                return m->m[i].cc + 1;
        return 0;
    case 7: return (int)m->cjack;
    case 8: return (int)(m->cusb > m->cqueue ? m->cusb : m->cqueue);
    case 9: return (int)m->craw;
    default: return m->target;
    }
}

unsigned lira_ui_sig(void)
{
    struct pool *p = pool();
    unsigned h = 0;
    if (!p)
        return 0;
    h = (unsigned)(p->ml.on | p->ml.n << 1 | p->ml.target << 8 | (p->ml.on ? (looper_ticks() >> 5 & 1u) << 6 : 0u)) * 2654435761u + (unsigned)p->ml.seq * 40503u;       /* (MIDI learn: the frame flashes, so the page is redrawn twice a second or so) */
    const struct pg *g = &p->pg;
    for (int k = 0; k < 8; k++)                          /* (the plates are redrawn while a loop plays them too: only when one changes, at most ~19 times a second) */
        h = h << 1 | g->want[k];
    if (g->gmode >= 3 && g->gmode != 6) {               /* a loop plays: the knobs it moves are redrawn too (in coarse steps: ~30 a knob's travel) */
        unsigned kh = 0;
        for (int i = 0; i < NCTL; i++)
            kh = kh * 31u + (unsigned)(g->row[i] >> 5);
        for (int i = 0; i < 18; i++)
            kh = kh * 31u + (unsigned)(g->ex[i] >> 5);
        for (int i = 0; i < 4; i++)
            kh = kh * 31u + (unsigned)(g->mod[i] >> 5);
        h ^= kh << 9;
    }
    unsigned prog = g->gmode >= 2 && g->gmode != 6 && g->gtot > 1.0f ? (unsigned)(g->gt * 8.0f / g->gtot) : 0;
    return h | (unsigned)g->momentary << 8 | (unsigned)g->sel << 9 | prog << 20 | (unsigned)g->gmode << 24 | (unsigned)g->off << 28 | (unsigned)g->pend << 29;
}

/* The load governor. How much of its block the audio task has used by the time this runs (the stock voices and effects) is the
   instantaneous version of the CPU meter (cpu.c keeps the wake-up's cycle count at 0x2405ffd4). The Blackbox switches itself off at
   about 89 %, and the file and GUI tasks starve before that, so when the smoothed value passes 75 %, or blocks near 95 % keep coming,
   this synth steps down: one delay line, no delay, then silence; a step back after ~2 s with room again. That value cannot see the stock
   work after this synth, so the whole task's load of each block (cpu.c's running sum) counts too: smoothed over 80 %, blocks over 87 %
   coming again, or one over 88 %. Returns the cycle count now. */
/* A flight recorder in the backup SRAM (it survives a reset, maybe a power cut): this run's peaks, and the run before's, shown in the top bar
   so that a shut-down tells what it ran into. */
struct fr {
    uint32_t magic;
    uint16_t c_pk, d_pk, free_min;       /* peak audio-task load and this synth's share (permille), least free SDRAM (KB) */
    uint8_t shed, pad;
    uint16_t w_pk;                       /* worst block of the whole audio task (cpu.c's peak, permille): the part after this synth runs counts too */
    uint16_t pad2;
};
#define FR_CUR  ((volatile struct fr *)0x38800bc0u)
#define FR_PREV ((volatile struct fr *)0x38800bd0u)
#define FR_MAGIC 0x46524331u

static void fr_boot(void)
{
    volatile struct fr *c = FR_CUR, *o = FR_PREV;
    if (c->magic == FR_MAGIC) {
        o->magic = FR_MAGIC;
        o->c_pk = c->c_pk;
        o->d_pk = c->d_pk;
        o->free_min = c->free_min;
        o->shed = c->shed;
        o->w_pk = c->w_pk;
    } else {
        o->magic = 0;
    }
    c->magic = FR_MAGIC;
    c->c_pk = c->d_pk = 0;
    c->free_min = 0xffff;
    c->shed = 0;
    c->w_pk = 0;
}

int lira_ui_prev(int which)                              /* the run before: 0 load peak %, 1 synth share %, 2 least free KB, 3 deepest shed, 4 valid */
{
    volatile struct fr *o = FR_PREV;
    if (o->magic != FR_MAGIC)
        return which == 4 ? 0 : -1;
    return which == 0 ? (o->c_pk + 5) / 10 : which == 1 ? (o->d_pk + 5) / 10 : which == 2 ? o->free_min : which == 3 ? o->shed : which == 5 ? (o->w_pk + 5) / 10 : 1;
}

/* Voices that would sound now: plates held or latched, and a group whose Hold keeps it droning counts all four. */
static int voices_on(const struct pg *g)
{
    int n = 0;
    for (int grp = 0; grp < 2; grp++) {
        int c = 0;
        for (int k = 0; k < 4; k++)
            c += g->want[4 * grp + k] != 0;
        n += g->ex[grp] > 480 ? 4 : c;
    }
    return n;
}

/* What it would cost back (per mille): its share when it went out, scaled to the voices that would sound now (about a third of it is the
   delay lines, the output stage and the bookkeeping, there with any number of voices). */
static float back_cost(const struct pg *g)
{
    float nv = (float)voices_on(g), n0 = (float)(g->nv_hold ? g->nv_hold : 1);
    nv = nv < 1.0f ? 1.0f : nv;
    return g->dhold * (0.35f + 0.65f * nv / n0);
}

static uint32_t govern(struct pg *g)
{
    if (!(DWT_CTRL & 1u)) {
        DEMCR |= 1u << 24;
        DWT_LAR = 0xc5acce55u;
        DWT_CTRL |= 1u;
    }
    uint32_t c0 = DWT_CYCCNT, period = c0 - g->t_last;
    g->t_last = c0;
    g->blk++;
    {
        volatile struct fr *fr = FR_CUR;
        if (fr->magic == FR_MAGIC) {
            unsigned fk = lira_free_kb();
            {
                uint16_t w = *(volatile uint16_t *)0x2405ffe4u;
                if (w < 4000u && w > fr->w_pk)
                    fr->w_pk = w;
            }
            if (fk < fr->free_min)
                fr->free_min = (uint16_t)(fk > 65535u ? 65535u : fk);
            if (g->shed > fr->shed)
                fr->shed = g->shed;
            if (g->dsp > fr->d_pk)
                fr->d_pk = g->dsp;
        }
    }
    if (period > 100000u && period < 100000000u)
        g->per = period;
    float whole = -1.0f;
    {   /* The whole audio task's load of the block before, from cpu.c's running sum (its "n" goes up by one a block and back to 0 each
           second): unlike `used` below it counts the stock work that runs after this synth, which is what the 89 % switch-off sees. */
        uint16_t wn = *(volatile uint16_t *)0x2405ffdcu;
        uint32_t ws = *(volatile uint32_t *)0x2405ffd8u;
        unsigned d = (uint16_t)(wn - g->wn);
        if (*(volatile uint32_t *)0x2405ffd0u == 0x43505532u && d >= 1u && d <= 4u && ws >= g->wsum && ws - g->wsum <= 9990u * d) {
            whole = (float)(ws - g->wsum) / (float)d;
            g->wl += (whole - g->wl) * (1.0f / 188.0f);          /* the average over ~0.5 s: a moment of the screen or the SD card does not count */
        }
        g->wn = wn;
        g->wsum = ws;
    }
    uint32_t used = c0 - *(volatile uint32_t *)0x2405ffd4u;
    if (period > 100000u && period < 100000000u && used < 2u * period) {
        float inst = (float)used * 1000.0f / (float)period + (float)g->dsp;   /* (this runs before the synth: add its last share) */
        g->ld += (inst - g->ld) * 0.1f;
        g->pk = g->pk * 0.98f + (inst > 950.0f ? 1.0f : 0.0f);
        uint32_t since = g->blk - g->shed_blk;
        volatile struct fr *fr = FR_CUR;
        if (fr->magic == FR_MAGIC && inst < 4000.0f && (uint16_t)inst > fr->c_pk)
            fr->c_pk = (uint16_t)inst;
        /* One decision, slow: the whole task's load averaged over ~0.5 s against this synth's mark (looper.c looper_soft_threshold: the lower the engine's
           rank, the lower its mark; the engine whose page was opened last has the highest), and no more often than every ~0.8 s. At the mark the synth fades
           out over ~1.5 s (shed 3: it runs as at step 2 meanwhile) and stops; it comes back, fading in over ~1 s, when the load with it back would be
           under the mark with room to spare (and ~2 s have passed). Nothing in between: no half-states of the sound. Stock voices and effects alone
           taking nearly the whole block (before the looper) is the one quick case. */
        float mark = (float)looper_soft_threshold(2), load = g->wl > 0.0f ? g->wl : g->ld;
        if (g->shed < 3) {
            if ((load >= mark && since > 300) || (inst > 960.0f && since > 40)) {
                g->shed = 3;
                g->shed_blk = g->blk;
                g->dhold = (float)g->dsp;
                int nv = voices_on(g);
                g->nv_hold = (uint8_t)(nv < 1 ? 1 : nv);
            }
        } else if (load + back_cost(g) < mark - 30.0f && inst - (float)g->dsp + back_cost(g) < 920.0f && since > 800) {   /* (3 % below the mark: no flapping) */   /* (dsp is its share when it last ran: not now) */
            g->shed = 0;
            g->shed_blk = g->blk;
        }
        /* the leader out: the engines below give way for it, by its share and a margin, so that the load ends up clearly under the line where it
           comes back (with its share only they stopped right at that line, and it never came back) */
        looper_guard_want(2, g->shed >= 3 && looper_page_leader() == 2 ? (int)back_cost(g) + 80 : 0);
    }
    return c0;
}

static void rec_zero(struct pool *p, int which, int n)
{
    for (int i = 0; i < n; i++)
        p->rec[which][0][i] = p->rec[which][1][i] = 0.0f;
}

/* Called from looper_stage every audio block, before the looper: adds the page's LIRA to the output bus. */
void lira_page_run(float *l, float *r, int n)
{
    struct pool *p = pool();
    if (!p || n <= 0)
        return;
    struct pg *g = &p->pg;
    struct slot *s = &g->s;
    if (n > 1024)
        n = 1024;
    uint32_t c0 = govern(g);
    gstep(p, g, n);
    int any = 0;
    for (int k = 0; k < 8; k++)
        any |= g->want[k];
    any |= g->ex[0] > 480 || g->ex[1] > 480;     /* Hold above 12 o'clock: the voices drone with no touch */
    for (int k = 0; k < 4; k++)
        any |= g->touch[k] == 2;                 /* Touch = Ext: the input opens the voices, so the engine has to keep running */
    if (g->off) {                                /* switched off: nothing runs */
        g->dsp = 0;
        rec_zero(p, 0, n);
        return;
    }
    if (!g->init) {
        if (!any) {
            rec_zero(p, 0, n);
            return;
        }
        lira_reset(&s->l, FS, p->pdl[0], p->pdl[1], DLEN, 0x6c697261u);
        s->clearing = 1;
        s->pad = (const uint8_t *)1;
        for (int k = 0; k < 8; k++) {
            g->keyed[k] = 0;
            s->vals[k] = -1;
        }
        for (int i = 0; i < NCTL; i++)
            s->vals[i] = -1;
        apply_row(g->row, s, 1, g->chord_on ? 2 : 1);
        lira_param(&s->l, LIRA_FEEDBACK, 0.0f);
        lira_param(&s->l, LIRA_DEL_MIX, 0.0f);
        lira_settle(&s->l);
        s->ticks = 0;
        g->init = 1;
    }
    if (any)
        g->tail = (uint32_t)(14.0f * FS);
    else if (g->tail >= (uint32_t)n)
        g->tail -= (uint32_t)n;
    else {
        g->tail = 0;
        rec_zero(p, 0, n);
        return;
    }
    fade_step(g, n);                             /* the mute is a fade: out over ~2.5 s, back in over ~2.5 s */
    if (g->mf0 >= 1.0f && g->mf1 >= 1.0f) {      /* the audio task is out of time, and this synth has faded out: it waits */
        rec_zero(p, 0, n);
        return;
    }
    /* The in-block check, for spikes (a sequence starting, a grain cloud): if this block cannot hold the synth and what has to run after it, the
       synth is left out (what it was playing dies away in ~3 ms from its last frame) for at least 8 blocks (~45 ms), then fades back in over 8.
       Spikes that come again soon after it is back (the notes of a keys sequence) keep it out longer each time, 16, 32 ... up to ~1 s, and it
       comes back more slowly: dips, not a flicker. 3 s without one and it is quick again. */
    if (g->sp_back < 8) {                        /* (first time: no spike before it) */
        g->sp_back = 8;
        g->sp_quiet = 0xffffu;
    }
    if (g->sp_hold)
        g->sp_hold--;
    else if (g->sp_quiet < 0xffffu && ++g->sp_quiet > 1125u)
        g->sp_back = 8;
    if (g->per && looper_drone_spike((uint32_t)((float)g->dsp * (float)g->per * 0.001f))) {
        if (!g->sp_hold && g->sc1 < 1.0f) {                   /* a new one (not while it is still out) */
            if (g->sp_quiet < 375u && g->sp_back < 192u)
                g->sp_back = (uint16_t)(g->sp_back * 2u);
            g->sp_hold = g->sp_back;
        } else if (g->sp_hold < 8u) {
            g->sp_hold = 8;
        }
        g->sp_quiet = 0;
    }
    g->sc0 = g->sc1;
    if (g->sp_hold) {
        int nt = n < 144 ? n : 144;
        for (int i = 0; i < nt; i++) {
            float k = 1.0f - (float)(i + 1) / (float)nt;
            l[i] += g->lastl * k;
            r[i] += g->lastr * k;
        }
        rec_zero(p, 0, n);
        for (int i = 0; i < nt; i++) {
            p->rec[0][0][i] = g->lastl * (1.0f - (float)(i + 1) / (float)nt);
            p->rec[0][1][i] = g->lastr * (1.0f - (float)(i + 1) / (float)nt);
        }
        g->lastl = g->lastr = 0.0f;
        g->sc0 = g->sc1 = 1.0f;
        return;
    }
    if (g->sc1 > 0.0f) {                         /* back in over 8 blocks, or as long as it was kept out (up to 48) */
        float st = 1.0f / (float)(g->sp_back < 48u ? g->sp_back : 48u);
        g->sc1 = g->sc1 - st < 0.0f ? 0.0f : g->sc1 - st;
    }
    s->l.shed = g->shed >= 3 ? 2 : g->shed;      /* (while it fades out it runs as at step 2) */
    if (s->clearing) {
        int a = (s->clearing - 1) * (DLEN / CLEAR_STEPS);
        int b = s->clearing == CLEAR_STEPS ? DLEN : a + DLEN / CLEAR_STEPS;
        for (int ln = 0; ln < 2; ln++)
            for (int i = a; i < b; i++)
                p->pdl[ln][i] = 0;
        if (++s->clearing > CLEAR_STEPS) {
            s->clearing = 0;
            s->vals[C_FEEDBACK] = s->vals[C_DELMIX] = -1;
            apply_row(g->row, s, 0, g->chord_on ? 2 : 1);
        }
    }
    if (!g->env_set)
        env_defaults(g);
    lira_env(&s->l, env_val(g, 0), env_val(g, 2), env_val(g, 1), env_val(g, 3));   /* (every block, before the notes: a note started now opens with them) */
    for (int k = 0; k < 8; k++)
        if (g->want[k] != g->keyed[k]) {
            g->keyed[k] = g->want[k];
            /* the velocity (CTRL tab): SOURCE STEADY = none, every plate plays full; TOUCH = where on the plate it was hit; SLIDE = that, then the finger's height while held (below);
               MIDI = the note's velocity (a plate touched with the finger plays full). AMOUNT says how much of it counts. EFFECT: SOUND = how far the sound opens (the envelope, so
               level and tone), VOLUME = the level only, BOTH. (n16: only the level is left.) */
            float x = vel_x(g, k, 1);
            if (g->want[k]) {
                lira_touch(&s->l, k, 1.0f);
                lira_vgain(&s->l, k, x * x);
            } else {
                lira_key(&s->l, k, 0);
            }
        }
    if (g->vel_src == 2)                                       /* SLIDE: a plate held follows the finger's height, live */
        for (int k = 0; k < 8; k++)
            if (g->want[k] && g->keyed[k]) {
                float x = vel_x(g, k, 0);
                lira_touch(&s->l, k, 1.0f);
                lira_vgain(&s->l, k, x * x);
            }
    if ((s->ticks++ & 1) == 0) {
        apply_row(g->row, s, 0, g->chord_on ? 2 : 1);
        lira_param(&s->l, LIRA_WAVE, (float)g->wave);
        if (g->chord_on) {                                    /* the voices sound the chord's notes, at concert pitch (the Pitch knobs are bypassed) */
            for (int o = 0; o < 8; o++) {
                float m = (float)g->notes[o] + (float)g->fine[o] * 0.01f + (g->just ? lira_just_cents(g->notes[o], g->root) * 0.01f : 0.0f);
                lira_param(&s->l, LIRA_TUNE1 + o, lira_tune_for_midi(o, m));
            }
            lira_param(&s->l, LIRA_PITCH1234, LIRA_PITCH_UNITY);
            lira_param(&s->l, LIRA_PITCH5678, LIRA_PITCH_UNITY);
        }
        for (int k = 0; k < 4; k++) {
            lira_param(&s->l, LIRA_FAST12 + k, (float)g->touch[k]);
            lira_param(&s->l, LIRA_SOURCE12 + k, (float)g->src[k]);
            lira_param(&s->l, LIRA_MOD12 + k, (float)g->mod[k] * (127.0f / 1000.0f));
            lira_param(&s->l, LIRA_SHARP12 + k, (float)g->ex[6 + k] * (127.0f / 1000.0f));
        }
        lira_tone(&s->l, g->tone[0] < 30 ? 0.0f : (float)g->tone[0] * 0.001f, (float)g->tone[1] * 0.001f);   /* (under 3 % the knob reads 0 to 3: that is mono, exactly) */
        lira_param(&s->l, LIRA_LFO_WAV, (float)g->lfo[0]);
        lira_param(&s->l, LIRA_ANDOR, (float)g->lfo[1]);
        lira_param(&s->l, LIRA_LINK, (float)g->lfo[2]);
        lira_param(&s->l, LIRA_DEL_MOD, (float)g->lfo[3]);
        for (int o = 0; o < 8; o++)
            lira_param(&s->l, LIRA_LVL1 + o, (float)g->ex[10 + o] * (127.0f / 1000.0f));
        for (int k = 0; k < 2; k++) {
            lira_param(&s->l, LIRA_HOLD1234 + k, (float)g->ex[k] * (127.0f / 1000.0f));
            if (!g->chord_on)                                 /* (chord mode holds the Pitch knobs at concert pitch) */
                lira_param(&s->l, LIRA_PITCH1234 + k, (float)g->ex[2 + k] * (127.0f / 1000.0f));
            lira_param(&s->l, LIRA_MOD1 + k, (float)g->ex[4 + k] * (127.0f / 1000.0f));
        }
    }
    if (!g->chord_on)
        for (int o = 0; o < 8; o++)
            if (g->tfrac[o])                                  /* a tune between two knob units: QUANT / STEP landed exactly on a note */
                lira_param(&s->l, LIRA_TUNE1 + o, ((float)g->row[o] + 0.01f * (float)g->tfrac[o]) * (127.0f / 1000.0f));
    apply_sync(g, s);
    const float *xl = 0, *xr = 0;
    int xn = 0;
    uint32_t eng = *(volatile uint32_t *)0x38800bf8u;
    if (eng >= 0x20000000u && eng < 0xe0000000u && !(eng & 3u)) {
        const float *el = *(const float *const *)(eng + 0x8fb0), *er = *(const float *const *)(eng + 0x8fb4);
        int en = (int)*(volatile uint32_t *)0x38800bfcu;
        if (el && er && ((uint32_t)el & 3u) == 0 && ((uint32_t)er & 3u) == 0 && en > 0 && en <= 1024) {
            xl = el;
            xr = er;
            xn = en;
        }
    }
    float gain = (float)g->level * (1.0f / 350.0f);           /* (+3 dB on build 92, +3 dB more on build 95: it sat under the other machines) */
    float tmp[128], tmr[128], exl[128], exr[128];
    for (int i0 = 0; i0 < n; i0 += 128) {
        int m = n - i0 < 128 ? n - i0 : 128;
        int have = 0;
        if (g->ext_src != 1 && xn > i0) {                       /* the audio input */
            for (int i = 0; i < m; i++) {
                exl[i] = i0 + i < xn ? xl[i0 + i] : 0.0f;
                exr[i] = i0 + i < xn ? xr[i0 + i] : 0.0f;
            }
            have = 1;
        }
        if (g->ext_src != 0) {                                  /* the Blackbox's mix as it is now, this synth not in it yet */
            for (int i = 0; i < m; i++) {
                exl[i] = (have ? exl[i] : 0.0f) + l[i0 + i];
                exr[i] = (have ? exr[i] : 0.0f) + r[i0 + i];
            }
            have = 1;
        }
        s->l.ext_n = have ? m : 0;
        s->l.ext_l = exl;
        s->l.ext_r = exr;
        s->l.out_r = tmr;
        lira_process(&s->l, tmp, m);
        mute_ramp_part(g, tmp, m, i0, n);
        if (s->l.out_r)
            mute_ramp_part(g, tmr, m, i0, n);
        if (g->sc0 > 0.0f || g->sc1 > 0.0f) {                   /* back in after a spike */
            float a = 1.0f - g->sc0, d = (g->sc0 - g->sc1) / (float)n;
            for (int i = 0; i < m; i++) {
                float k = a + d * (float)(i0 + i + 1);
                tmp[i] *= k;
                if (s->l.out_r)
                    tmr[i] *= k;
            }
        }
        s->l.out_r = 0;
        for (int i = 0; i < m; i++) {
            l[i0 + i] += tmp[i] * gain;
            r[i0 + i] += tmr[i] * gain;
            p->rec[0][0][i0 + i] = tmp[i] * gain;
            p->rec[0][1][i0 + i] = tmr[i] * gain;
        }
        g->lastl = tmp[m - 1] * gain;
        g->lastr = tmr[m - 1] * gain;
    }
    if (g->per)                                  /* this synth's own share of a block */
        g->dsp = (uint16_t)((int)g->dsp + ((int)((DWT_CYCCNT - c0) / (g->per / 1000u + 1u)) - (int)g->dsp) / 10);
}

/* The readouts: 0 this synth's share of the audio task (percent), 1 the audio task's load when this runs, 2 the shedding step */
int lira_ui_load(int which)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    if (which == 3 || which == 4)                        /* the audio task's average / worst block of the last second: the numbers cpu.c shows (and the SAMPLR debug line) */
        return (*(volatile uint16_t *)(which == 3 ? 0x2405ffe2u : 0x2405ffe4u) + 5) / 10;
    return which == 0 ? (p->pg.dsp + 5) / 10 : which == 1 ? (int)(p->pg.ld + 5.0f) / 10 : p->pg.shed;
}

/* Tempo sync: the Blackbox's clock (internal or external, whatever the looper follows) sets the LFOs' and delays' lengths, and the LFOs' phase
   is locked to it every block: to the sequencer's musical time while a sequence runs (960 ticks a beat), else to the free-running bar grid
   that the gesture recorder shares (never wrapped, so a cycle of any length stays in step). */
static void apply_sync(struct pg *g, struct slot *s)
{
    static const float div_beats[12] = {0.0f, 16.0f, 8.0f, 4.0f, 2.0f, 1.5f, 1.0f, 0.75f, 0.5f, 0.375f, 0.25f, 0.16667f};
    float bf = looper_beat_frames();
    double clk = looper_clock_now();
    uint8_t on = 0;
    for (int k = 0; k < 4; k++) {
        if (!g->sync[k] || g->sync[k] >= 12)
            continue;
        float b = div_beats[g->sync[k]];
        on |= (uint8_t)(1u << k);
        if (k < 2) {
            double cyc = clk >= 0.0 ? clk / (960.0 * (double)b) : g->gridf / ((double)bf * (double)b);
            lira_lfo_sync(&s->l, k, (float)FS / (bf * b), (float)(cyc - (double)(int)cyc));
        } else {
            lira_delay_sync(&s->l, k - 2, bf * b / (float)FS);
        }
    }
    for (int k = 0; k < 4; k++)
        if ((g->sync_on >> k & 1) && !(on >> k & 1))
            s->vals[14 + k] = -1;                         /* off again: the knob's value applies (ctls[14..17] = LFO A, LFO B, Time 1, Time 2) */
    g->sync_on = on;
    s->l.dsync = (uint8_t)(on >> 2 & 3);                 /* the delay lines (3rd and 4th sync) that are on the grid: no wobble there */
}

/* A finger's drag on the page (state kept here: the cave has no .bss). op 0: set kind / idx / y0 / v0, 1: read kind, 2: idx,
   3: y0, 4: v0. */
int lira_ui_drag(int id, int op, int kind, int idx, int y0, int v0)
{
    struct pool *p = pool();
    if (!p)
        return 0;
    struct pg *g = &p->pg;
    id &= 7;                                              /* (8 fingers' slots: a slot shared by two fingers would lose the release of a plate) */
    switch (op) {
    case 0:
        g->dkind[id] = (uint8_t)kind;
        g->didx[id] = (uint8_t)idx;
        g->dy0[id] = (int16_t)y0;
        g->dv0[id] = (int16_t)v0;
        return 0;
    case 1:
        return g->dkind[id];
    case 2:
        return g->didx[id];
    case 3:
        return g->dy0[id];
    default:
        return g->dv0[id];
    }
}

/* A hardware button 0..7 pressed on the page: toggles its voice, unless the same button did within `gap` ticks (one action per
   press when the release arrives as a second message). Returns 1 when it toggled. */
int lira_ui_button(int idx, uint32_t now, uint32_t gap)
{
    struct pool *p = pool();
    if (!p || idx < 0 || idx > 7)
        return 0;
    struct pg *g = &p->pg;
    if (g->btn_t[idx] && now - g->btn_t[idx] <= gap)
        return 0;
    g->btn_t[idx] = now ? now : 1;
    g->want[idx] ^= 1;
    grec(g, 300 + idx, g->want[idx]);
    return 1;
}

int lira_ui_last(int id)
{
    struct pool *p = pool();
    if (!p)
        return 0xffff;
    if (id >= 0)
        p->pg.last = (uint16_t)id;
    return p->pg.last;
}


/* ---- chord mode: the page's tonal space controls. ids 140..143 are knobs (space, root, register, span) on a 0..1000 scale,
   150.. are actions, see lira_ui_action ---- */
static void revoice(struct pg *g)
{
    lira_voicing(g->space, g->root, 36 + 12 * g->oct, 12 * g->range, g->seed, g->notes);
    for (int i = 0; i < 8; i++)
        g->fine[i] = 0;
}

static int stepped_max(int id)                            /* the highest index of a stepped knob */
{
    return id == 140 ? lira_space_count() - 1 : id == 141 ? 11 : id == 148 ? 3 : id >= 144 ? 11 : 3;
}

static int stepped_get(const struct pg *g, int id)
{
    return id == 140 ? g->space : id == 141 ? g->root : id == 142 ? g->oct : id == 148 ? g->glen_i : id >= 144 ? g->sync[id - 144] : g->range - 1;
}

int lira_ui_chord_get(int id)                              /* the index behind a stepped knob, or 0/1 for the switches */
{
    struct pool *p = pool();
    if (!p)
        return 0;
    struct pg *g = &p->pg;
    if (id >= 140 && id <= 148)
        return stepped_get(g, id);
    if (id == 158)
        return g->gmode;
    if (id == 159)
        return g->gn;
    if (id == 148)
        return g->glen_i;
    if (id == 149)
        return g->glayers;
    if (id == 165)
        return g->btn_on;
    if (id == 194)
        return g->off;
    if (id == 195)
        return g->row[C_VIBRATO] >= 4;                     /* (the engine's switch is on from 0.5 of 127: the default 8 / 1000 is on) */
    if (id == 167)
        return g->pend;
    if (id == 166)                                         /* the loop's position, 0..8 */
        return g->gmode >= 2 && g->gmode != 6 && g->gtot > 1.0f ? (int)(g->gt * 8.0f / g->gtot) : 0;
    if (id >= 160 && id < 164)
        return g->lfo[id - 160];
    if (id == 157)
        return g->free_enc;
    return id == 150 ? g->chord_on : id == 153 ? g->just : id == 154 ? g->wave : id == 155 ? g->seed : id == 156 ? g->ext_src : 0;
}

/* LFO A / B (ids 14, 15) and the delay TIME 1 / 2 (16, 17) are linked to the tempo syncs 144..147: while a sync is on, its knob chooses the DIVISION (1..11 of lu_div) instead of
 * the Hz / ms; the sync button only switches it on and off (remembering the division). The stored value is the same division number as before. */
int lira_ui_syncdiv(int id)                                /* the division the knob `id` is editing (1..11), or 0: not a linked knob, or its sync is off */
{
    return id >= 14 && id <= 17 ? lira_ui_chord_get(id + 130) : 0;
}

void lira_ui_syncpos(int id, int pos)                      /* a knob position 0..1000 -> the division */
{
    pos = pos < 0 ? 0 : pos > 1000 ? 1000 : pos;
    lira_ui_chord_set(id + 130, 1 + (pos * 10 + 500) / 1000);
}

void lira_ui_sync_toggle(int sid)                          /* a sync button: on / off */
{
    struct pool *p = pool();
    if (!p || sid < 144 || sid > 147)
        return;
    int v = lira_ui_chord_get(sid);
    if (v) {
        p->ml.sdiv[sid - 144] = (uint8_t)v;
        lira_ui_chord_set(sid, 0);
    } else {
        lira_ui_chord_set(sid, p->ml.sdiv[sid - 144] ? p->ml.sdiv[sid - 144] : 6);
    }
}

void lira_ui_chord_set(int id, int idx)                    /* idx is clamped to the knob's steps */
{
    struct pool *p = pool();
    if (!p || id < 140 || id > 148)
        return;
    struct pg *g = &p->pg;
    int mx = stepped_max(id);
    idx = idx < 0 ? 0 : idx > mx ? mx : idx;
    if (idx == stepped_get(g, id))
        return;
    if (id == 140)
        g->space = (uint8_t)idx;
    else if (id == 141)
        g->root = (uint8_t)idx;
    else if (id == 142)
        g->oct = (uint8_t)idx;
    else if (id == 148)
        g->glen_i = (uint8_t)idx;
    else if (id >= 144)
        g->sync[id - 144] = (uint8_t)idx;
    else
        g->range = (uint8_t)(idx + 1);
    if (id < 144)
        revoice(g);
    grec(g, 500 + id, idx);
}

/* what the chord switch does on its way off: the voices' tune knobs and the Pitch knobs are left where the chord put them, so the sound does not change */
static void chord_off(struct pg *g)
{
    for (int o = 0; o < 8; o++) {
        float m = (float)g->notes[o] + (float)g->fine[o] * 0.01f + (g->just ? lira_just_cents(g->notes[o], g->root) * 0.01f : 0.0f);
        int v = (int)(lira_tune_for_midi(o, m) * (1000.0f / 127.0f) + 0.5f);
        g->row[o] = (int16_t)(v < 0 ? 0 : v > 1000 ? 1000 : v);
    }
    g->ex[2] = g->ex[3] = (int16_t)(LIRA_PITCH_UNITY * (1000.0f / 127.0f) + 0.5f);
}

/* absolute state changes (what the gesture loop replays), and the one-shot actions */
static void act_set(struct pg *g, int a, int val)
{
    if (a == 0) {
        if ((g->chord_on != 0) == (val != 0))
            return;
        if (g->chord_on)
            chord_off(g);
        g->chord_on = (uint8_t)(val != 0);
        for (int i = 0; i < 8; i++)
            g->s.vals[i] = -1;                            /* the tune knobs apply again */
    } else if (a == 3) {
        g->just = (uint8_t)(val & 1);
    } else if (a == 4) {
        g->wave = (uint8_t)(val & 1);
    } else if (a == 5) {
        g->ext_src = (uint8_t)(val % 3);
    } else if (a == 6) {
        g->free_enc = (uint8_t)(val & 1);
    } else if (a >= 10 && a < 13) {
        g->lfo[a - 10] = (uint8_t)(val & 1);
    } else if (a == 13) {
        g->lfo[3] = (uint8_t)(val % 3);
    }
}

/* 0 chord mode on / off, 1 shuffle (a new voicing of the same space), 2 rotate (every voice takes its neighbour's note),
   3 just / equal tuning, 4 sine / triangle waveform, 5 Ext source, 6 STEP / FREE encoders, 7 the gesture recorder (idle -> recording ->
   looping -> idle), 10..13 the LFO panel */
void lira_ui_action(int a)
{
    struct pool *p = pool();
    if (!p)
        return;
    struct pg *g = &p->pg;
    if (a == 1) {
        g->seed = (uint8_t)(g->seed + 1u);
        revoice(g);
        grec(g, 601, 1);
    } else if (a == 2) {
        int8_t last = g->notes[7], lf = g->fine[7];
        for (int i = 7; i > 0; i--) {
            g->notes[i] = g->notes[i - 1];
            g->fine[i] = g->fine[i - 1];
        }
        g->notes[0] = last;
        g->fine[0] = lf;
        grec(g, 602, 1);
    } else if (a == 7) {                                  /* REC, like SAMPLR's gesture REC: arm for the next bar line, record LEN bars, then loop */
        struct pool *pp = p;
        float bar = looper_beat_frames() * 4.0f;
        switch (g->gmode) {
        case 0:
            g->gmode = 1;
            break;
        case 2:                                           /* the take ends at the next bar line */
            g->gtot = bar * (float)(int)(g->gt / bar + 0.999f);
            if (g->gtot < bar)
                g->gtot = bar;
            break;
        case 3:
            if (g->glayers < LAYERS_MAX)
                g->gmode = 4;                             /* another layer, from the loop start */
            break;
        case 6:                                           /* paused: REC plays on */
            g->gmode = 3;
            g->gt = 0.0f;
            g->gi = 0;
            break;
        case 5:                                           /* cancel this layer */
            grel(pp, g, g->glayers);
            gdrop(pp, g, g->glayers);
            g->gmode = 3;
            break;
        default:                                          /* armed: cancel */
            g->gmode = g->glayers ? 3 : 0;
            break;
        }
    } else if (a == 9) {                                  /* UNDO: the last layer */
        if (g->gmode == 5) {                              /* the layer being recorded goes */
            gdrop(p, g, g->glayers);
            g->gmode = 3;
        } else if (g->gmode >= 2 && g->glayers) {
            if (g->gmode == 4)
                g->gmode = 3;
            grel(p, g, g->glayers - 1);
            gdrop(p, g, g->glayers - 1);
            g->glayers--;
            if (!g->glayers) {
                g->gmode = 0;
                g->gn = 0;
            }
        }
    } else if (a == 15 || a == 16 || a == 17) {           /* STOP / PLAY of the loop (15 toggles, 16 stops, 17 plays): like SAMPLR's SYNC, they wait for the next bar line */
        if (g->gmode >= 3) {
            int eff = g->pend ? (g->pend == 16 ? 6 : 3) : (g->gmode == 6 ? 6 : 3);     /* where the loop will be: 6 stopped, 3 playing */
            int want = a == 15 ? (eff == 6 ? 17 : 16) : a;
            if (want == (eff == 6 ? 16 : 17)) {
                ;                                             /* (already so) */
            } else if (g->pend) {
                g->pend = 0;                                  /* the opposite press takes the waiting one back */
            } else {
                g->pend = (uint8_t)want;
            }
        }
    } else if (a == 14) {                                 /* CLEAR */
        grel(p, g, -1);
        g->gmode = 0;
        g->gn = 0;
        g->glayers = 0;
    } else if (a == 8) {
        g->btn_on ^= 1;
    } else if (a == 20) {                                 /* QUANT, once: every voice goes to the nearest real note (chord mode: its cents go to 0) */
        for (int v = 0; v < 8; v++) {
            if (g->chord_on)
                g->fine[v] = 0;
            else
                tune_to(g, v, (float)((tune_hund(g, v) + 50) / 100));
        }
    } else if (a == 19) {                                 /* VIBRATO on / off (its default is on) */
        g->row[C_VIBRATO] = g->row[C_VIBRATO] >= 4 ? 0 : ctls[C_VIBRATO].def;
    } else if (a == 18) {                                 /* ENGINE on / off: off stops the synth, its tail and its modulation, and the next start is fresh */
        g->off ^= 1;
        if (g->off) {
            g->init = 0;
            g->tail = 0;
            g->dsp = 0;
        }
    } else {
        int cur = a == 0 ? g->chord_on : a == 3 ? g->just : a == 4 ? g->wave : a == 5 ? g->ext_src : a == 6 ? g->free_enc : a >= 10 && a < 14 ? g->lfo[a - 10] : -1;
        if (cur < 0)
            return;
        int val = a == 5 || a == 13 ? (cur + 1) % 3 : cur ^ 1;
        act_set(g, a, val);
        grec(g, 600 + a, val);
    }
}

/* the events of one layer removed */
static void gdrop(struct pool *p, struct pg *g, int layer)
{
    unsigned k = 0;
    for (unsigned i = 0; i < g->gn; i++)
        if (((p->ev[i].id >> 11) & 7) != (unsigned)layer)
            p->ev[k++] = p->ev[i];
    g->gn = (uint16_t)k;
    g->gi = 0;
}

/* Notes that never end. A take that finishes while a plate is still down (or is lifted after the take) has a plate-on with no plate-off; every cycle of the loop then
 * starts the note and nothing stops it. So when a take (or layer) ends, a plate-off is added at the loop's end for every plate whose last event of that take is an on. */
static void gclose(struct pool *p, struct pg *g, unsigned layer)
{
    for (int k = 0; k < 8; k++) {
        int last = -1;
        for (unsigned i = 0; i < g->gn; i++)
            if ((p->ev[i].id & 0x7ffu) == (unsigned)(300 + k) && (unsigned)((p->ev[i].id >> 11) & 7) == layer)
                last = p->ev[i].val;
        if (last > 0 && g->gn < GEV_MAX) {
            uint32_t t = g->gtot > 2.0f ? (uint32_t)g->gtot - 1u : 0u;
            unsigned j = g->gn;
            while (j > 0 && p->ev[j - 1].t > t) {
                p->ev[j] = p->ev[j - 1];
                j--;
            }
            p->ev[j].t = t;
            p->ev[j].id = (uint16_t)((300 + k) | layer << 11);
            p->ev[j].val = 0;
            g->gn++;
        }
    }
}

/* The loop stops, is cleared, or loses a layer: a plate it holds on (its last event so far is an on) lets go, unless a finger is on it. layer < 0: every layer. */
static void grel(struct pool *p, struct pg *g, int layer)
{
    if (g->gmode < 3 || g->gmode == 6)
        return;
    for (int k = 0; k < 8; k++) {
        int last = -1, ly = -1;
        for (unsigned i = 0; i < g->gi && i < g->gn; i++)
            if ((p->ev[i].id & 0x7ffu) == (unsigned)(300 + k)) {
                last = p->ev[i].val;
                ly = (p->ev[i].id >> 11) & 7;
            }
        int held = 0;
        for (int f = 0; f < 8; f++)
            held |= g->dkind[f] == 1 && g->didx[f] == k;
        if (last > 0 && !held && (layer < 0 || ly == layer))
            lira_ui_key(k, 0);
    }
}

static void gfire(struct pool *p, struct pg *g, uint32_t until)
{
    g->rp = 1;
    while (g->gi < g->gn && p->ev[g->gi].t < until) {
        int id = p->ev[g->gi].id & 0x7ff, v = p->ev[g->gi].val;
        g->gi++;
        if (id < 300)
            lira_ui_set(id, v);
        else if (id < 308)
            lira_ui_key(id - 300, v);
        else if (id >= 400 && id < 408)
            lira_ui_pitch_set(id - 400, v);
        else if (id >= 500 && id < 508)
            lira_ui_chord_set(id - 500, v);
        else if (id == 601 || id == 602)
            lira_ui_action(id - 600);
        else if (id >= 600 && id < 614)
            act_set(g, id - 600, v);
    }
    g->rp = 0;
}

/* One block of the gesture recorder, as SAMPLR's: armed, it waits for the bar line (the sequencer's clock when it runs, else the free-running
   grid at the Blackbox tempo); then it keeps every gesture for LEN bars; then the loop plays them again through the same calls as the fingers
   (recording off), cycle after cycle with the fraction of a frame carried; REC during the loop arms another layer from the loop start. */
static void gstep(struct pool *p, struct pg *g, int n)
{
    float bf = looper_beat_frames();
    const int n0 = n;
    if (g->pend) {                                        /* a STOP / PLAY waits for the bar line (at once without a clock) */
        if (g->gmode < 3) {
            g->pend = 0;
        } else if ((looper_bpm() > 0.0f ? looper_grid_exact(4.0f, g->sph, n) : 0) >= 0) {
            if (g->pend == 17 && g->gmode == 6) {
                g->gmode = 3;
                g->gt = 0.0f;
                g->gi = 0;
            } else if (g->pend == 16 && g->gmode != 6) {
                if (g->gmode == 5)
                    gdrop(p, g, g->glayers);
                grel(p, g, -1);                               /* (the loop's notes end with it) */
                g->gmode = 6;
            }
            g->pend = 0;
        }
    }
    if (g->gmode == 1) {
        int off = looper_bpm() > 0.0f ? looper_grid_exact(4.0f, g->sph, n) : 0;
        if (off >= 0) {
            g->gn = 0;
            g->glayers = 0;
            g->gtot = bf * 4.0f * (float)(1 << g->glen_i);
            g->gt = 0.0f;
            g->gmode = 2;
            for (int k = 0; k < 8; k++)                   /* plates already held down start the take */
                if (g->want[k]) {
                    g->gmode = 2;
                    grec(g, 300 + k, 1);
                }
            g->gt = (float)(n - off);
            n = 0;                                        /* (this block is already counted) */
        }
    } else if (g->gmode == 2) {
        g->gt += (float)n;
        if (g->gt >= g->gtot) {
            g->gt -= g->gtot;
            gclose(p, g, 0);
            g->gmode = 3;
            g->glayers = 1;
            g->gi = 0;
            gfire(p, g, (uint32_t)g->gt);
        }
    } else if (g->gmode >= 3 && g->gmode != 6) {
        float end = g->gt + (float)n, tot = g->gtot;
        gfire(p, g, (uint32_t)(end < tot ? end : tot));
        if (end >= tot) {
            g->gt = end - tot;
            g->gi = 0;
            if (g->gmode == 4) {
                g->gmode = 5;
                for (int k = 0; k < 8; k++)               /* plates held when the layer starts are part of it */
                    if (g->want[k])
                        grec(g, 300 + k, 1);
            } else if (g->gmode == 5) {
                gclose(p, g, g->glayers);
                g->glayers++;
                g->gmode = 3;
            }
            gfire(p, g, (uint32_t)g->gt);
        } else {
            g->gt = end;
        }
    }
    g->gridf += (double)n0;
    g->sph += (float)n0;
    if (g->sph >= 16.0f * bf)
        g->sph -= 16.0f * bf;
}

int lira_ui_note(int v)
{
    struct pool *p = pool();
    return p && v >= 0 && v < 8 ? p->pg.notes[v] : 0;
}

/* a voice's note moved by hand in chord mode (clamped to what every oscillator reaches) */
void lira_ui_note_set(int v, int note)
{
    struct pool *p = pool();
    if (p && v >= 0 && v < 8) {
        lira_ui_pitch_set(v, (note < 33 ? 33 : note > 93 ? 93 : note) * 100);
    }
}

/* The voices' TUNE knobs in notes (outside chord mode): where the knob and the pitch knob put voice v, in hundredths of a semitone;
   and the knob set to a note. Whole numbers of semitones are exact notes. */
static int tune_hund(const struct pg *g, int v)
{
    float m = lira_midi_of(v, ((float)g->row[v] + 0.01f * (float)g->tfrac[v]) * 0.001f, (float)g->ex[2 + (v >> 2)] * 0.001f);
    int h = (int)(m * 100.0f + 10000.5f) - 10000;
    return h < 0 ? 0 : h;
}

static void tune_to(struct pg *g, int v, float midi)
{
    float t = lira_tune01_for(v, midi, (float)g->ex[2 + (v >> 2)] * 0.001f) * 1000.0f;
    int r = (int)(t + 0.5f), f = (int)((t - (float)r) * 100.0f + (t >= (float)r ? 0.5f : -0.5f));
    g->row[v] = (int16_t)(r < 0 ? 0 : r > 1000 ? 1000 : r);
    g->tfrac[v] = (int8_t)(f < -50 ? -50 : f > 50 ? 50 : f);
    g->s.vals[v] = -1;                                      /* (the engine takes the knob again, then the fraction) */
}

int lira_ui_tunepitch(int v)
{
    struct pool *p = pool();
    return p && v >= 0 && v < 8 ? tune_hund(&p->pg, v) : 0;
}

void lira_ui_tune_step(int v, int dir)                   /* STEP: the knob goes to the next note up or down */
{
    struct pool *p = pool();
    if (!p || v < 0 || v > 7)
        return;
    int h = tune_hund(&p->pg, v), n = h / 100;
    if (dir > 0)
        n += 1;
    else if (h % 100 == 0)
        n -= 1;
    tune_to(&p->pg, v, (float)n);
}

/* The free chord pitch (hundredths of a semitone): every value is reachable, and the knob only stands still for a moment at each exact note. The finger's travel
 * ("raw", the same 75 cents a pixel as ever) maps to the pitch with a flat spot of LIRA_STALL cents at each note: of every 110 raw cents, the first 10 are the note itself, the
 * other 100 run on from it by a cent each. So the notes lie 110 raw cents apart (a few hundredths of a pixel more per note), nothing is skipped or hidden, and at 0 cents
 * off the name shows, at +-1 cent it does not. */
#define LIRA_STALL 10
int lira_ui_pitch_stall(int r)                           /* raw finger position -> pitch */
{
    if (r < 0)
        return r;
    int k = r / (100 + LIRA_STALL), rem = r - k * (100 + LIRA_STALL);
    return k * 100 + (rem > LIRA_STALL ? rem - LIRA_STALL : 0);
}

int lira_ui_pitch_unstall(int h)                         /* pitch -> raw (on a note: the middle of its flat spot) */
{
    if (h < 0)
        return h;
    int k = h / 100, rem = h - k * 100;
    return k * (100 + LIRA_STALL) + (rem ? rem + LIRA_STALL : LIRA_STALL / 2);
}

/* An encoder click in FREE (chord mode): adds `delta` hundredths (range, step and display exactly as before). Only the catch is new: a click that reaches or crosses a note stops on it
 * (0 cents, the name shows) and the next LIRA_HOLD clicks in the same direction are absorbed there; a click the other way leaves at once, then every cent is reachable.
 * ml.raw[v] keeps the clicks still to absorb (sign = direction). */
#define LIRA_HOLD 2
void lira_ui_pitch_enc(int v, int delta)
{
    struct pool *p = pool();
    if (!p || v < 0 || v > 7 || !delta)
        return;
    int cur = lira_ui_pitch(v), up = delta > 0, hold = p->ml.raw[v];
    if (cur % 100 == 0 && hold && (hold > 0) == up) {          /* on the note, still holding in this direction */
        p->ml.raw[v] = (int16_t)(hold + (up ? -1 : 1));
        return;
    }
    p->ml.raw[v] = 0;
    int nh = cur + delta;
    if (up) {
        int n = (cur / 100 + 1) * 100;
        if (nh >= n) {
            nh = n;
            p->ml.raw[v] = LIRA_HOLD;
        }
    } else {
        int n = cur % 100 ? (cur / 100) * 100 : cur - 100;
        if (nh <= n && n >= 0) {
            nh = n;
            p->ml.raw[v] = -LIRA_HOLD;
        }
    }
    lira_ui_pitch_set(v, nh);
}

int lira_ui_tune_stuck(int v)                            /* (no hold any more: the name shows only when the value is exactly a note) */
{
    (void)v;
    return 0;
}

void lira_ui_tune_detent(int v)                          /* the knob (outside chord mode): a drag lands on a note when it is within 12 cents of one, as before n10 */
{
    struct pool *p = pool();
    if (!p || v < 0 || v > 7)
        return;
    int h = tune_hund(&p->pg, v), n = (h + 50) / 100, d = h - n * 100;
    if (d >= -12 && d <= 12)
        tune_to(&p->pg, v, (float)n);
}

/* a voice's pitch in hundredths of a semitone (note * 100 + cents) */
int lira_ui_pitch(int v)
{
    struct pool *p = pool();
    return p && v >= 0 && v < 8 ? p->pg.notes[v] * 100 + p->pg.fine[v] : 0;
}

void lira_ui_pitch_set(int v, int h)
{
    struct pool *p = pool();
    if (!p || v < 0 || v > 7)
        return;
    float lo, hi;
    lira_tune_range(v, &lo, &hi);                         /* all the way the oscillator goes (more than A1..A6) */
    if (hi > 127.0f)
        hi = 127.0f;                                      /* (notes are MIDI numbers in a byte) */
    int l100 = (int)(lo * 100.0f) + 1, h100 = (int)(hi * 100.0f) - 1;
    h = h < l100 ? l100 : h > h100 ? h100 : h;
    int n = (h + 5050) / 100 - 50;                        /* a rounded division that also holds below 0 */
    p->pg.notes[v] = (int8_t)n;
    p->pg.fine[v] = (int8_t)(h - n * 100);
    grec(&p->pg, 400 + v, h);
}

const char *lira_ui_space_name(void)
{
    struct pool *p = pool();
    return lira_space_name(p ? p->pg.space : 0);
}

int lira_ui_flats(void)                                    /* the page's notes are written with flats in flat keys */
{
    struct pool *p = pool();
    return p ? lira_flats_for(p->pg.space, p->pg.root) : 0;
}

/* The eight round buttons' LEDs show which voices are on, while the page is up. Each is one GPIO pin (the firmware has no colour or
   brightness for them): LedPin (0x080436b0) drives it, and a non-zero state byte in the LED table (12 bytes per LED, the byte at +8)
   keeps the stock software dimming away from it. The stock GUI resets all eight when the screen changes. */
void lira_leds(void)
{
    struct pool *p = pool();
    if (!p || !p->pg.btn_on)
        return;
    for (int i = 0; i < 8; i++) {
        int led = i;
        ((void (*)(void *, int, int))FN(0x080436b0))((void *)0x240021bcu, led, p->pg.want[i]);
        *(volatile uint8_t *)(0x24009a2cu + 12u * (unsigned)led + 8u) = 2;
    }
}

/* ---- recording onto a pad: the pad recorder's Rec Input list (parameter 0x9a, L+R / Left / Right / Resam) gains DRONE, LOOPER and SAMPLR.
   The recorder node only knows 0..3, so a new choice is stored as 3 (Resam) with the choice remembered here, and where the recorder's
   Resam path copies the master bus over its input bus (0x08062784) the chosen source's last block is written over it instead. The
   recorder runs ahead of the Out 1 stage in a block, so it gets the block before: a constant 256-frame delay. ---- */
extern const volatile uint8_t bb_host;                     /* src/looper_page.c: the image has the pages (patches/looper.py) and which ones (patches/hide_*.py) */
extern const volatile uint8_t bb_hide[4];

/* The sources the image offers after Resam: bit 0 DRONE, bit 1 LOOPER, bit 2 SAMPLR, each only when the page of that machine is in the image (a source nobody can
   play is not offered). The cave has no writable data, so the lists are constant, one per mask. L+R .. Resam are the stock four. */
static unsigned rec_mask(void)
{
    if (!bb_host)
        return 0;
    return (bb_hide[3] ? 0u : 1u) | (bb_hide[0] ? 0u : 2u) | (bb_hide[1] ? 0u : 4u);
}

static const char *const rec_tab[8][7] = {
    {"L+R", "Left", "Right", "Resam"},
    {"L+R", "Left", "Right", "Resam", "ELIRA"},
    {"L+R", "Left", "Right", "Resam", "BLOOP"},
    {"L+R", "Left", "Right", "Resam", "ELIRA", "BLOOP"},
    {"L+R", "Left", "Right", "Resam", "SMPLER"},
    {"L+R", "Left", "Right", "Resam", "ELIRA", "SMPLER"},
    {"L+R", "Left", "Right", "Resam", "BLOOP", "SMPLER"},
    {"L+R", "Left", "Right", "Resam", "ELIRA", "BLOOP", "SMPLER"},
};

void rec_input_register(void *table, int param, const char *label, const char *const *names, int count, const char *xml)
{
    (void)names;
    (void)count;
    unsigned m = rec_mask();
    fw_register_list(table, param, label, rec_tab[m], 4 + (int)(m & 1) + (int)(m >> 1 & 1) + (int)(m >> 2 & 1), xml);
}

int lira_rec_source(int v)                               /* the choice after Resam -> 1 DRONE, 2 LOOPER, 3 SAMPLR (0: none) */
{
    unsigned m = rec_mask();
    for (int k = 0; k < 3; k++)
        if ((m >> k & 1) && --v == 3)
            return k + 1;
    return 0;
}

int lira_rec_store(int v)                                  /* the stock node's value for a choice; remembers the new ones */
{
    struct pool *p = pool();
    if (p)
        p->pg.rec_src = (uint8_t)(v >= 4 ? lira_rec_source(v) : 0);
    return v >= 4 ? 3 : v;
}

static void rec_fill(void *bus);
void lira_rec_fill(void *bus)                              /* the recorder's input bus, just filled with the master copy */
{
    uint8_t was = CRASH_BC[BC_AUDIO];
    crash_bc(BC_AUDIO, BCA_RECFILL);
    rec_fill(bus);
    crash_bc(BC_AUDIO, was);
}

static void rec_fill(void *bus)
{
    struct pool *p = pool();
    if (!p || !p->pg.rec_src || p->pg.rec_src > 3)
        return;
    float *l = 0, *r = 0;
    int n = fw_buf_frames(bus);
    ((int (*)(void *, float **, float **))FN(0x0804d9c0))(bus, &l, &r);
    if (!l || n <= 0)
        return;
    if (n > 1024)
        n = 1024;
    const float (*src)[1024] = p->rec[p->pg.rec_src - 1];
    for (int i = 0; i < n; i++) {
        float a = src[0][i], b = src[1][i];                 /* never hand the recorder anything that is not a sane sample */
        a = a > 4.0f ? 4.0f : a < -4.0f ? -4.0f : a == a ? a : 0.0f;
        b = b > 4.0f ? 4.0f : b < -4.0f ? -4.0f : b == b ? b : 0.0f;
        l[i] = a;
        if (r)
            r[i] = b;
    }
}

void lira_rec_begin(const float *l, const float *r, int n)  /* before the looper adds its audio to the bus */
{
    struct pool *p = pool();
    if (!p)
        return;
    if (n > 1024)
        n = 1024;
    for (int i = 0; i < n; i++) {
        p->scr[0][i] = l[i];
        p->scr[1][i] = r[i];
    }
}

int lira_send_add(float *l, float *r, int n)             /* the drone's reverb send for this block, added to the looper's reverb sends; non-zero when there is one */
{
    struct pool *p = pool();
    if (!p || p->pg.tone[2] <= 0 || p->pg.off)
        return 0;
    if (n > 1024)
        n = 1024;
    const float rv = (float)p->pg.tone[2] * 0.001f;          /* (the block it made, rec[0], times the knob: no buffer of its own) */
    for (int i = 0; i < n; i++) {
        l[i] += p->rec[0][0][i] * rv;
        r[i] += p->rec[0][1][i] * rv;
    }
    return 1;
}

void lira_rec_end(int which, const float *l, const float *r, int n)    /* after it: what an engine added to the bus since lira_rec_begin (which: 1 the looper's tracks, 2 SAMPLR) */
{
    struct pool *p = pool();
    if (!p)
        return;
    if (n > 1024)
        n = 1024;
    for (int i = 0; i < n; i++) {
        p->rec[which][0][i] = l[i] - p->scr[0][i];
        p->rec[which][1][i] = r[i] - p->scr[1][i];
    }
}

void lira_rec_put(int which, const float *l, const float *r, int n)   /* an engine's block as it is (0: silence) */
{
    struct pool *p = pool();
    if (!p)
        return;
    if (n > 1024)
        n = 1024;
    for (int i = 0; i < n; i++) {
        p->rec[which][0][i] = l ? l[i] : 0.0f;
        p->rec[which][1][i] = r ? r[i] : 0.0f;
    }
}

/* ---- saving: the synth's settings go into bbmod.bin next to the project's settings.tml, written when the project is saved and read
   when it is loaded. Both run in the file task (the firmware's preset queue handlers at 0x080930ce / 0x080930e0 are hooked), which
   is the only task that may use the SD card. FatFs is plain: f_open 0x08086534, f_write 0x08086a06, f_read 0x08086866, f_close 0x08086d76. ---- */
#define FF_OPEN  ((int (*)(void *, const char *, unsigned))FN(0x08086534))
#define FF_WRITE ((int (*)(void *, const void *, unsigned, unsigned *))FN(0x08086a06))
#define FF_READ  ((int (*)(void *, void *, unsigned, unsigned *))FN(0x08086866))
#define FF_CLOSE ((int (*)(void *))FN(0x08086d76))
#define BLOB_MAGIC 0x444e5238u                           /* "8RND" */

struct blob {
    uint32_t magic;
    uint16_t ver, nctl;
    int16_t side[NPADS][NCTL];                           /* every pad position's controls */
    int16_t row[NCTL];                                   /* the page's controls */
    int16_t mod[4], level, ex[18];
    uint8_t touch[4], src[4];
    int8_t notes[8], fine[8];                            /* the chord voices' notes and cents */
    uint8_t misc[21];                                    /* chord on, space, root, register, span, just, wave, ext source, seed, rec source, LFO shape / combine / link / delay source */
    uint8_t pad_[2];
    uint32_t crc;
};
struct blob_tail {                                       /* after the blob: the TONE tab (older files end before it and keep the defaults) */
    uint32_t magic;                                      /* "TON1" */
    int16_t tone[4];
    uint32_t crc;
};
#define TAIL_MAGIC 0x314e4f54u
#define TAIL_SIZE2 12u                                   /* (3.1.AC / AD files had a second tail of 12 bytes after this one: ignored) */
struct env_tail {                                        /* after the tail: the ENV tab (build 95; older files end before it and keep the defaults) */
    uint32_t magic;                                      /* "ENV1" */
    int16_t env[4], vel_amt;
    uint8_t vel_src, vel_to;
    uint32_t crc;
};
#define ENV_MAGIC 0x31564e45u
_Static_assert(sizeof(struct env_tail) != TAIL_SIZE2, "the ENV tail must be told apart from the old second tail by its size");
_Static_assert(sizeof(struct blob) + sizeof(struct blob_tail) + sizeof(struct env_tail) <= 1280, "the settings file must fit the pool's buffer");

static uint32_t env_crc(const struct env_tail *e)
{
    uint32_t h = ENV_MAGIC ^ 0x9e3779b9u;
    const uint8_t *q = (const uint8_t *)e + 4;
    for (unsigned i = 0; i < sizeof *e - 8; i++)
        h = (h ^ q[i]) * 16777619u;
    return h;
}

static uint32_t blob_crc(const struct blob *b)
{
    uint32_t h = 2166136261u;
    const uint8_t *q = (const uint8_t *)b;
    for (unsigned i = 0; i < sizeof *b - 4; i++)
        h = (h ^ q[i]) * 16777619u;
    return h;
}

/* One file out, with its own result: 0 ok, else why not: 1..19 the open's FatFs error (1 disk error, 3 not ready, 4 no file, 5 no path, 6 bad name, 7 denied, 9 bad object,
 * 11 not enabled, 12 no file system ...), 20 + the write's error, 40 a short write, 60 + the close's error. The name is tried as it is (the task's current directory: the
 * project's folder when one is open, as the stock settings.tml), then at the card's root ("0:/" + name) when that did not open: a save that works somewhere beats FAILED. */
#define CHUNK 256u

static int put_try(struct pool *p, const char *path, const void *buf, unsigned n)
{
    for (unsigned i = 0; i < sizeof p->fil / 4; i++)
        p->fil[i] = 0;
    int rc = FF_OPEN(p->fil, path, 0x0au);
    if (rc != 0)
        return rc < 19 ? rc : 19;
    unsigned bw = 0;
    int rw = 0;
    for (unsigned off = 0; off < n && !rw; off += CHUNK) {   /* (never more than 511 bytes a call: FatFs hands a whole-sector part of a bigger write straight from OUR buffer to the card driver,
                                                                and the stock code, MCL's SD layer and this one all stay below that: the driver is only safe with FatFs' own buffers) */
        unsigned want = n - off < CHUNK ? n - off : CHUNK, w1 = 0;
        rw = FF_WRITE(p->fil, (const uint8_t *)buf + off, want, &w1);
        bw += w1;
    }
    int rcl = FF_CLOSE(p->fil);
    int code = rw ? 20 + (rw < 19 ? rw : 19) : bw != n ? 40 : rcl ? 60 + (rcl < 19 ? rcl : 19) : 0;
    if (code)
        return code;
    for (unsigned i = 0; i < sizeof p->fil / 4; i++)
        p->fil[i] = 0;
    if (FF_OPEN(p->fil, path, 1u) != 0)
        return 42;
    uint8_t chk[96];                                         /* (in small pieces on the task's stack: the pool's scratch buffers belong to the audio task) */
    int bad = 0;
    for (unsigned off = 0; off < n && !bad; off += sizeof chk) {
        unsigned want = n - off < sizeof chk ? n - off : (unsigned)sizeof chk, br = 0;
        int rr = FF_READ(p->fil, chk, want, &br);
        if (rr != 0 || br != want)
            bad = 41;
        for (unsigned i = 0; !bad && i < want; i++)
            if (chk[i] != ((const uint8_t *)buf)[off + i])
                bad = 41;
    }
    FF_CLOSE(p->fil);
    if (bad)
        return bad;
    return 0;
}

/* The stock SD driver fails now and then under load (FR_DISK_ERR from one transfer, or a card that is not ready for a moment), as MCL's card layer found: there the answer is
 * to try again about a millisecond later with the file opened afresh. Every step of a save (open, each write, close, the read-back) is part of put_try, and any failure
 * that is not a permanent one (no path / no file / bad name / denied / no file system) starts the whole file again, up to 4 tries; only then is the code reported. */
#define DWT_CYC (*(volatile uint32_t *)0xe0001004u)
static void sd_settle(void)                              /* ~1 ms (the cycle counter, bounded so that a stopped counter cannot hang the task) */
{
    uint32_t t0 = DWT_CYC;
    for (unsigned i = 0; i < 60000u && DWT_CYC - t0 < 400000u; i++)
        __asm volatile("nop");
}

static int sd_transient(int rc)
{
    return rc == 1 || rc == 2 || rc == 3 || rc == 9 || rc >= 20;
}

static int put_one(struct pool *p, const char *path, const void *buf, unsigned n)
{
    int rc = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        rc = put_try(p, path, buf, n);
        if (rc == 0 || !sd_transient(rc))
            break;
        p->ml.sretry++;
        sd_settle();
    }
    return rc;
}

/* The file is written twice: under its name (the task's current directory: the project's folder while one is open) and at the card's root ("last saved" copy, which is what
 * a load finds when the directory it runs in is not the one the save ran in, e.g. at boot before a project is chosen). Each copy is read back and compared. The result is 0 when at
 * least one of them is on the card, else the first one's code; sroot says only the root copy made it. */
static int put_file(struct pool *p, const char *name, const char *root_name, const void *buf, unsigned n)
{
    int c0 = put_one(p, name, buf, n), c1 = put_one(p, root_name, buf, n);
    if (c0 == 0 || c1 == 0) {
        if (c0 != 0)
            p->ml.sroot = 1;
        return 0;
    }
    return c0;
}

static void lira_save_(void);
void lira_save(void)
{
    crash_bc(BC_FILE, BCF_SAVE);
    lira_save_();
    crash_bc(BC_FILE, 0);
}

static void gen_save(struct pool *p);
/* One file in: the name as it is (the task's current directory), then at the card's root. 0 ok (br = bytes read); 4 / 5 no such file or path at either; else the open's or the
 * read's FatFs error (a card that is not ready yet: the caller may try again later). */
static int get_file1(struct pool *p, const char *name, const char *root_name, void *buf, unsigned n, unsigned *got)
{
    int code = 4;
    for (int attempt = 0; attempt < 2; attempt++) {
        for (unsigned i = 0; i < sizeof p->fil / 4; i++)
            p->fil[i] = 0;
        int rc = FF_OPEN(p->fil, attempt ? root_name : name, 1u);
        if (rc != 0) {
            if (rc != 4 && rc != 5)
                code = rc;                                   /* (not just "no such file": not ready ...) */
            continue;
        }
        unsigned br = 0;
        int rr = 0;
        for (unsigned off = 0; off < n && !rr; off += CHUNK) {                 /* (in pieces below 512 bytes, see put_one) */
            unsigned want = n - off < CHUNK ? n - off : CHUNK, r1 = 0;
            rr = FF_READ(p->fil, (uint8_t *)buf + off, want, &r1);
            br += r1;
            if (r1 < want)
                break;
        }
        FF_CLOSE(p->fil);
        if (rr != 0)
            return 20 + rr;
        *got = br;
        return 0;
    }
    return code;
}

static int get_file(struct pool *p, const char *name, const char *root_name, void *buf, unsigned n, unsigned *got)
{
    int rc = 4;
    for (int attempt = 0; attempt < 4; attempt++) {          /* (the same retries as a save: a disk error or a card not ready is tried again ~1 ms later) */
        rc = get_file1(p, name, root_name, buf, n, got);
        if (rc == 0 || !sd_transient(rc))
            break;
        p->ml.sretry++;
        sd_settle();
    }
    return rc;
}

static int gen_load(struct pool *p);

static void lira_save_(void)
{
    struct pool *p = pool();
    if (!p)
        return;
    struct pg *g = &p->pg;
    struct blob *b = (struct blob *)p->blob;
    b->magic = BLOB_MAGIC;
    b->ver = 3;
    b->nctl = NCTL;
    for (int k = 0; k < NPADS; k++)
        for (int i = 0; i < NCTL; i++)
            b->side[k][i] = p->side[k][i];
    for (int i = 0; i < NCTL; i++)
        b->row[i] = g->row[i];
    for (int i = 0; i < 4; i++) {
        b->mod[i] = g->mod[i];
        b->touch[i] = g->touch[i];
        b->src[i] = g->src[i];
    }
    b->level = g->level;
    for (int i = 0; i < 18; i++)
        b->ex[i] = g->ex[i];
    b->misc[0] = g->chord_on;
    b->misc[1] = g->space;
    b->misc[2] = g->root;
    b->misc[3] = g->oct;
    b->misc[4] = g->range;
    b->misc[5] = g->just;
    b->misc[6] = g->wave;
    b->misc[7] = g->ext_src;
    b->misc[8] = g->seed;
    b->misc[9] = g->rec_src;
    for (int i = 0; i < 4; i++)
        b->misc[10 + i] = g->lfo[i];
    b->misc[14] = g->free_enc;
    for (int i = 0; i < 4; i++)
        b->misc[15 + i] = g->sync[i];
    b->misc[19] = g->btn_on;
    b->misc[20] = g->glen_i;
    for (int i = 0; i < 8; i++) {
        b->fine[i] = g->fine[i];
        b->notes[i] = g->notes[i];
    }
    b->pad_[0] = b->pad_[1] = 0;
    b->crc = blob_crc(b);
    for (unsigned i = 0; i < sizeof p->fil / 4; i++)
        p->fil[i] = 0;
    struct blob_tail *tl = (struct blob_tail *)(p->blob + sizeof *b);
    tl->magic = TAIL_MAGIC;
    for (int i = 0; i < 4; i++)
        tl->tone[i] = i < 3 ? g->tone[i] : 0;                /* (the tail still has four slots: the ones 3.1.AC / AD files filled) */
    tl->crc = TAIL_MAGIC ^ 0x9e3779b9u;
    for (int i = 0; i < 4; i++)
        tl->crc = (tl->crc ^ (uint16_t)tl->tone[i]) * 16777619u;
    struct env_tail *et = (struct env_tail *)(p->blob + sizeof *b + sizeof *tl);
    et->magic = ENV_MAGIC;
    for (int i = 0; i < 4; i++)
        et->env[i] = g->env[i];
    et->vel_amt = g->vel_amt;
    et->vel_src = g->vel_src;
    et->vel_to = g->vel_to;
    et->crc = env_crc(et);
    p->ml.sroot = 0;
    p->ml.scm = (uint8_t)put_file(p, "bbmod.bin", "0:/bbmod.bin", b, sizeof *b + sizeof *tl + sizeof *et);
    gen_save(p);                                           /* (written whatever became of bbmod.bin: one failure does not hide the other) */
    p->ml.sok = p->ml.scm == 0 && p->ml.scg == 0;
}

static void lira_load_(void);
void lira_load(void)
{
    crash_bc(BC_FILE, BCF_LOAD);
    lira_load_();
    crash_bc(BC_FILE, 0);
}

static void lira_load_(void)
{
    struct pool *p = pool();
    if (!p)
        return;
    struct blob *b = (struct blob *)p->blob;
    gen_load(p);                                             /* (the general file, if it has not come yet) */
    unsigned br = 0;
    int rc = get_file(p, "bbmod.bin", "0:/bbmod.bin", b, sizeof *b + sizeof(struct blob_tail) + sizeof(struct env_tail), &br);
    const struct blob_tail *tl = (const struct blob_tail *)(p->blob + sizeof *b);
    const struct env_tail *et = (const struct env_tail *)(p->blob + sizeof *b + sizeof *tl);
    int has_env = br == sizeof *b + sizeof *tl + sizeof *et;
    int has_tail = br == sizeof *b + sizeof *tl || br == sizeof *b + sizeof *tl + TAIL_SIZE2 || has_env;
    if (rc != 0 || (br != sizeof *b && !has_tail) || b->magic != BLOB_MAGIC || b->ver != 3 || b->nctl != NCTL || b->crc != blob_crc(b))
        return;
    struct pg *g = &p->pg;
    for (int k = 0; k < NPADS; k++)
        for (int i = 0; i < NCTL; i++)
            p->side[k][i] = b->side[k][i];
    for (int i = 0; i < NCTL; i++)
        g->row[i] = b->row[i];
    for (int i = 0; i < 4; i++) {
        g->mod[i] = b->mod[i];
        g->touch[i] = (uint8_t)(b->touch[i] > 2 ? 1 : b->touch[i]);
        g->src[i] = (uint8_t)(b->src[i] < 9 ? b->src[i] : 0);
    }
    for (int i = 0; i < 8; i++)
        g->tfrac[i] = 0;
    g->level = b->level;
    for (int i = 0; i < 18; i++)
        g->ex[i] = b->ex[i] < 0 ? 0 : b->ex[i] > 1000 ? 1000 : b->ex[i];
    if (has_tail && tl->magic == TAIL_MAGIC) {
        uint32_t h = TAIL_MAGIC ^ 0x9e3779b9u;
        for (int i = 0; i < 4; i++)
            h = (h ^ (uint16_t)tl->tone[i]) * 16777619u;
        if (h == tl->crc)
            for (int i = 0; i < 3; i++)
                g->tone[i] = tl->tone[i] < 0 ? 0 : tl->tone[i] > 1000 ? 1000 : tl->tone[i];
    }
    env_defaults(g);
    if (has_env && et->magic == ENV_MAGIC && et->crc == env_crc(et)) {
        for (int i = 0; i < 4; i++)
            g->env[i] = (int16_t)(et->env[i] < 0 ? 0 : et->env[i] > 1000 ? 1000 : et->env[i]);
        g->vel_amt = (int16_t)(et->vel_amt < 0 ? 0 : et->vel_amt > 1000 ? 1000 : et->vel_amt);
        g->vel_src = et->vel_src > 3 ? 0 : et->vel_src;               /* (files before n15: 0 / 1 = STEADY / TOUCH; the old OFF is the new STEADY) */
        g->vel_to = 1;                                                /* (older files saved SOUND / BOTH here: velocity is the volume only now) */
    }
    g->chord_on = b->misc[0] & 1;
    g->space = (uint8_t)(b->misc[1] < lira_space_count() ? b->misc[1] : 0);
    g->root = (uint8_t)(b->misc[2] % 12);
    g->oct = (uint8_t)(b->misc[3] & 3);
    g->range = (uint8_t)(b->misc[4] < 1 || b->misc[4] > 4 ? 3 : b->misc[4]);
    g->just = b->misc[5] & 1;
    g->wave = b->misc[6] & 1;
    g->ext_src = (uint8_t)(b->misc[7] % 3);
    g->seed = b->misc[8];
    g->rec_src = b->misc[9] > 3 ? 0 : b->misc[9];
    g->lfo[0] = b->misc[10] & 1;
    g->lfo[1] = b->misc[11] & 1;
    g->lfo[2] = b->misc[12] & 1;
    g->lfo[3] = (uint8_t)(b->misc[13] % 3);
    g->free_enc = b->misc[14] & 1;
    for (int i = 0; i < 4; i++)
        g->sync[i] = (uint8_t)(b->misc[15 + i] < 12 ? b->misc[15 + i] : 0);
    g->btn_on = b->misc[19] & 1;
    g->ex[0] = g->ex[1] = 0;                                 /* Hold is gone from the screen: a saved value would drone with no way to stop it */
    g->glen_i = (uint8_t)(b->misc[20] & 3);
    revoice(g);
    int ok = 1;
    for (int i = 0; i < 8; i++)
        ok &= b->notes[i] >= 33 && b->notes[i] <= 93 && b->fine[i] >= -50 && b->fine[i] <= 49;
    for (int i = 0; ok && i < 8; i++) {                      /* the voices as they were left (notes moved by hand included) */
        g->notes[i] = b->notes[i];
        g->fine[i] = b->fine[i];
    }
    for (int i = 0; i < NCTL; i++)
        g->s.vals[i] = -1;                                   /* the engine takes them all again */
}

/* ---- the general settings file, bbgen.bin (root of the card; the project's own settings stay in bbmod.bin): what belongs to the machines, not to a
 * project. MIDI learn's mappings, the Looper's options, Trigger2MIDI's two inputs (settings, switches, ports). Written whenever a project is saved (the
 * file task), read once after boot, at the first project load (the stock firmware loads the last project at start-up), so every project sees the same.
 * The Tools settings (clock out, mono input, outputs, filters) are stock settings and travel in settings.tml. ---- */
#define GEN_MAGIC 0x4e454738u                            /* "8GEN" */
struct gen {
    uint32_t magic;
    uint16_t ver, size;
    float lopt[LOOPER_OPTS];
    struct mlearn ml;
    t2m_params tp[T2M_INPUTS];
    uint8_t ton[T2M_INPUTS], tport[T2M_INPUTS], has_t2m, _r;
    uint32_t crc;
};
_Static_assert(sizeof(struct gen) <= 1280, "the general file must fit the pool's buffer");

static uint32_t gen_crc(const struct gen *g)
{
    uint32_t h = 2166136261u;
    const uint8_t *q = (const uint8_t *)g;
    for (unsigned i = 0; i < sizeof *g - 4; i++)
        h = (h ^ q[i]) * 16777619u;
    return h;
}

static void gen_copy(void *d, const void *s, unsigned n)    /* (no memcpy in the cave) */
{
    for (unsigned i = 0; i < n; i++)
        ((volatile uint8_t *)d)[i] = ((const volatile uint8_t *)s)[i];
}

static void gen_save(struct pool *p)
{
    struct gen *g = (struct gen *)p->blob;
    for (unsigned i = 0; i < sizeof *g; i++)
        ((uint8_t *)g)[i] = 0;
    g->magic = GEN_MAGIC;
    g->ver = 1;
    g->size = (uint16_t)sizeof *g;
    for (int i = 0; i < LOOPER_OPTS; i++)
        g->lopt[i] = looper_get_opt(i);
    gen_copy(&g->ml, &p->ml, sizeof g->ml);
    g->ml.on = 0;
    g->ml.target = 0xffff;
    const struct t2m_mem *t = t2m_mem();
    if (t) {
        g->has_t2m = 1;
        for (int k = 0; k < T2M_INPUTS; k++) {
            gen_copy(&g->tp[k], &t->p[k], sizeof g->tp[k]);
            g->ton[k] = t->on[k];
            g->tport[k] = t->port[k];
        }
    }
    g->crc = gen_crc(g);
    p->ml.scg = (uint8_t)put_file(p, "bbgen.bin", "0:/bbgen.bin", g, sizeof *g);
}

/* The general file, once after boot: tried from the card task's passes (lira_save_service) and by the project load. Returns 1 when it is settled (loaded, or no file there, or
 * a file that does not check), 0 when the card was not ready and it should be tried again. */
static int gen_load(struct pool *p)
{
    if (p->gen_loaded)
        return 1;
    struct gen *g = (struct gen *)p->blob;
    unsigned br = 0;
    int rc = get_file(p, "bbgen.bin", "0:/bbgen.bin", g, sizeof *g, &br);
    if (rc != 0 && rc != 4 && rc != 5)
        return 0;                                            /* (not ready: later) */
    p->gen_loaded = 1;
    if (rc != 0 || br != sizeof *g || g->magic != GEN_MAGIC || g->ver != 1 || g->size != sizeof *g || g->crc != gen_crc(g))
        return 1;
    for (int i = 0; i < LOOPER_OPTS; i++)
        looper_set_opt(i, g->lopt[i]);
    p->ml.n = g->ml.n > ML_MAX ? 0 : g->ml.n;
    for (int i = 0; i < p->ml.n; i++)
        p->ml.m[i] = g->ml.m[i];
    struct t2m_mem *t = t2m_mem();
    if (t && g->has_t2m) {
        for (int k = 0; k < T2M_INPUTS; k++) {
            gen_copy(&t->p[k], &g->tp[k], sizeof g->tp[k]);
            t->on[k] = g->ton[k] & 1;
            t->port[k] = g->tport[k] & 7;
            if (g->tp[k].scan_ms > 0.f)
                t->scan_saved[k] = g->tp[k].scan_ms;
        }
    }
    return 1;
}

/* ---- SAVE TO PROJECT: a button on the pages (DRONE-8's footer, SAMPLR's footer, the Looper's SETUP page) asks for the same write the project save does (bbmod.bin and
 * bbgen.bin), without going through the stock SD menu. It runs in the stock streamer task (the one task that uses the card): the idle pass of its loop calls the
 * stock preset poll (0x08092f5c, call at 0x080744d8) between taking and giving its lock; that call is wrapped here, so a stock save / load being handled is never
 * overlapped (one task, one command at a time) and the file calls are made exactly where the stock ones are. The page only sets a flag; the result comes back as a state
 * the button shows (SAVING, SAVED, FAILED for 2 s). ---- */
#define SAVE_TIMEOUT 1125                                  /* audio blocks (6 s) */
#define SAVE_SHOW 375                                      /* audio blocks (2 s) */
typedef void (*preset_poll_fn)(void *mgr);
#define stock_preset_poll ((preset_poll_fn)0x08092f5du)

/* op 0: ask for a save (ignored while one waits); 1: the state to show: 0 SAVE, 1 SAVING, 2 SAVED, 3 FAILED (the last two for 2 s, then 0); 2: the reasons (bbmod.bin | bbgen.bin << 8) */
int lira_ui_save(int op)
{
    struct pool *p = pool();
    if (!p)
        return op == 0 ? 0 : 3;
    struct mlearn *m = &p->ml;
    if (op == 0) {
        if (m->sstate != 1) {
            m->sstate = 1;
            m->sreq = 1;
            m->st_t = (uint16_t)looper_ticks();
        }
        return 1;
    }
    if (op == 3)
        return m->sretry;                                  /* disk errors got over by trying again */
    if (op == 2)
        return m->scm | m->scg << 8;                       /* the reasons shown after FAILED (bbmod.bin, bbgen.bin) */
    if (m->sstate == 1 && (uint16_t)((uint16_t)looper_ticks() - m->st_t) >= SAVE_TIMEOUT) {      /* the task never came for it (no idle pass in 6 s): FAILED, code 99 */
        m->sstate = 3;
        m->scm = m->scg = 99;
        m->st_t = (uint16_t)looper_ticks();
    }
    if (m->sstate >= 2 && (uint16_t)((uint16_t)looper_ticks() - m->st_t) >= SAVE_SHOW)
        m->sstate = 0;
    return m->sstate;
}

/* Run from the stock streamer task at its three places (the loop's top, the end of its inner work loop, its idle pass): a page's save request, and, until it has
 * happened, the general file's load after boot (tried once a second while the card is not ready, at most 40 times). */
void lira_save_service(void)
{
    struct pool *p = pool();
    if (!p)
        return;
    screenrec_service(&p->sr);
    if (p->ml.sreq) {
        p->ml.sreq = 0;
        crash_bc(BC_FILE, BCF_SAVE);
        lira_save_();
        crash_bc(BC_FILE, 0);
        p->ml.st_t = (uint16_t)looper_ticks();
        p->ml.sstate = p->ml.sok ? 2 : 3;
    } else if (!p->gen_loaded && p->ml.gl_n < 40 && (uint16_t)((uint16_t)looper_ticks() - p->ml.gl_t) >= 188) {
        p->ml.gl_t = (uint16_t)looper_ticks();
        p->ml.gl_n++;
        crash_bc(BC_FILE, BCF_LOAD);
        gen_load(p);
        crash_bc(BC_FILE, 0);
    }
}

void lira_file_poll(void *mgr)                             /* the idle pass's call of the stock preset poll */
{
    lira_save_service();
    stock_preset_poll(mgr);
}

/* The streamer loop's top (the call of the stock queue take, 0x080743e8) and the end of its inner work loop (the stock preset poll, 0x0807443e): the same two places MCL's
 * card requests are served from (patches/mclsd.py; the inner loop runs without a break while samples stream, so the top and the idle pass are not reached for long stretches:
 * a save asked while voices played took 6 s or more). When the MCL blob's hooks are in the image they are called after ours (patches/mclsd.py sets these two addresses). */
const volatile uint32_t lira_sd_next_top = 0x08088757u;
const volatile uint32_t lira_sd_next_inner = 0x08092f5du;

uint32_t lira_sd_top(uint32_t queue, uint32_t item, uint32_t ticks, uint32_t peek)
{
    lira_save_service();
    return ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))lira_sd_next_top)(queue, item, ticks, peek);
}

void lira_sd_inner(void *obj)
{
    lira_save_service();
    ((void (*)(void *))lira_sd_next_inner)(obj);
}
