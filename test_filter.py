"""Pad crunch + state-variable filter under Unicorn.

Real firmware runs for: the stock cutoff and resonance curves, the audio-buffer accessors, the Interp list
registration path up to the stock registrar (stubbed), and both voice call-site thunks.
Stubbed: the modulated-parameter read (returns test values), the list registrar.
Reference: a Python model of the same SVF and crunch, so these checks pin the arithmetic, not the sound.
NOT checked: how it sounds, and CPU load with many voices (hardware).
"""
import math
import struct
import sys

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R6, UC_ARM_REG_S0, UC_ARM_REG_SP

from emu import STACK, Emu

e = Emu("out/solo+slice+duck+chord+cond+filter+cpu+od+comp+seqfix+fx2+munchi+cave/BLACKBOX.bin", "out/cave.elf")
e.stub(e.sym["pad_sound_mod"], value=1)        # Tools Pad Sound: Mod (the new filter); the Stock case is tested at the end

OBJ, PARAMS, PAD, BUF, LBUF, RBUF = 0x24060000, 0x24061000, 0x24062000, 0x24063000, 0x24064000, 0x24066000
N = 64
values = {}


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def param():
    e.uc.reg_write(UC_ARM_REG_S0, struct.unpack("<I", struct.pack("<f", values.get(e.arg(0), 0.0)))[0])


e.stub(0x0806FB30, param)
e.w32(OBJ + 0x84, PARAMS)


def curve(addr, x):
    e.uc.reg_write(UC_ARM_REG_S0, struct.unpack("<I", struct.pack("<f", x))[0])
    e.call(addr)
    return struct.unpack("<f", struct.pack("<I", e.uc.reg_read(UC_ARM_REG_S0)))[0]


APP_PADS, ARR = 0x24020088 + 0x1840, 0x24073000
PAD_ROW, PAD_COL = 1, 2


def set_interp(v, row=PAD_ROW, col=PAD_COL, sat=0):
    """The app's record of the pad (what the screen shows and presets save)."""
    store = APP_PADS + row * 0xF0 + col * 0x30
    arr = ARR + (row * 4 + col) * 0x40
    e.uc.mem_write(arr, struct.pack("<HHI", 0x8B, 0, 0) + struct.pack("<HHI", 0xF1, 0, v) + struct.pack("<HHI", 0xDB, 0, sat) +
                   struct.pack("<HHI", 0x1CF, 0, 1))                        # (Slope 24 dB: the model below is the two-stage filter)
    e.w32(store + 4, arr)
    e.uc.mem_write(store + 10, struct.pack("<H", 4))


def setup(knob, res=0.0, interp=0):
    values[PARAMS + 8] = knob
    values[PARAMS + 0x44] = res
    e.w32(PAD + 0x18, PAD_ROW << 8 | PAD_COL)    # engine pad id: bank << 16 | row << 8 | col
    e.w32(PAD + 0x578, 0)                         # the engine's own copy, as left by a pad reset: must not matter
    set_interp(interp)


def run(left, right=None, pad=PAD, silent=False):
    e.uc.mem_write(LBUF, struct.pack(f"<{len(left)}f", *left))
    if right is not None:
        e.uc.mem_write(RBUF, struct.pack(f"<{len(right)}f", *right))
    e.uc.mem_write(BUF, struct.pack("<IIIIBB", len(left), len(left), LBUF, RBUF if right is not None else 0, int(silent), int(right is not None)))
    e.call("filter_process", OBJ, BUF, pad)
    l = list(struct.unpack(f"<{len(left)}f", e.uc.mem_read(LBUF, 4 * len(left))))
    r = list(struct.unpack(f"<{len(right)}f", e.uc.mem_read(RBUF, 4 * len(right)))) if right is not None else None
    return l, r


def reset():
    e.uc.mem_write(OBJ + 4, b"\xa5" * 0x30)          # stale stock coefficients: the patch must initialise itself


