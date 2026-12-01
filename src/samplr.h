/* SAMPLR: a sample played from the touch screen (waveform, slicer, tape, arpeggiator, granular). The state lives in the looper's
 * spare effect memory block 9 (looper_scratch(9)); samplr_run mixes the voices into the Out 1 bus after the looper. */
#pragma once
#include <stdint.h>

#define SM_COLS   150            /* waveform overview columns */
#define SM_VOICES 4              /* one per finger */
#define SM_ARPV   4              /* voices of the arpeggiator's own notes (after the fingers') */
#define SM_LAYERS 3              /* gesture overdub layers */
#define SM_LFING  4              /* fingers per layer */
#define SM_TAIL   64             /* frames kept of a track's last block (1.3 ms): the emergency fade plays them backwards */
#define SM_LATV   8              /* voices for latched slice loops (not tied to a finger) */
#define SM_LTBASE (SM_VOICES + SM_ARPV)
#define SM_LBASE  (SM_LTBASE + SM_LATV)
#define SM_NV     (SM_LBASE + SM_LAYERS * SM_LFING)
#define SM_EVENTS 800            /* gesture events per layer */
#define SM_TRACKS 6              /* tracks: each its own sample, mode, settings and gesture layers */
#define SM_GRAINS 6              /* per finger */
#define SM_SPOTS  8              /* arpeggiator spots */
#define SM_CUTS   64             /* slice points: up to 64 slices */
#define SM_OWIN   2048           /* transient search windows */
#define SM_PADS   16
#define SM_LIVE   0x300          /* the sample id of the LIVE source: the input as it comes, the last 5.9 s (looper.c claims its 36 pool entries) */
#define SM_LIVE_LEN 450000       /* its length on the screen, frames (9.4 s): 150 columns of SM_LIVE_BIN; at most (SM_LIVE_NB - 1) * 8192 */
#define SM_LIVE_BIN 3000
#define SM_LIVE_NB  56           /* the buffer's blocks of 8192 frames (looper.c claims this many pool entries) */

enum { SM_SLICER, SM_TAPE, SM_ARP, SM_GRAIN, SM_LOOP, SM_MODES };
enum { SM_PAT_UP, SM_PAT_DOWN, SM_PAT_UPDN, SM_PAT_RND, SM_PAT_ORDER, SM_PATS };

struct smspot {
    int32_t pos;
    int8_t st;
    uint8_t used, owner, vol;               /* owner: the finger holding it, or 0xff once latched; vol: from the finger's height */
    int32_t end;                            /* with SNAP: the end of its slice (a note never runs into the next slice), else 0 */
};

struct smgrain {
    int32_t ip, age, len, delay;
    float frac, rate, gl, gr;
    uint8_t on, cont, _p[2];                /* cont: the envelope shape */
};

struct smvoice {
    volatile uint32_t cmd, seen;            /* trigger sequence: the GUI task bumps cmd after writing the c_ fields */
    int32_t c_pos, c_start, c_end;
    float c_rate, c_gain, c_q;              /* c_q: start on the next grid line of this many beats (0 = at once) */
    int32_t lk;                             /* the grid line a repeating slice started on: slices that started on the same line are one group (they sound together) */
    float c_rep, rep;                       /* rep: restart the slice on every grid line of this many beats while held (0 = no) */
    uint8_t c_loop, c_gate, held, rel;
    uint8_t on, loop, slice, vmode, c_mode, owner, _w[2];   /* vmode: the mode that played it; c_mode: ... that triggered it; owner: for a latched loop, 0 = played live, else the gesture layer + 1 */
    int32_t ipos, start, end;
    int32_t vs, ve;                         /* LIVE: the slice as the screen has it (start, end), what a repeating slice goes back to; ipos / start / end are the buffer's own */
    float frac, rate, gain, env;            /* rate and gain are rewritten live by the GUI (tape) */
    float rate_s, g_prev;                   /* the rate the audio follows (slewed), the gain at the end of the last block (ramped to the new one) */
    int32_t wait, c_wait;                         /* frames into the block where the note starts */
    /* arpeggiator: the spot this finger holds (-1 none) */
    int8_t a_sp;
    uint8_t _a[3];
    /* granular cloud */
    uint8_t g_on;
    uint8_t gcnt, _g[2];                    /* grains sounding (kept by grain_spawn and grains(): nothing scans for them) */
    int32_t g_centre, g_size;
    float g_acc, g_warp, g_warp2, g_env;     /* g_warp: smooth random walk of the scan / pan (WARP spray); g_env: the cloud's own attack / release (it keeps spawning while it fades) */
    uint8_t g_seq, _gs[3];                  /* step of the pitch pattern */
    struct smgrain g[SM_GRAINS];
};

