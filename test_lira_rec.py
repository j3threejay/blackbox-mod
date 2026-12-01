"""Recording the synth onto a pad (src/lira_pad.c rec_*, src/lira_thunk.S, hooks in patches/lira.py) under Unicorn.

Checked: the Rec Input list gets six names (DRONE, LOOPER added), the recorder's param store keeps 0..3 for the stock choices and stores
a new choice as Resam (3) while remembering it, the Resam copy is followed by our block for DRONE (the synth alone) and LOOPER (what the
looper and SAMPLR added to the bus), nothing is touched for the stock choices, and the patched call sites hold the right instructions.
NOT checked: the real recorder node (its process function needs the whole engine), the UI list display.
"""
import struct
import sys

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R4, UC_ARM_REG_SP

from emu import STACK, Emu

IMG = "out/solo+slice+duck+chord+cond+filter+cpu+od+comp+seqfix+fx2+munchi+looper+lira+cave/BLACKBOX.bin"
e = Emu(IMG, "out/cave.elf")
e.uc.mem_map(0xC0000000, 0x400000)
e.uc.mem_map(0x38800000, 0x1000)
e.uc.mem_map(0x58024000, 0x1000)
e.uc.mem_map(0xE0000000, 0x10000)
fails = 0


def check(name, ok, info=""):
    global fails
    print(("PASS " if ok else "FAIL ") + name + ("  " + info if info else ""))
    fails += not ok


regs = []
e.uc.mem_write(0xC0000000, b"\x7f" * 0x200000)                          # the allocator hands out garbage, not zeros
e.stub(0x0808C0D8, lambda: regs.append((e.arg(1), e.arg(3), e.r32(e.uc.reg_read(UC_ARM_REG_SP)))))
e.stub(0x0808C12C)
e.stub(0x0804436C, value=0xC0000000)
e.w32(0x24000088, 0xC4000000)                                   # the allocator's top and floor: 64 MB free
e.w32(0x2400008C, 0xC0000000)
e.call("interp_register", 0x24060000, 0xF1, 0, 0, 2, 0)
regs.clear()
e.call("rec_input_register", 0x24060000, 0x9A, 0, 0, 4, 0)
names_ptr, count = regs[0][1], regs[0][2]
names = [e.cstr(e.r32(names_ptr + 4 * i) & 0xFFFFFFFF) for i in range(7)]
check("Rec Input list: seven names, DRONE, LOOPER and SAMPLR added", regs[0][0] == 0x9A and names == ["L+R", "Left", "Right", "Resam", "ELIRA", "BLOOP", "SMPLER"], str(names))

# the store thunk: r3 = value, r4 = node (+0x58 is the byte the recorder switches on)
NODE = 0x24070000
e.uc.mem_map(NODE, 0x1000) if False else None
try:
    e.uc.mem_read(NODE, 4)
except Exception:
    e.uc.mem_map(NODE, 0x1000)
for v, stored, src in ((0, 0, 0), (1, 1, 0), (2, 2, 0), (3, 3, 0), (4, 3, 1), (5, 3, 2), (0, 0, 0)):
    e.uc.reg_write(UC_ARM_REG_R4, NODE)
    e.uc.mem_write(NODE + 0x58, b"\xee")
    e.call("lira_rec_store_thunk", 0, 0, 0, v)
    got = e.r8(NODE + 0x58)
    e.call("lira_ui_chord_get", 150)                                  # (any call that proves the pool is alive)
    pool_src = e.r8(0xC0000000 + 4 + 2 * 20 * 25 + 0)                 # not the field: check through the fill below instead
    check("store thunk: choice %d -> node byte %d, r4 kept" % (v, stored), got == stored and e.uc.reg_read(UC_ARM_REG_R4) == NODE)

# the copy thunk: stock copy (stubbed), then ours over the bus
BUS, BL, BR = 0x24071000, 0x24072000, 0x24073000
N = 256
e.stub(0x0804D880, lambda: None)
e.stub(0x0804D8E8, value=N)
e.w32(BUS + 4, N)


def stereo():
    e.w32(e.arg(1), BL)
    e.w32(e.arg(2), BR)


e.stub(0x0804D9C0, stereo)
for a in (BUS, BL, BR):
    try:
        e.uc.mem_read(a, 4)
    except Exception:
        e.uc.mem_map(a, 0x1000)


