"""SAMPLR's LIVE source under Unicorn (setup as test_samplr.py): the input goes into a ring of 56 pool entries, the pad list gets LIVE last, a tape finger that stays
where it is hears the input go by at a constant lag (across the ring's block moves), the waveform scrolls, FREEZE stops the input, and a grain cloud on a
fixed screen place reads newer sound as time goes on.
Stubbed as test_samplr.py. NOT checked: the page's looks, CPU on the chip, a real input."""
import struct
import subprocess
import sys

v4 = open("test_looper_v4.py").read().split("def flat2")[0]
v4 = v4.replace("""        else:
            e.w32(ENGINE + 0x1C * i + 4, 0x30030000)
            e.w32(ENGINE + 0x1C * i + 8, 0x30030000)""", """        elif FIRST - 58 <= i < FIRST - 2:                  # SAMPLR's live entries: a buffer of their own each (left and right)
            k = FIRST - 3 - i
            e.w32(ENGINE + 0x1C * i + 4, 0xC1000000 + k * 0x10000)
            e.w32(ENGINE + 0x1C * i + 8, 0xC1000000 + k * 0x10000 + 0x8000)
        else:
            e.w32(ENGINE + 0x1C * i + 4, 0x30030000)
            e.w32(ENGINE + 0x1C * i + 8, 0x30030000)""")
head = open("test_samplr.py").read().split("# SLICER, slice 3 of 16")[0]
old = 'src = open("test_looper_v4.py").read().split("def flat2")[0]\nexec(src)'
assert old in head
head = head.replace(old, "src = v4\nexec(src)")
exec(head)


def scr_offsets(names):
    src = '#include "src/samplr.h"\n' + "".join(f"char o_{n}[__builtin_offsetof(struct smscr,{n})];\n" for n in names)
    out = subprocess.run(["arm-none-eabi-gcc", "-I.", "-mthumb", "-S", "-x", "c", "-", "-o", "-"], input=src, capture_output=True, text=True, check=True).stdout.splitlines()
    res, cur = {}, None
    for l in out:
        l = l.strip()
        if l.startswith("o_") and l.endswith(":"):
            cur = l[2:-1]
        elif cur and l.startswith(".space"):
            res[cur] = int(l.split()[1])
            cur = None
    return res


SO = scr_offsets(["lA", "lbase", "lrem", "ljump", "lon", "lfrz", "lbn", "lbx"])
LIVE_ID, LEN_L, BIN, NBK = 0x300, 450000, 3000, 56


def sc(name, fmt="I"):
    base = e.r32(SMP + OFF["sc"]) & 0xFFFFFFFF
    return struct.unpack("<" + fmt, e.uc.mem_read(base + SO[name], struct.calcsize(fmt)))[0]


def v(a):
    """the input: a slow ramp in the absolute frame (period 60000), so what is heard says where in the input it came from"""
    return 0.8 * ((a % 60000) / 60000.0)


A = [0]


def feed(nb, f=v):
    out = []
    for _ in range(nb):
        l = [f(A[0] + i) for i in range(N)]
        A[0] += N
        _, o = block(l, l)
        out.append(o[0])
    return out


# ---- the list: the pad and LIVE last
npads = sm(7, "B")
ids = struct.unpack("<%dH" % 16, e.uc.mem_read(SMP + struct_offsets(["pad_id"])["pad_id"], 32))[:npads]
check("the pad list has the pad, then LIVE", npads == 2 and ids[0] == 5 and ids[1] == LIVE_ID, (npads, ids))
e.call("samplr_select", 1, count=50_000_000)
e.call("samplr")
check("selecting it: the id is LIVE, its length is the screen's span", sm(OFF["id"], "i") == LIVE_ID and sm(OFF["len"], "i") == LEN_L, (sm(OFF["id"], "i"), sm(OFF["len"], "i")))
e.call("samplr_name", 0x24072100, 24)
check("its name is LIVE", e.cstr(0x24072100) == "LIVE", e.cstr(0x24072100))
check("the input is being kept", sc("lon", "B") == 1)

# ---- the ring: what came in is in the buffers
feed(300)                                                      # 76800 frames
check("the frame count follows the input", sc("lA") == 300 * N, sc("lA"))
def ring_frame(a):
    k = (a >> 13) % NBK
    # entry FIRST - 3 - k, its left buffer
    ent = ENGINE + 0x1C * (FIRST - 3 - k)
    buf = e.r32(ent + 4) & 0xFFFFFFFF
    return struct.unpack("<f", e.uc.mem_read(buf + 4 * (a & 8191), 4))[0]