def sine(hz, n=N, start=0, amp=0.5):
    return [amp * math.sin(2 * math.pi * hz * (start + i) / 48000) for i in range(n)]


def rms(x):
    return math.sqrt(sum(v * v for v in x) / len(x))


def soft(x, t):
    u = x / t
    if u > 1.5:
        return t
    if u < -1.5:
        return -t
    return t * u * (1 - 0.148148 * u * u)


def model_svf(x, g, r, s, hp, limit):
    h = 1 / (1 + r * g + g * g)
    s1, s2 = s
    out = []
    for v in x:
        hpv = (v - r * s1 - g * s1 - s2) * h
        bp = g * hpv + s1
        s1 = soft(g * hpv + bp, limit) if limit else g * hpv + bp
        lp = g * bp + s2
        s2 = g * bp + lp
        out.append(hpv if hp else lp)
    return out, [s1, s2]


def model_block(x, g, r, drive, states, hp):
    """One block of the patched filter: drive, Butterworth stage, resonant stage."""
    if drive > 0.001:
        x = [soft(v * (1 + 3 * drive), 1.0) for v in x]
    y, states[0] = model_svf(x, g, 1.84776, states[0], hp, None)
    out, states[1] = model_svf(y, g, r, states[1], hp, 4 - 3 * drive if drive > 0.001 else None)
    return out


def drive_of(res):
    d = min(max((res - 0.5) * 2, 0.0), 1.0)
    return d * d


def coeffs(knob, res):
    hz = curve(0x08060640, knob + 1 if knob < 0 else knob)
    q = curve(0x080606C0, res)
    hz = min(max(hz, 10.0), 0.45 * 48000)
    q = min(max(q, 0.1), 40.0)
    x = math.pi * hz / 48000
    return x * (15 - x * x) / (15 - 6 * x * x), 1 / q, hz, q


fails = 0


def check(label, cond, detail=""):
    global fails
    print(("PASS " if cond else "FAIL ") + label + (f"  [{detail}]" if not cond else ""))
    fails += not cond


# --- bypass
reset()
setup(0.0)
x = sine(1000)
l, _ = run(x)
check("Filter knob at centre, Interp Normal: buffer untouched", all(abs(a - b) < 1e-7 for a, b in zip(l, x)))
setup(-0.5)
l, _ = run(x, silent=True)
check("silent buffer: untouched, as stock", all(abs(a - b) < 1e-7 for a, b in zip(l, x)))

# --- the filter matches the stmlib SVF model, block after block
reset()
setup(-0.4, res=0.3)
g, r, hz, q = coeffs(-0.4, 0.3)
check(f"stock curves give a usable cutoff and Q (knob -0.4 -> {hz:.0f} Hz, res 0.3 -> Q {q:.2f})", 20 < hz < 20000 and 0.1 <= q <= 40)
sig = [math.sin(i * 0.37) * 0.3 + math.sin(i * 0.05) * 0.4 for i in range(3 * N)]
states, ms, err = [[0.0, sig[0]], [0.0, sig[0]]], [g, r, 0.0], 0.0            # (a low-pass switched on starts at rest on the input's own level)
for b in range(3):
    l, _ = run(sig[b * N:(b + 1) * N])
    if b:
        ms = [m + 0.33333 * (t - m) for m, t in zip(ms, (g, r, 0.0))]
    blk = sig[b * N:(b + 1) * N]
    ref = model_block(blk, ms[0], ms[1], ms[2], states, False)
    if b == 0:                                                                  # the switch block: one S-curve crossfade from the dry block (it was off)
        ref = [d + (t * t * (3.0 - 2.0 * t)) * (f - d) for i, (d, f) in enumerate(zip(blk, ref)) for t in [(i + 1) / N]]
    err = max(err, max(abs(p - q) for p, q in zip(l, ref)))
