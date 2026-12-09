"""Screen recorder (src/screenrec.c) under Unicorn: LTDC registers and a frame buffer faked, FatFs stubbed by a dict.
Checked: stays idle until the setting has been seen Off, the file name (and the next number when one exists), the header, a first full frame that rebuilds the buffer exactly,
a change of one tile writes one tile, no change writes nothing, writes come in pieces of at most 256 bytes, Off closes the file, a card error stops it for good until Off, a
new file every 30 s with a full frame, and a change of format starts a new file.
NOT checked: which layer / format stock uses, cache behaviour, the card on the unit."""
import struct
import subprocess
import sys

from unicorn.arm_const import UC_ARM_REG_R0

from emu import Emu

SETS = "solo slice duck chord cond filter cpu od comp tools seqfix fx2 munchi b2 looper lira lirarec lirasave screenrec cave".split()
subprocess.run([sys.executable, "patch.py"] + SETS, check=True, capture_output=True)
e = Emu("out/" + "+".join(SETS) + "/FULL.bin", "out/cave.elf")
fails = 0


def check(msg, ok, info=""):
    global fails
    print(("PASS " if ok else "FAIL ") + msg + ("  " + str(info) if info else ""))
    fails += not ok


e.uc.mem_map(0x50001000, 0x1000)
e.uc.mem_map(0xE0000000, 0x10000)
S, FB, W, H = 0x24010000, 0x24040000, 320, 240
state = {"setting": 0, "ticks": 1000, "err": 0}
disk, cur, writes = {}, {}, []
e.stub(0x08093E9C, lambda: e.uc.reg_write(UC_ARM_REG_R0, state["setting"]))
e.stub(e.sym["looper_ticks"], lambda: e.uc.reg_write(UC_ARM_REG_R0, state["ticks"]))


def f_open():
    path = e.cstr(e.arg(1)); cur["path"] = path; cur["mode"] = e.arg(2)
    if path in disk:
        e.uc.reg_write(UC_ARM_REG_R0, 8)
        return
    disk[path] = b""; cur["open"] = True
    e.uc.reg_write(UC_ARM_REG_R0, 0)


def f_write():
    n = e.arg(2); writes.append(n); print("W", hex(e.arg(0)), hex(e.arg(1)), n) if len(writes) < 3 else None
    if state["err"]:
        e.uc.reg_write(UC_ARM_REG_R0, 1); return
    disk[cur["path"]] += bytes(e.uc.mem_read(e.arg(1), n)); e.w32(e.arg(3), n)
    e.uc.reg_write(UC_ARM_REG_R0, 0)


closed = []
e.stub(0x08086534, f_open)
e.stub(0x08086A06, f_write)
e.stub(0x08086D76, lambda: closed.append(cur["path"]))


def ltdc(pf=2, w=W, h=H, bpp=2):
    e.w32(0x50001084, 1)
    e.w32(0x50001088, ((w - 1) << 16) | 0)
    e.w32(0x5000108C, ((h - 1) << 16) | 0)
    e.w32(0x50001094, pf)
    e.w32(0x500010AC, FB)
    e.w32(0x500010B0, ((w * bpp) << 16) | (w * bpp + 3))


def paint(seed):
    e.uc.mem_write(FB, bytes((x * 7 + y * 13 + seed) & 0xFF for y in range(H) for x in range(W * 2)))


def service(n=1, dt=20):
    for _ in range(n):
        state["ticks"] += dt
        e.call("screenrec_service", S, count=20_000_000)


def decode(data, w=W, h=H, bpp=2):
    img = bytearray(w * h * bpp); p = 14; frames = []; times = []
    tw = (w + 15) // 16
    while p + 7 <= len(data) and data[p] == 0xF0:
        t, cnt = struct.unpack("<IH", data[p + 1:p + 7]); p += 7; frames.append(cnt); times.append(t)
        for _ in range(cnt):
            idx, ln = struct.unpack("<HH", data[p:p + 4]); p += 4
            x0, y0 = idx % tw * 16, idx // tw * 16
            tw_, th_ = min(16, w - x0), min(16, h - y0)
            px, q, end = [], p, p + ln
            while q < end:
                c = data[q]; q += 1
                if c < 128:
                    for _ in range(c + 1):
                        px.append(data[q:q + bpp]); q += bpp
                else:
                    v = data[q:q + bpp]; q += bpp; px += [v] * (c - 127)
            assert len(px) == tw_ * th_ and q == end, (len(px), tw_ * th_)
            for y in range(th_):
                for x in range(tw_):
                    o = ((y0 + y) * w + x0 + x) * bpp
                    img[o:o + bpp] = px[y * tw_ + x]
            p = end
    return bytes(img), frames, p, times