/* Gesture recorder: touch events of one layer, time in 64-frame units from the loop start. w = kind (2 bits) | finger (2) | mode (2) | fx (10) | fy (10) | latch (1). */
struct smev {
    uint16_t t, _p;
    uint32_t w;
};

struct smgest {                              /* a track's events: after its state in a block of its own (track 0: effect block 10) */
    uint16_t n[SM_LAYERS], _p;
    struct smev ev[SM_LAYERS][SM_EVENTS];
};

struct smfilt {                             /* a track's filter: two state-variable stages (the looper's filter), see looper_filter() */
    float g, r2, drive, mix;
    float s[2][2][2];                       /* stage, channel, s1 / s2 */
    uint8_t mode, _m[3];
};

struct sm {
    uint32_t magic;
    uint8_t mode, gate, nslice, npads;
    uint8_t sel, ov_ok, mono;
    uint8_t dbg[3];                         /* pads with rec[8] set, with an id, with a live sample */
    uint8_t pad_row[SM_PADS], pad_col[SM_PADS];
    uint16_t pad_id[SM_PADS];
    int32_t id, len, hz;
    float ratio, vol;
    uint32_t ov_t;
    int16_t fx0[SM_NV];                     /* where each finger went down (tape, slice points) */
    uint8_t qi, div, pat, latchm, atk, rel;  /* quantize (0 off, 1 1/4, 2 1/8, 3 1/16; in ARP: snap to slices), arp / grain rate, arp pattern, hold (a bit per mode), attack / release choice */
    uint8_t rev, seqm, sq_on, sq_idx;       /* REVERSE (every mode); SLICER SEQ: 0 off, 1 slice after slice, 2 one slice per grid step; running; the slice to play next */
    uint8_t sq_alt, sq_lat;
    int8_t sq_dir, sq_id, sq_st;            /* the voice alternator, started latched, the direction (up-down), the finger that plays it, its pitch */
    int32_t sq_left;                        /* frames until the playing sequence note ends (natural mode) */
    float sq_gain;
    uint8_t g_sz, g_dry;                    /* GRAIN: grain size scale (0 as the finger says, 1 a quarter, 2 a sixteenth), the normal loop under the grains (0 off, 1 25 %, 2 50 %, 3 100 %) */
    int32_t dry_pos;                        /* GRAIN: where that loop is */
    float dry_env, dry_frac;
    uint8_t g_cont, g_warpmode, g_ppat;     /* GRAIN: envelope contour (sine, down ramp, up ramp, flat), spray type (0 random, 1 warp), pitch pattern (0 off, 1..4 a scale) */
    int8_t g_drift;                         /* GRAIN: scan speed -8..8 (x 1/4 of real time; 0 = the cloud stays where it is) */
    uint8_t gfree, a_last, sp_next, loopm;  /* loopm: SLICER loops its slice while held (or latched) */     /* grain rate free (grains per second) instead of the grid; the spot played last; next spot to replace */
    uint16_t a_step, _q2;
    float scat, sph, dens;                  /* grain scatter 0..1; free-running phase in frames; free grain density per second */
    uint32_t tick, pf_t;
    uint32_t t_last, t_sum, t_psum, t_pmax, t_per; /* cycle counter at the last run; cycles spent in this report, the block periods summed, the longest run */
    uint8_t n_voices, n_grains;             /* playing now (for the readout) */
    uint16_t t_n, t_peak, t_avg_shown, t_peak_shown, load;   /* load: the last block alone */
    uint32_t auto_t;                        /* when AUTO last ran */
    uint8_t auto_found, _a2[3];   /* load of samplr_run in per mille of the block period */                    /* blocks run; when the last load was asked for */
    struct smspot spot[SM_SPOTS];
    uint32_t rnd;
    int16_t kacc[4];                        /* knob counts not yet turned into a step */
    struct smgest *gest;
    int32_t g_len, g_pos;                   /* gesture loop length and position, frames (g_pos < 0: the loop starts that many frames into this block) */
    uint8_t g_bars, g_run, g_armed, g_layers;   /* bars (1 2 4 8); the timeline runs; waiting for: 1 a bar line to record the first layer, 2 the loop start to record the next, 3 a bar line to play */
    int8_t g_rec;                           /* the layer being recorded (-1 none) */
    uint8_t g_lmode[SM_LAYERS], g_ldown[SM_LAYERS];
    uint16_t g_rp[SM_LAYERS], g_lastmv[SM_VOICES];
    int16_t lfx[SM_VOICES], lfy[SM_VOICES]; /* where each live finger last was (a take can start with fingers already down) */
    uint16_t filled;                        /* overview columns complete */
    uint8_t ofill[SM_COLS];
    float omn[SM_COLS], omx[SM_COLS];
    int8_t ov[2][SM_COLS];                  /* per column: lowest and highest sample, -127..127 */
    struct smvoice v[SM_NV];
    int32_t cut[SM_CUTS + 1];               /* slice i = frames cut[i] .. cut[i + 1] */
    int8_t drag[SM_NV];                 /* finger -> the slice point it moves (-1 none; 100: the press removed a latched spot, ignore the finger) */
    uint8_t dmoved[SM_NV];              /* the dragged point moved (else a tap on it deletes it) */
    int8_t trans;                           /* transpose, semitones -48..48 */
    uint8_t ypit;                           /* bit per mode: finger height = pitch */
    uint8_t _t[2];
    int32_t lp_a, lp_b;                     /* LOOP: the loop window, frames */
    int8_t fx_f;                            /* FX: filter -100..100 (0 off, left low pass, right high pass) */
    uint8_t fx_r, fx_sd, fx_sr;             /* resonance 0..100 (50 = flat), delay send, reverb send 0..100 */
    float g_res;                            /* the fraction of a frame the loop length carries from pass to pass */
    float peak;                             /* the track's output level, for the meter */
    struct smfilt flt;
    uint8_t iq, _iq[3];                     /* interpolation: 0 the stock cubic (float), 1 the stock HighQ (double), 2 SAMPLR's own with a low-pass above 1x */
    struct smscr *sc;                       /* the scratch shared by the tracks */
    uint8_t tno, _tn[3];
    float gcost;                            /* what a block of this track takes, averaged (cycles): the return of a faded track needs to know */
    float gfd;                              /* the guard's fade for this track: 0 sounding .. 1 out */
    uint8_t gfade, gmu;                     /* fading out for lack of time; out (not rendered; its gestures and sequences keep their time) */
    uint16_t tailn;                         /* frames in tail (the end of the last block this track played; 0 none) */
    int16_t tail[2][SM_TAIL];               /* ... for the emergency fade: played backwards it joins the last sample without a jump */
};