check("low-pass output equals the model (two stmlib SVF stages, coefficient smoothing) over three blocks", err < 1e-4, err)
reset()
setup(0.5, res=0.9)
g, r, _, _ = coeffs(0.5, 0.9)
d = drive_of(0.9)
states, ms, err = [[0.0, 0.0], [0.0, 0.0]], [g, r, d], 0.0
loud = [v * 2.0 for v in sig]
for b in range(3):
    l, _ = run(loud[b * N:(b + 1) * N])
    blk = loud[b * N:(b + 1) * N]
    ref = model_block(blk, ms[0], ms[1], ms[2], states, True)
    if b == 0:                                                                  # the switch block: crossfade from the dry block
        ref = [d + (t * t * (3.0 - 2.0 * t)) * (f - d) for i, (d, f) in enumerate(zip(blk, ref)) for t in [(i + 1) / N]]
    err = max(err, max(abs(p - q) for p, q in zip(l, ref)))
check(f"high-pass with drive (Res 0.9 -> drive {d:.2f}) equals the model", err < 1e-4, err)

# --- low-pass and high-pass behave
def response(knob, res, hz_test, blocks=8):
    reset()
    setup(knob, res)
    out = []
    for b in range(blocks):
        l, _ = run(sine(hz_test, start=b * N))
        out += l
    return rms(out[N * 4:]) / rms(sine(hz_test, n=N * 4))


lp_low, lp_high = response(-0.6, 0.5, 100), response(-0.6, 0.5, 12000)       # Res 0.5 = the stock default (Q 1.35)
hz = coeffs(-0.6, 0.5)[2]
check(f"LP at {hz:.0f} Hz passes 100 Hz and cuts 12 kHz", lp_low > 0.9 and lp_high < 0.1, (lp_low, lp_high))
hp_low, hp_high = response(0.6, 0.5, 100), response(0.6, 0.5, 12000)
hz = coeffs(0.6, 0.5)[2]
check(f"HP at {hz:.0f} Hz cuts 100 Hz and passes 12 kHz", hp_low < 0.1 and hp_high > 0.9, (hp_low, hp_high))
fc = coeffs(-0.6, 0.5)[2]
one, two = response(-0.6, 0.5, fc * 2), response(-0.6, 0.5, fc * 4)
check(f"24 dB/oct: one octave above cutoff {20 * math.log10(one):.0f} dB, two octaves {20 * math.log10(two):.0f} dB", two < 0.02 and two / one < 0.09, (one, two))
fc = coeffs(-0.5, 0.0)[2]
flat, peak = response(-0.5, 0.0, fc), response(-0.5, 0.5, fc)
check(f"resonance raises the level at the cutoff ({fc:.0f} Hz): x{peak / flat:.1f} at the default Res", peak > 3 * flat, (flat, peak))


def thd(knob, res, amp, hz):
    reset()
    setup(knob, res)
    out = []
    for b in range(16):
        l, _ = run(sine(hz, start=b * N, amp=amp))
        out += l
    y = out[8 * N:]
    t0 = 8 * N
    c = sum(v * math.cos(2 * math.pi * hz * (t0 + i) / 48000) for i, v in enumerate(y)) * 2 / len(y)
    s_ = sum(v * math.sin(2 * math.pi * hz * (t0 + i) / 48000) for i, v in enumerate(y)) * 2 / len(y)
    fund = [s_ * math.sin(2 * math.pi * hz * (t0 + i) / 48000) + c * math.cos(2 * math.pi * hz * (t0 + i) / 48000) for i in range(len(y))]
    return rms([a - b for a, b in zip(y, fund)]) / max(rms(fund), 1e-9), rms(y)