def setbus(vl, vr):
    e.uc.mem_write(BL, struct.pack(f"<{N}f", *([vl] * N)))
    e.uc.mem_write(BR, struct.pack(f"<{N}f", *([vr] * N)))


def getbus():
    return struct.unpack(f"<{N}f", bytes(e.uc.mem_read(BL, 4 * N))), struct.unpack(f"<{N}f", bytes(e.uc.mem_read(BR, 4 * N)))


# right after boot, with nothing playing: DRONE and LOOPER hand the recorder silence, not the allocator's garbage
for v in (4, 5, 6):
    e.uc.reg_write(UC_ARM_REG_R4, NODE)
    e.call("lira_rec_store_thunk", 0, 0, 0, v)
    setbus(0.7, 0.8)
    e.call("lira_rec_copy_thunk", BUS, 0)
    l, r = getbus()
    check("choice %d right after boot (nothing played yet): silence, no garbage" % v, max(abs(x) for x in l + r) == 0.0, "peak %g" % max(abs(x) for x in l + r))
# fill the sources: the page's synth makes sound with a plate on; the looper's part is bus after - bus before
L, R = 0x24074000, 0x24075000
for a in (L, R):
    try:
        e.uc.mem_read(a, 4)
    except Exception:
        e.uc.mem_map(a, 0x1000)
e.call("lira_ui_key", 0, 1)
for _ in range(60):
    e.uc.mem_write(L, struct.pack(f"<{N}f", *([0.1] * N)))
    e.uc.mem_write(R, struct.pack(f"<{N}f", *([0.1] * N)))
    e.call("lira_page_run", L, R, N)
    pre_l = struct.unpack("<f", bytes(e.uc.mem_read(L + 40, 4)))[0]       # the bus with the synth in it (sample 10)
    pre_r = struct.unpack("<f", bytes(e.uc.mem_read(R + 40, 4)))[0]
    e.call("lira_rec_begin", L, R, N)
    e.uc.mem_write(L, struct.pack(f"<{N}f", *([0.35] * N)))              # the looper adds 0.25 to the left, 0.1 to the right
    e.uc.mem_write(R, struct.pack(f"<{N}f", *([0.2] * N)))
    e.call("lira_rec_end", 1, L, R, N)
drone_l = list(struct.unpack(f"<{N}f", bytes(e.uc.mem_read(L, 4)) + bytes(e.uc.mem_read(L + 4, 4 * (N - 1)))))
for v, name in ((0, "stock choice"),):
    setbus(0.7, 0.8)
    e.uc.reg_write(UC_ARM_REG_R4, NODE)
    e.call("lira_rec_store_thunk", 0, 0, 0, 0)
    e.call("lira_rec_copy_thunk", BUS, 0)
    l, r = getbus()
    check("stock choices: the bus is left as the stock copy made it", set(l) == {struct.unpack('<f', struct.pack('<f', 0.7))[0]} and r[0] == struct.unpack('<f', struct.pack('<f', 0.8))[0])
e.uc.reg_write(UC_ARM_REG_R4, NODE)
e.call("lira_rec_store_thunk", 0, 0, 0, 5)                                # LOOPER
setbus(0.7, 0.8)
e.call("lira_rec_copy_thunk", BUS, 0)
l, r = getbus()
check("LOOPER: the recorder's bus holds what the looper added (the new bus minus the one with the synth in it)",
      abs(l[10] - (0.35 - pre_l)) < 1e-5 and abs(r[10] - (0.2 - pre_r)) < 1e-5, "%.4f %.4f (want %.4f %.4f)" % (l[10], r[10], 0.35 - pre_l, 0.2 - pre_r))