e.call("screenrec_init", S)
ltdc(); paint(1)
state["setting"] = 1
service(30)
check("On at boot (never seen Off): nothing is written", not disk)
state["setting"] = 0; service()
disk["0:/SCRN0001.BBS"] = b"x"                                     # a file from an earlier recording
state["setting"] = 1; service(120)
f = disk.get("0:/SCRN0002.BBS")
check("the name skips a taken number; created new (mode 6)", f is not None and cur["mode"] == 6, list(disk))
check("header: BBSC v2, 2 bytes a pixel, RGB565 (2), tile 16, 320 x 240, 187.5 ticks a second", f[:8] == b"BBSC\x02\x02\x02\x10" and struct.unpack("<HHH", f[8:14]) == (320, 240, 3000), f[:14].hex())
img, frames, p, times = decode(f)
check("the first frames carry every tile once and rebuild the buffer exactly", sum(frames) == 300 and img == bytes(e.uc.mem_read(FB, W * H * 2)) and p == len(f), (sum(frames), p, len(f)))
check("writes come in pieces of at most 256 bytes", max(writes) <= 256, max(writes))
size = len(f)
service(40)
check("a frame that continues keeps its time (the first full image is one moment)", len(set(times)) < len(times) and times[0] == times[1], times[:4])
check("a still screen writes nothing", len(disk["0:/SCRN0002.BBS"]) == size)
e.uc.mem_write(FB + (20 * W + 40) * 2, b"\xaa" * 8)                 # inside one tile (row 20, x 40..43 -> tile 1,2)
service(40)
f = disk["0:/SCRN0002.BBS"]; img2, frames2, p2, _t = decode(f)
check("a change inside one tile writes that one tile (at most 7 + 4 + 520 bytes) and the replay matches", len(f) - size <= 7 + 4 + 520 and frames2[-1] == 1 and img2 == bytes(e.uc.mem_read(FB, W * H * 2)), len(f) - size)
state["ticks"] += 5700; service(200)
check("after 30 s: the file is closed and a new one starts with a full frame", "0:/SCRN0002.BBS" in closed and "0:/SCRN0003.BBS" in disk and sum(decode(disk["0:/SCRN0003.BBS"])[1]) == 300, list(disk))
ltdc(pf=0, w=160, h=120, bpp=4); service(400)
check("a change of format (ARGB8888) starts a new file with its own header", "0:/SCRN0004.BBS" in disk and disk["0:/SCRN0004.BBS"][5] == 4, list(disk))
n_closed = len(closed)
state["setting"] = 0; service()
check("Off closes the file", len(closed) > n_closed)
state["setting"] = 1; state["err"] = 1; service(30); w_after = len(writes); state["err"] = 0
files = len(disk); service(60)
check("a card error stops the recording for good: nothing more is written or opened until the setting goes Off", len(writes) == w_after and len(disk) == files, (len(writes), w_after))
state["setting"] = 0; service(); state["setting"] = 1; service(120)
check("after Off and On again it records again (a new file)", len(disk) == files + 1, len(disk))
ltdc(); flat = bytearray(b"\x34\x12" * (W * H))                                  # a UI-like screen: one colour with a few bars and a stripe
for y in range(40, 60): flat[(y * W + 20) * 2:(y * W + 200) * 2] = b"\xe0\x07" * 180
for y in range(100, 220, 3): flat[(y * W + 10) * 2:(y * W + 310) * 2] = b"\x1f\x00" * 300
e.uc.mem_write(FB, bytes(flat))
state["setting"] = 0; service(); n_files = len(disk); state["setting"] = 1; service(60)
fl = disk[sorted(disk)[-1]]; fi, ff, fp, _ft = decode(fl)
check("a flat UI-like screen: the whole first image is under 25 KB, 6x smaller than raw, and decodes exactly", len(disk) == n_files + 1 and len(fl) < 25000 and fi == bytes(flat) and sum(ff) == 300, (len(fl), sum(ff)))
import os
if os.environ.get("SR_DUMP"):
    open(os.environ["SR_DUMP"], "wb").write(fl); open(os.environ["SR_DUMP"] + ".raw", "wb").write(bytes(flat))
print("fails:", fails)
sys.exit(1 if fails else 0)