/* Scratch every track uses in turn (the audio task renders one voice at a time; the transient search runs in the GUI task): the head of effect block 9. */
struct smscr {
    float il[256], ir[256];                 /* one block of the source, interpolated at the voice's positions */
    float xl[800], xr[800];                 /* a contiguous copy of the source for the stock interpolator */
    float oenv[SM_OWIN];                    /* transient search scratch (GUI task only) */
    float mixl[256], mixr[256];             /* one track's output before its filter and sends */
    uint8_t cur, shed, fmono, flin;               /* the track the page shows; how much SAMPLR holds back because the block's time left is short (0..5, see samplr_run) */
    float ld, pk;                           /* unused (the old load governor; the budget in samplr_run replaced it) */
    uint32_t shed_t;
    double prev;                            /* the clock position of the previous block (for the grid lines) */
    uint8_t syncb, _sx[3];                  /* unused (was BLOCK / EXACT: grid lines are always at their exact frame) */
    uint32_t pr, pg, pb, pm;                /* cycles this report: voices (render), grains, reading + interpolating (inside both), the mix and the track strips */
    uint16_t shr, shg, shb, shm;            /* the last report of those, per mille of the audio block period */
    uint32_t pp, pd, pl, last_sdur;             /* cycles this report: the audio task before the looper stage (stock voices, effects, the synths), the looper's run without SAMPLR, SAMPLR's last call */
    uint16_t shp, shd, shl;                      /* their last report (per mille of the block period) */
    uint8_t prof, _pf[3];                   /* the top bar: 0 V G, 1 P D L S (before the stage / the LIRA synth / looper / SAMPLR), 2 the same, worst of each, 3 R G B M (inside SAMPLR), 4 the worst whole block and its parts; tap it */
    uint32_t xp, xd, xlp, xrest;            /* the worst block this report of pp, pd, pl and of the rest (after the looper stage to the end of the block) (cycles) */
    uint16_t shxp, shxd, shxl, shxr;        /* their last report (per mille of the block period) */
    uint32_t cp, cd, cl, cs;                /* this block's parts: before the stage, the LIRA synth, the looper, SAMPLR (cycles) */
    uint32_t wt, wp, wd, wl, ws, wr;        /* the worst whole block this report (cycles): its total and its parts (wr: the rest after the stage) */
    uint16_t shw[6];                        /* their last report (per mille): total, P, D, L, S, R */
    uint32_t d1;                            /* cycles per mille of the block period (from the last report) */
    uint16_t ovn, ov[6];                    /* blocks over 100 % since power-on, and the last one's total and parts (per mille), held */
    uint32_t t_end;                         /* the cycle count at the end of the looper stage this block (0: not reached) */
    uint16_t gcool, gcalm;                  /* the guard's track fades: blocks before the next may start; blocks in a row with room for one to return */
    uint8_t gout, _go[3];                   /* tracks out (fading or out) */
    uint8_t smute, mtop, mshown, _m;        /* out of time: a track left out of this block; any such block this report; the last report's */
    uint16_t gnow, gacc;                    /* grains sounding across all the tracks (last block / this block so far) */
    /* LIVE: the input in a ring of SM_LIVE_NB blocks of 8192 frames (looper.c); lA frames have come in. The tracks play it in "buffer" coordinates: frame q is
     * the ring's absolute frame lbase + q, lbase a multiple of 8192 that follows the screen's left edge (lA - SM_LIVE_LEN) down, so that the pool-block reader
     * needs no change; lrem = how far the screen's left edge is into the buffer's frame 0. */
    uint32_t lA;
    int32_t lbase, lrem, ljump;
    uint32_t lent[8];                       /* a block entry as the reader wants it (+4 left, +8 right, +0x14 valid frames), made on the spot */
    uint32_t lcnt;                          /* frames in the bin being filled */
    float lmn, lmx;                         /* ... its lowest and highest (left + right) / 2 */
    int8_t lbn[160], lbx[160];              /* the bins finished (lowest, highest: -127..127 = full scale), by bin number mod 160 */
    uint8_t lon, lfrz, _l[2];               /* recording (some track has LIVE; once on it stays on), frozen (the input is not taken) */
};