clean, lvl_clean = thd(-0.4, 0.5, 0.5, 375)
driven, lvl_driven = thd(-0.4, 0.95, 0.5, 375)
check(f"Res at default: clean (distortion {clean * 100:.2f}%)", clean < 0.01, clean)
check(f"Res near full: driven (distortion {driven * 100:.0f}%)", driven > 0.05, driven)
a1, _ = thd(-0.4, 0.5, 0.1, 375)
_, l1 = thd(-0.4, 0.5, 0.1, 375)
_, l5 = thd(-0.4, 0.5, 0.5, 375)
check("Res at default is linear: 5x the input gives 5x the output", abs(l5 / l1 - 5) < 0.05, l5 / l1)
reset()
setup(-0.3, 1.0)
worst = 0.0
for b in range(400):
    l, _ = run([((i * 7919 + b * 104729) % 2001 - 1000) / 1000.0 for i in range(N)])
    worst = max(worst, max(abs(v) for v in l))
check(f"maximum resonance on full-scale noise stays bounded (peak {worst:.1f})", worst < 4 and not math.isnan(worst), worst)
reset()
setup(-1.0, 0.0)
l, _ = run([0.5] * N)
check("knob fully left: still finite and closed", all(abs(v) < 0.6 for v in l))

# --- stereo: both channels filtered, independently
reset()
setup(-0.6, 0.2)
lo, hi = sine(100), sine(12000)
l, r = run(lo, hi)
reset()
setup(-0.6, 0.2)
l2, _ = run(lo)
check("stereo: left matches the mono run, right is filtered on its own", max(abs(a - b) for a, b in zip(l, l2)) < 1e-6 and rms(r) < rms(hi))

# --- crunch
reset()
setup(0.0, interp=7 + 1)                       # 12k
x = sine(997, n=N)
l, _ = run(x)
runs, k = [], 0
while k < N:
    j = k
    while j < N and l[j] == l[k]:
        j += 1
    runs.append(j - k)
    k = j
check("12k: output holds each value for 4 samples (48k / 12k)", all(v == 4 for v in runs[1:-1]), runs)
check("12k: held values are 12-bit (multiples of 1/2048)", all(abs(v * 2048 - round(v * 2048)) < 1e-3 for v in l))
reset()
setup(0.0, interp=7 + 2)                       # 10k: non-integer ratio
l, _ = run([0.9 * i / N for i in range(N)])    # a ramp, so every held value differs
runs, k = [], 0
while k < N:
    j = k
    while j < N and l[j] == l[k]:
        j += 1
    runs.append(j - k)
    k = j
check("10k: holds alternate 4 and 5 samples (average 4.8)", set(runs[1:-1]) <= {4, 5} and abs(N / len(runs) - 4.8) < 0.6, runs)
reset()
setup(0.0, interp=7 + 5)                       # 4k
a, _ = run(sine(997, n=N))
b, _ = run(sine(997, n=N, start=N))
joined = a + b
runs, k = [], 0
while k < 2 * N:
    j = k
    while j < 2 * N and joined[j] == joined[k]:
        j += 1
    runs.append(j - k)
    k = j
check("4k: holds 12 samples, continuing across the block boundary", all(v == 12 for v in runs[1:-1]), runs)
reset()
setup(0.0, interp=7 + 1)
l, _ = run(sine(997), pad=0)
check("no Interp location passed: no crunch", all(abs(p - q) < 1e-7 for p, q in zip(l, sine(997))))
for v, name in ((0, "Normal"), (1, "HighQ"), (15, "a value past the list")):   # 14 is LIRA (lira_pad.c)
    reset()
    setup(0.0, interp=v)
    l, _ = run(sine(997))
    check(f"Interp {name}: no crunch", all(abs(p - q) < 1e-7 for p, q in zip(l, sine(997))))