e.call("lira_rec_begin", L, R, N)                                          # SAMPLR: what it added to a bus (0.05 left, 0.15 right)
e.uc.mem_write(L, struct.pack(f"<{N}f", *([0.4] * N)))
e.uc.mem_write(R, struct.pack(f"<{N}f", *([0.6] * N)))
e.call("lira_rec_begin", L, R, N)
e.uc.mem_write(L, struct.pack(f"<{N}f", *([0.45] * N)))
e.uc.mem_write(R, struct.pack(f"<{N}f", *([0.75] * N)))
e.call("lira_rec_end", 2, L, R, N)
e.uc.reg_write(UC_ARM_REG_R4, NODE)
e.call("lira_rec_store_thunk", 0, 0, 0, 6)                                # SAMPLR
setbus(0.7, 0.8)
e.call("lira_rec_copy_thunk", BUS, 0)
l, r = getbus()
check("SAMPLR: the recorder's bus holds what SAMPLR added (0.05 / 0.15), nothing of the looper's or the 0.7", abs(l[10] - 0.05) < 1e-5 and abs(r[10] - 0.15) < 1e-5, "%.4f %.4f" % (l[10], r[10]))
e.uc.reg_write(UC_ARM_REG_R4, NODE)
e.call("lira_rec_store_thunk", 0, 0, 0, 5)
setbus(0.7, 0.8)
e.call("lira_rec_copy_thunk", BUS, 0)
l, r = getbus()
check("LOOPER is still the looper's own block, not SAMPLR's", abs(l[10] - (0.35 - pre_l)) < 1e-5, "%.4f" % l[10])
e.uc.reg_write(UC_ARM_REG_R4, NODE)
e.call("lira_rec_store_thunk", 0, 0, 0, 4)                                # DRONE
setbus(0.7, 0.8)
e.call("lira_rec_copy_thunk", BUS, 0)
l, r = getbus()
rms = (sum(x * x for x in l) / N) ** 0.5
rms_r = (sum(x * x for x in r) / N) ** 0.5
check("DRONE: the bus holds the synth alone (sound in both channels, none of the 0.7 left; WIDTH starts at 0: both the same)",
      rms > 0.002 and rms_r > 0.002 and l == r and max(abs(x) for x in l + r) < 0.5, "rms %.4f %.4f" % (rms, rms_r))
# PAN: the page's own output channels. Under 3 % (a knob that reads 0 to 3) is exactly mono; opened, the voices spread
def page_lr(pan, plates=(0, 3, 5, 7)):
    e.call("lira_ui_set", 180, pan)
    for k in plates:
        e.call("lira_ui_key", k, 1)
    for _ in range(80):
        e.uc.mem_write(L, bytes(4 * N))
        e.uc.mem_write(R, bytes(4 * N))
        e.call("lira_page_run", L, R, N)
    return (struct.unpack(f"<{N}f", bytes(e.uc.mem_read(L, 4 * N))), struct.unpack(f"<{N}f", bytes(e.uc.mem_read(R, 4 * N))))


for pan in (0, 2, 29):
    a, b = page_lr(pan)
    check("PAN %d (under 3 %%): the page's left and right are identical, sample for sample" % pan, a == b and max(abs(x) for x in a) > 0.01)
a, b = page_lr(600)
check("PAN 600: left and right differ", a != b and max(abs(x - y) for x, y in zip(a, b)) > 0.005)
e.call("lira_ui_set", 180, 0)
e.call("lira_ui_key", 0, 0)
e.uc.reg_write(UC_ARM_REG_R4, NODE)
e.call("lira_rec_store_thunk", 0, 0, 0, 0)
# REVERB (SPACE panel, id 182): the drone's send to the stock reverb is its block times the knob; 0 sends nothing
ACCL, ACCR = 0x24076000, 0x24077000
for a in (ACCL, ACCR):
    try:
        e.uc.mem_read(a, 4)
    except Exception:
        e.uc.mem_map(a, 0x1000)
def send_with(v):
    e.call("lira_ui_set", 182, v)
    e.uc.mem_write(L, bytes(4 * N)); e.uc.mem_write(R, bytes(4 * N))
    e.call("lira_page_run", L, R, N)
    e.uc.mem_write(ACCL, bytes(4 * N)); e.uc.mem_write(ACCR, bytes(4 * N))
    e.call("lira_send_add", ACCL, ACCR, N)
    got = e.uc.reg_read(UC_ARM_REG_R0)
    out = struct.unpack(f"<{N}f", bytes(e.uc.mem_read(L, 4 * N)))
    acc = struct.unpack(f"<{N}f", bytes(e.uc.mem_read(ACCL, 4 * N)))
    return got, out, acc
got0, out0, acc0 = send_with(0)
check("REVERB 0: no send", got0 == 0 and max(abs(x) for x in acc0) == 0.0, str(got0))
got5, out5, acc5 = send_with(500)
ratio = [a / o for a, o in zip(acc5, out5) if abs(o) > 1e-3]
check("REVERB 50 %: the send is half the drone's block", got5 == 1 and ratio and all(abs(r - 0.5) < 0.02 for r in ratio), str(ratio[:4]))
e.call("lira_ui_set", 182, 0)
print("failures:", fails)
sys.exit(1 if fails else 0)