struct sm *samplr(void);                    /* the track the page shows; 0 until the looper's memory is up */
int samplr_tracks(void);                    /* how many tracks the memory holds (1..SM_TRACKS) */
void samplr_track(int t);                   /* show / play on track t */
int samplr_track_now(void);
void samplr_stop_all(void);                 /* silence every track: loops, takes, latches, sequences, clouds */
int samplr_others_active(void);             /* another track than the shown one sounds, loops or records */
int samplr_track_info(int t);               /* bits: 1 has a sample, 2 loop running, 4 recording, 8 armed, 16 sounding */
void samplr_stage_prof(uint32_t pre, uint32_t lira, uint32_t run_all);
void samplr_block_done(uint32_t now);       /* from cpu.c: the audio task has finished its block (the rest after the looper stage) */
unsigned looper_load_avg(void);             /* looper.c: the whole task's load (per mille) averaged over ~0.5 s */
unsigned looper_load_peak(void);
uint32_t samplr_last_cycles(void);
int samplr_held(void);                       /* a quality step or tracks faded out */          /* the last block of SAMPLR (cycles) */            /* ... its peaks that come in runs of blocks, held a few seconds */
int looper_soft_threshold(int e);           /* looper.c: the per mille of the averaged load that starts engine e's fade (1 = SAMPLR) */
int looper_over_cap(int e);                 /* looper.c: 1 if the time already used in this block leaves no room for engine e (the hard check for spikes; 1 = SAMPLR) */
void looper_guard_want(int e, int share);   /* looper.c: the leader, held out by the guard, says what it would add (per mille): the engines below give way */
int looper_page_leader(void);               /* looper_page.c: the engine whose page was opened last (0 looper, 1 SAMPLR, 2 DRONE-8, 3 none yet) */
int looper_guard_level(void);               /* looper.c: the looper's guard level, worst in the last second (0 = everything) */   /* from looper_stage: cycles before it, in the LIRA page's synth, and in run() (SAMPLR's included) */
int samplr_run(float *bl, float *br, int n, float **snd);   /* snd: the looper's four send buses (delay L R, reverb L R) or 0; returns 1 if a send was fed */
int looper_grid_exact(float beats, float sph, int n);   /* in looper.c: the same grid at its exact frame */
int looper_live_ok(void);                   /* looper.c: the live buffer's 36 pool entries are ours */
float *looper_live_buf(int slot, int ch);   /* ... one of them (8192 floats), ch 0 left, 1 right */
int looper_input(const float **l, const float **r, int n);   /* ... this block's input, when it has n frames */
int samplr_live_frozen(void);               /* the shown track plays LIVE and the input is frozen (1), or not (0), or does not play LIVE (-1) */
void samplr_live_freeze(void);              /* toggle */
double looper_clock_now(void);
int looper_clock_on(void);
void looper_filter(struct smfilt *st, float f, float res, float *l, float *r, int n);   /* in looper.c */
void samplr_fx_knob(int knob, int counts);  /* the FX sheet's encoders: 0 filter, 1 resonance, 2 delay, 3 reverb */
void samplr_env_knob(int knob, int counts); /* INFO on the FX sheet: encoder 1 attack, 2 release */
void samplr_fx_set(int which, int v);       /* the same from a touch, v 0..1023 */
void samplr_fx_text(int which, char *out);
float samplr_fx_frac(int which);            /* 0..1 for a bar (filter: 0.5 = centre) */
void samplr_refresh(unsigned ticks);        /* call while the tab shows: fills the waveform as a streamed sample loads */
void samplr_enter(void);                    /* the tab was opened: look at the pads again */
void samplr_leave(void);                    /* the tab was left: let go of everything */
void samplr_select(int delta);              /* previous / next loaded pad sample */
void samplr_set_mode(int m);
void samplr_toggle_gate(void);
void samplr_set_slices(int n);
void samplr_cycle(int what);                /* 0 quantize / snap / sync-free, 1 arp pattern, 2 latch, 3 height = pitch, 4 find transients, 5 grain contour, 6 spray type, 7 pitch pattern, 8 grain size scale, 9 dry loop level, 10 interpolation, 11 reverse, 12 slicer sequence mode, 13 loop window back to the whole sample */
void samplr_set_env(int which, int step);   /* 0 attack, 1 release: step 0..96 (the ENV sheet's sliders) */
void samplr_trans(int what);                /* transpose: +-1, +-12, 0 = back to 0 */
void samplr_knob(int knob, int counts);     /* knobs 0..3 per mode (0 = volume); recorded into a take */
void samplr_touch(int kind, int id, int fx, int fy);   /* kind 0 down, 1 move, 2 up; fx, fy 0..1023 inside the waveform (recorded when a layer is recording) */
void samplr_gest(int what);                 /* 0 REC, 1 PLAY / STOP, 2 UNDO, 3 CLR, 4 LEN, 5 PLAY, 6 STOP (the hardware buttons) */
void samplr_name(char *out, int max);       /* the selected sample's name for the page */
void samplr_env_text(int which, char *out);  /* attack / release as text */
void samplr_info(char *out);                /* the mode's settings as text for the top bar */
const char *samplr_pat_name(int p);
const char *samplr_cont_name(int c);
const char *samplr_ppat_name(int p);
uint32_t samplr_sig(void);