chk = [1000, 8191, 8192, 30000, 50000, 76000]
check("the ring holds the input, across block borders", all(abs(ring_frame(a) - v(a)) < 1e-6 for a in chk), [(a, ring_frame(a), v(a)) for a in chk])

# ---- a tape finger that stays: the lag stays
e.call("samplr_set_mode", 1)                                   # tape
FX = 1000
touch(0, 0, FX, 0)
lag = LEN_L - (LEN_L >> 10) * FX                               # the finger's place is that far behind the newest
samples = []
for b in range(400):                                           # 102400 frames: the ring's blocks move on a dozen times
    o = feed(1)[0]
    if b >= 20 and b % 20 == 0:
        a_now = A[0] - N
        i = 150
        samples.append((a_now + i - lag, o[i]))
touch(2, 0, 0, 0)
ok = len(samples) >= 8 and all(x[1] > 0 for x in samples)
g = [x[1] / v(x[0]) for x in samples if v(x[0]) > 0.3]      # (where the ramp is high a few frames of offset are a small part of it)
check("a finger that stays on the screen hears the input at a constant lag (the ratio to what came in lag frames ago holds over ring moves)", ok and len(g) >= 6 and max(g) / min(g) < 1.02, (lag, g))

# ---- the waveform scrolls
feed(200, lambda a: 0.0)                                       # silence
feed(8, lambda a: 0.5 * (-1) ** (a % 2))                       # then a burst of 2048 frames
e.call("samplr_refresh", 100)
OVO = struct_offsets(["ov"])["ov"]
mx = struct.unpack("<150b", e.uc.mem_read(SMP + OVO + 150, 150))
mn = struct.unpack("<150b", e.uc.mem_read(SMP + OVO, 150))
check("the burst shows at the right of the waveform and the silence before it (about 17 columns) is flat, and the burst fills the height (the display zooms to the loudest column)", max(mx[-3:]) > 60 and min(mn[-3:]) < -60 and max(abs(x) for x in mx[-17:-3]) < 10 and max(abs(x) for x in mn[-17:-3]) < 10, (mx[-4:], mn[-4:]))
feed(60, lambda a: 0.0)                                        # 60 blocks = 15360 frames = ~8 bins later
e.call("samplr_refresh", 200)
mx2 = struct.unpack("<150b", e.uc.mem_read(SMP + OVO + 150, 150))
moved = [i for i in range(150) if mx2[i] > 60]
was = [i for i in range(150) if mx[i] > 60]
check("it has moved left when time goes on (about 5 columns for 15360 frames)", moved and was and 4 <= max(was) - max(moved) <= 6, (was, moved))

# ---- FREEZE
a0 = sc("lA")
e.call("samplr_live_freeze")
feed(20)
check("frozen: the input is not taken (the frame count stays)", sc("lA") == a0 and sc("lfrz", "B") == 1, (a0, sc("lA")))
e.call("samplr_live_freeze")
feed(4)
check("and it goes on when unfrozen", sc("lA") == a0 + 4 * N, (a0, sc("lA")))

# ---- a grain cloud on a fixed place of the screen: newer sound as time goes on
def v2(a):
    return 0.8 * ((a % 600000) / 600000.0)                      # a slow ramp: what the cloud reads says how far in time it is


e.call("samplr_set_mode", 3)
feed(300, v2)                                                   # the ring holds it, further back than the cloud's place (62600 frames)
touch(0, 0, 800, 300)
means = []
for rnd_ in range(6):
    acc = []
    for _ in range(30):
        acc += feed(1, v2)[0]
    means.append(sum(abs(x) for x in acc) / len(acc))
touch(2, 0, 0, 0)
feed(10, v2)
check("grain cloud on a fixed place: it sounds, and what it reads gets newer as the input goes on (the level follows the ramp up)", means[0] > 1e-4 and means[-1] > 1.25 * means[0], means)

# ---- back to a pad's sample: the same engine plays it, and the input is no longer kept
e.call("samplr_select", -1, count=50_000_000)
check("selecting the pad again: its sample, not LIVE", sm(OFF["id"], "i") == 5 and sm(OFF["len"], "i") == LENF, (sm(OFF["id"], "i"), sm(OFF["len"], "i")))
a_before = sc("lA")
feed(5)
check("no track plays LIVE any more: the input is not kept (no cost)", sc("lon", "B") == 0 and sc("lA") == a_before, (sc("lon", "B"), a_before, sc("lA")))
e.call("samplr_select", 1, count=50_000_000)
feed(3)
check("LIVE chosen again: it starts from nothing", sc("lon", "B") == 1 and sc("lA") == 3 * N, (sc("lon", "B"), sc("lA")))
print(f"\n{fails} failure(s)")
sys.exit(1 if fails else 0)