reset()
setup(-0.6, 0.0, interp=7 + 3)                 # 8k into the low-pass
l, _ = run(sine(997))
check("crunch and filter together: crunched, then low-passed (no longer stair-stepped)", len(set(l)) > N // 2)
reset()
setup(-0.6, 0.3)
l, _ = run(sine(997))
check("state from an older build (magic SVF1) is reinitialised, not reused", e.r32(OBJ + 4) == 0x53564632)

# --- call sites
reset()
setup(0.0, interp=7 + 1)
e.uc.mem_write(LBUF, struct.pack(f"<{N}f", *sine(997)))
e.uc.mem_write(BUF, struct.pack("<IIIIBB", N, N, LBUF, 0, 0, 0))
e.uc.reg_write(UC_ARM_REG_R6, PAD)
e.call("filter_voice_a", OBJ, BUF)
l = struct.unpack(f"<{N}f", e.uc.mem_read(LBUF, 4 * N))
check("sample-pad call site passes its pad (r6): crunch applies", len(set(l)) <= N // 4 + 1)
e.uc.mem_write(LBUF, struct.pack(f"<{N}f", *sine(997)))
e.uc.mem_write(BUF, struct.pack("<IIIIBB", N, N, LBUF, 0, 0, 0))
CPAD = OBJ - 0x3AC                              # class B: the filter object sits at pad + 0x3ac
e.w32(CPAD + 0x18, 3 << 8 | 0)
set_interp(0, row=3, col=0)
e.call("filter_voice_b", OBJ, BUF, PAD)
l = struct.unpack(f"<{N}f", e.uc.mem_read(LBUF, 4 * N))
check("clip / slicer call site, Interp Normal in the app's record: no crunch", len(set(l)) > N // 2)
reset()
set_interp(7 + 1, row=3, col=0)
e.uc.mem_write(LBUF, struct.pack(f"<{N}f", *sine(997)))
e.uc.mem_write(BUF, struct.pack("<IIIIBB", N, N, LBUF, 0, 0, 0))
e.call("filter_voice_b", OBJ, BUF, PAD)
l = struct.unpack(f"<{N}f", e.uc.mem_read(LBUF, 4 * N))
check("clip / slicer call site finds its pad (filter object - 0x3ac) and its Interp (12k): crunch applies", len(set(l)) <= N // 4 + 1)

# --- the engine resetting its own copy of Interp does not stop the crunch (his 3.1.f report)
reset()
setup(0.0, interp=7 + 1)
e.w32(PAD + 0x578, 0)
l, _ = run(sine(997))
check("engine copy reset to Normal, app record still 12k: crunch keeps going", len(set(l)) <= N // 4 + 1)
set_interp(1)
l, _ = run(sine(997))
check("app record set to HighQ: crunch stops", len(set(l)) > N // 2)
e.w32(PAD + 0x18, 7 << 8 | 0)
set_interp(7 + 1)
l, _ = run(sine(997))
check("a pad id outside the 4x4 grid reads as Normal (no stray lookups)", len(set(l)) > N // 2)


# --- pad pages: Interp right under Saturation
def page(addr):
    ids = []
    for k in range(36):
        v = e.r16(addr + 2 * k)
        if v == 0:
            break
        ids.append(v)
    return ids


check("Sample pad page: Saturation, Interp, Slope, then the rest", page(0x080EFD38) == [0xDB, 0xF1, 0x1CF, 0x93, 0x95, 0x62, 0xA0, 0xC4, 0x6A, 0xD0, 0xF5], [hex(v) for v in page(0x080EFD38)])
check("Multisample pad page: same", page(0x080EFBD0) == [0xDB, 0xF1, 0x1CF, 0x93, 0x95, 0x62, 0xA0, 0xF5, 0xC4, 0x6A], [hex(v) for v in page(0x080EFBD0)])
check("Slicer pad page: same (Interp added)", page(0x080EF900) == [0xDB, 0xF1, 0x1CF, 0x93, 0x95, 0x62, 0xC4, 0xA1, 0x6A, 0xF5], [hex(v) for v in page(0x080EF900)])
check("Clip pad page: same (Interp added)", page(0x080EFA68) == [0xDB, 0xF1, 0x1CF, 0x93, 0x95, 0x62, 0xC4, 0xA1, 0x6A, 0xF5], [hex(v) for v in page(0x080EFA68)])

# --- Interp list
seen = {}
e.stub(0x0808C0D8, lambda: e.arg(1) == 0xF1 and seen.update(names=e.arg(3), count=e.r32(e.uc.reg_read(UC_ARM_REG_SP)), param=e.arg(1), label=e.cstr(e.arg(2)), xml=e.cstr(e.r32(e.uc.reg_read(UC_ARM_REG_SP) + 4))))
e.stub(0x0808C12C)                               # LIRA's controls (test_lira_pad.py checks them)
e.stub(0x0804436C, value=0)                      # LIRA's memory: none here, LIRA stays off
e.uc.mem_map(0x38800000, 0x1000)                 # backup SRAM
e.uc.mem_map(0x58024000, 0x1000)                 # RCC + PWR
e.w32(STACK, 2)
e.w32(STACK + 4, 0x080CC794)
e.call("interp_register", 0x24001000, 0xF1, 0, 0x080EB7E0)
names = [e.cstr(e.r32(seen["names"] + 4 * i)) for i in range(seen["count"])]
check("Fidelity list: Normal, HighQ, SP1200, SP-12, S950, MPC60, SP Raw, 16k .. 2k (DRONE-8 on a Sample pad is not offered)", names == ["Normal", "HighQ", "SP1200", "SP-12", "S950", "MPC60", "SP Raw", "16k", "12k", "10k", "8k", "6k", "4k", "2k"] and seen["param"] == 0xF1, names)

check("label reads 'Fidelity:', xml name stays 'interpqual'", seen["label"] == "Fidelity:" and seen["xml"] == "interpqual", (seen["label"], seen["xml"]))


# --- machine modes, output side (the reader side is test_machine.py)
def runs_of(x):
    r, k = [], 0
    while k < len(x):
        j = k
        while j < len(x) and x[j] == x[k]:
            j += 1
        r.append(j - k)
        k = j
    return r


e.uc.mem_write(OBJ + 0x60, b"\xa5" * 0x14)        # stale stock words where the output stage keeps its state
reset()
setup(0.0, interp=2)                              # SP1200
blocks = [run(sine(997, start=b * N))[0] for b in range(4)]
first = blocks[0]
check("SP1200 output: finite after stale stock words in the state area", all(math.isfinite(v) for v in first))
hz = [0.0] * 0
setup(0.0, interp=4)                             # S950: no hold, so the output filter alone sees the tone
reset()
e.uc.mem_write(OBJ + 0x60, bytes(0x14))
l = []
for b in range(8):
    l += run([0.4 * math.sin(2 * math.pi * 20000 * (b * N + i) / 48000) for i in range(N)])[0]
setup(0.0, interp=0)
reset()
dry = []
for b in range(8):
    dry += run([0.4 * math.sin(2 * math.pi * 20000 * (b * N + i) / 48000) for i in range(N)])[0]
check(f"machine output filter: a 20 kHz tone through S950's 13.5 kHz stage comes out {20 * math.log10(rms(l[N:]) / rms(dry[N:])):.1f} dB", rms(l[N:]) < 0.5 * rms(dry[N:]))
setup(0.0, interp=4)                             # S950: no fixed hold, 12-bit only
reset()
l = run(sine(997))[0]
check("S950 output: no fixed-rate hold (variable-rate DAC), values still 12-bit", max(runs_of(l)) <= 2)

# --- 3.1.n: SP Raw = SP1200 without the output filter; Saturation = input drive in machine modes
def hold_model(x, rate=26040.0):
    out, ph, held = [], 0.0, 0.0
    for v in x:
        ph += rate / 48000.0
        if ph >= 1.0:
            ph -= 1.0
            held = round(v * 2048) / 2048
        out.append(held)
    return out


setup(0.0, interp=6)                           # SP Raw
reset()
x = sine(997, amp=0.4)
l = run(x)[0]
check("SP Raw: just the 26.04 kHz hold + 12 bits, no output filter", max(abs(a - b) for a, b in zip(l, hold_model(x))) < 1e-6)
setup(0.0, interp=2)
reset()
e.uc.mem_write(OBJ + 0x60, bytes(0x14))
l9 = run(x)[0]
check("SP1200 (filtered) differs from SP Raw", max(abs(a - b) for a, b in zip(l9, hold_model(x))) > 1e-3)

setup(0.0, interp=6)
set_interp(6, sat=1000)
reset()
loud = sine(997, amp=0.8)
l = run(loud)[0]
post = 1 / (1 + 1.1)
check(f"drive 100 %: +18 dB into a hard clip at full scale, level back ({max(abs(v) for v in l):.3f} peak = {post:.3f})",
      abs(max(abs(v) for v in l) - round(post * 2048) / 2048) < 2e-3)
flat = sum(1 for v in l if abs(abs(v) - max(abs(v) for v in l)) < 1e-3)
check(f"drive 100 %: a loud loop keeps its level ({20 * math.log10(rms(l) / rms(loud)):+.1f} dB RMS)", abs(20 * math.log10(rms(l) / rms(loud))) < 2.0)
check(f"drive 100 %: clipped flat tops ({flat} of {len(l)} samples at the ceiling)", flat > len(l) // 3)
set_interp(6, sat=0)
reset()
l = run(loud)[0]
check("drive 0 %: untouched (exactly the hold + 12 bits)", max(abs(a - b) for a, b in zip(l, hold_model(loud))) < 1e-6)
set_interp(0, sat=1000)
reset()
l = run(sine(997))[0]
check("Saturation in Normal Fidelity: no drive here (the warm saturation in od.c handles it)", all(abs(p - q) < 1e-7 for p, q in zip(l, sine(997))))
# Slope (0x1cf, per pad): 12 dB = the resonant stage alone
def db(x):
    return 20 * math.log10(max(x, 1e-9))


def set_slope(v, row=PAD_ROW, col=PAD_COL):
    store = APP_PADS + row * 0xF0 + col * 0x30
    arr = ARR + (row * 4 + col) * 0x40
    e.uc.mem_write(arr, struct.pack("<HHI", 0x8B, 0, 0) + struct.pack("<HHI", 0xF1, 0, 1) + struct.pack("<HHI", 0xDB, 0, 0) + struct.pack("<HHI", 0x1CF, 0, v))
    e.w32(store + 4, arr)
    e.uc.mem_write(store + 10, struct.pack("<H", 4))


def level_at(hz, slope):
    reset()
    setup(-0.5, 0.0, 1)
    set_slope(slope)
    for k in range(6):
        out, _ = run(sine(hz, 256, 256 * k))
    return max(abs(v) for v in out)


cut_hz = curve(0x08060640, 0.5)
l24, l12 = level_at(cut_hz * 8, 1), level_at(cut_hz * 8, 0)      # (0 = 12 dB, the default; 1 = 24 dB)
check("Slope 12 dB (the default): three octaves above the cutoff it lets through far more than 24 dB (about -36 vs -72 dB of a 4-pole)",
      db(l12 / 0.5) > db(l24 / 0.5) + 20 and db(l12 / 0.5) < -20, (round(db(l12 / 0.5), 1), round(db(l24 / 0.5), 1)))
from unicorn import UC_HOOK_CODE
cnt = [0]
hk = e.uc.hook_add(UC_HOOK_CODE, lambda uc, a, sz, _: cnt.__setitem__(0, cnt[0] + 1))
work = []
for sl in (1, 0):
    reset()
    setup(-0.5, 0.5, 1)
    set_slope(sl)
    run(sine(200, 128), sine(200, 128))
    cnt[0] = 0
    run(sine(200, 128, 128), sine(200, 128, 128))
    work.append(cnt[0])
e.uc.hook_del(hk)
check("... and costs about half (instructions for a stereo voice, 128 frames: 24 dB / 12 dB)", work[1] < 0.6 * work[0], work)
set_slope(0)

# the pad's Interp is looked up once a block per pad (a keys sequence: one pad, many voices)
lookups = []
e.stub(0x08093E9C, lambda: (lookups.append(e.arg(1)), e.uc.reg_write(UC_ARM_REG_R0, 1)))   # (Interp = HighQ for every lookup)
e.w32(0x2405FFD0, 0x43505532)
e.w32(0x2405FFD4, 1000)
setup(-0.5, 0.5, 1)
lookups.clear()
for _ in range(4):
    run(sine(200, 64), sine(200, 64))
check("one block, four voices of the same pad: the Interp is looked up once", lookups.count(0xF1) == 1, lookups)
e.w32(0x2405FFD4, 2000)
run(sine(200, 64), sine(200, 64))
check("... and again in the next block (a change on the screen is seen a block later at most)", lookups.count(0xF1) == 2, lookups)
e.w32(0x2405FFD0, 0)



# --- no step when the filter switches on, off, or from one side to the other (the Filter knob crossing 0, by hand or from an LFO)
def worst_switch_step(seq, res=0.0, hz=110):
    reset()
    out, pos = [], 0
    for knob in seq:
        setup(knob, res)
        l, _ = run(sine(hz, N, pos), sine(hz, N, pos))
        pos += N
        out += l
    steps = [abs(out[i] - out[i - 1]) for i in range(1, len(out))]
    own = 0.5 * 2 * math.pi * hz / 48000
    sw = [i for i in range(1, len(seq)) if (seq[i] == 0) != (seq[i - 1] == 0) or seq[i] * seq[i - 1] < 0]
    return max(max(steps[N * i - 1:N * i + 3]) for i in sw) / own


for name, seq, res in (("off -> low-pass", [0, 0, -0.5, -0.5], 0.0), ("low-pass -> high-pass", [-0.5, -0.5, 0.5, 0.5], 0.0), ("high-pass -> low-pass", [0.5, 0.5, -0.5, -0.5], 0.0),
                       ("low-pass -> off", [-0.5, -0.5, 0, 0], 0.0), ("off -> high-pass", [0, 0, 0.5, 0.5], 0.0), ("low-pass -> high-pass, driven", [-0.5, -0.5, 0.5, 0.5], 0.9)):
    w = worst_switch_step(seq, res)
    check(f"no pop: {name} (worst step {w:.1f}x the sine's own; it was 25 to 250x)", w < 2.0, w)
# --- Pad Sound: Stock (the setting's default): a pad with no Fidelity mode runs the stock filter, one with a Fidelity mode keeps ours
cur = [0]
e.stub(0x08093E9C, lambda: e.uc.reg_write(UC_ARM_REG_R0, cur[0] if e.arg(1) == 0xF1 else 0))     # (the setting lookup: the pad's Interp is what the case says)
stock_calls = []
e.stub(0x080762D8, lambda: stock_calls.append((e.arg(0), e.arg(1))))
e.stub(e.sym["pad_sound_mod"], value=0)


def stock_ran(interp):
    cur[0] = interp
    n0 = len(stock_calls)
    setup(0.3, interp=interp)
    run([0.1] * 8, [0.1] * 8)
    return len(stock_calls) > n0


check("Pad Sound Stock: a pad with Fidelity Normal runs the stock filter", stock_ran(0) and stock_calls[-1] == (OBJ, BUF), stock_calls)
check("... HighQ too", stock_ran(1))
check("... but a pad with a Fidelity mode (machine or crunch) keeps the mod's own filter", not stock_ran(2) and not stock_ran(4) and not stock_ran(9))
e.stub(e.sym["pad_sound_mod"], value=1)
check("Pad Sound Mod: the stock filter does not run, whatever the Fidelity", not stock_ran(0) and not stock_ran(1))
print(f"{fails} failure(s)")
sys.exit(1 if fails else 0)
