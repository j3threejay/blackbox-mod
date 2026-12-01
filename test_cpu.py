"""CPU meter under Unicorn.

Real firmware runs for: the text-object setter (string copy + dirty flag) on fake label text objects.
Stubbed: the FreeRTOS queue wait (advances a fake DWT cycle counter), the label setter.
NOT checked: that the DWT counter runs on the unit, the label redraw, and which screen shows which label (hardware).
"""
import struct
import sys

import re
from emu import Emu

e = Emu("out/solo+slice+duck+chord+cond+filter+cpu+od+comp+seqfix+fx2+munchi+cave/BLACKBOX.bin", "out/cave.elf")
e.uc.mem_write(e.sym["cpu_long_label"], b"\x01")      # (the image shows just the tag; these tests read the long readout)
V = e.cstr(0x080CF290)                          # "3.1.x" of this build
e.uc.mem_map(0xE0000000, 0x100000)
e.uc.mem_map(0x38800000, 0x1000)               # backup SRAM: the looper's state (its status joins the label)
e.uc.mem_map(0x58024000, 0x1000)               # RCC / PWR
MCL = e.r32(0x08120000) == 0x424C434D             # an image with the MCL program: its status text ends every label (mcl_rt.cpp mcl_status_text)
if MCL:
    e.uc.mem_map(0xC3F80000, 0x80000)          # (its SDRAM, which that text may read)


def no_mcl(t):
    """the label without MCL's status word at its end (' Mok', ' M2', ...): these tests are about the readout before it"""
    return re.sub(r" M\S*$", "", t) if MCL else t
CYC, STATE = 0xE0001004, 0x2405FFD0
TEXT = [0x24060000, 0x24061000, 0x24062000]
clock = {"busy": 0, "idle": 0, "got": 1}
EXT_TOP, EXT_FLOOR = 0x24000088, 0x2400008C     # SDRAM allocator: free = top - floor (stock FUN_080443f0)
e.w32(EXT_TOP, 0xC4000000)
e.w32(EXT_FLOOR, 0xC4000000 - 41 * 1024 * 1024 - 5000)
LS = " L-" if e.r32(0x08100000) == 0x21324242 else " "
MB = " 41M L-" if e.r32(0x08100000) == 0x21324242 else " 41M "   # (without a bank 2 payload the looper adds nothing to the label)                                  # free SDRAM, then the looper status (never ran here)


def cyc():
    return e.r32(CYC) & 0xFFFFFFFF


def receive():
    e.w32(CYC, cyc() + clock["idle"])
    e.calls.append(("wait", e.arg(0), e.arg(2)))
    e.ret(clock["got"])


e.stubs[0x08088756] = receive
e.stub(0x080A3DEC)


def block(busy, idle):
    """One audio period: the task works `busy` cycles, then waits `idle` cycles for the next interrupt."""
    clock["idle"] = idle
    e.w32(CYC, cyc() + busy)
    return e.call("cpu_wait", 0x24001F00, 0x24001F80, 2000, 0)


def text(i):
    return no_mcl(e.cstr(TEXT[i] + 0x31))


def labels(init=None):
    init = init or V
    for t in TEXT:
        e.uc.mem_write(t, bytes(0x60))
        e.uc.mem_write(t + 0x31, init.encode() + b"\0")
    e.call("cpu_label_a", TEXT[0] - 0x34, 0x080CF290)
    e.call("cpu_text_b", TEXT[1], 0x080CF290)
    e.call("cpu_text_c", TEXT[2], 0x080CF290)


fails = 0


def check(label, cond, detail=""):
    global fails
    print(("PASS " if cond else "FAIL ") + label + (f"  [{detail}]" if not cond else ""))
    fails += not cond


e.uc.mem_write(STATE, b"\xa5" * 36)            # patch RAM is not zeroed at boot
e.w32(CYC, 123456)
labels()
check("labels built at boot are remembered (all three) and keep the version text", all(e.r32(STATE + 24 + 4 * i) == TEXT[i] for i in range(3)) and text(1) == V + MB, [hex(e.r32(STATE + 24 + 4 * i)) for i in range(3)])
e.uc.mem_write(e.sym["cpu_long_label"], b"\x00")
labels()
check("the image's default: the labels show just the tag (the long readout garbled the Tools screen's boxes)", text(0) == V and text(1) == V and text(2) == V, (text(0), text(1), text(2)))
e.uc.mem_write(e.sym["cpu_long_label"], b"\x01")
labels()
e.uc.mem_write(0x24063000, b"other\0")
e.call("cpu_text_b", TEXT[1], 0x24063000)
check("a constructor call with some other string passes it through untouched", text(1) == "other", text(1))
labels()
check("cycle counter switched on (TRCENA, unlock, CYCCNTENA)", e.r32(0xE000EDFC) & (1 << 24) and e.r32(0xE0001FB0) & 0xFFFFFFFF == 0xC5ACCE55 and e.r32(0xE0001000) & 1)

PERIOD = 2_560_000                              # 5.33 ms at 480 MHz
c = block(0, PERIOD)
check("the wait itself is passed through unchanged", c[0] == ("wait", 0x24001F00, 2000))
for i in range(187):
    block(PERIOD * 30 // 100, PERIOD * 70 // 100)
check("before a full second: labels keep what they were built with (version + free SDRAM)", text(1) == V + MB, text(1))
block(PERIOD * 30 // 100, PERIOD * 70 // 100)
check("after 188 blocks at 30% busy: '3.1.x 30/30%' on every label", [text(i) for i in range(3)] == [V + " 30/30%" + MB] * 3, [text(i) for i in range(3)])
check("the label's own dirty flag is set by the stock setter", e.r8(TEXT[1] + 0x55) == 1 or e.r8(TEXT[1] + 0x56) == 1)

for i in range(188):
    busy = 80 if i == 50 else 40
    block(PERIOD * busy // 100, PERIOD * (100 - busy) // 100)
check("one heavy block in a second: average 40%, peak 80%", text(1) == V + " 40/80%" + MB, text(1))

for i in range(188):
    block(PERIOD * 120 // 100, PERIOD * 5 // 100)
check("overrun (work longer than a period): reads over 100%", text(1).endswith("/96%" + MB) or int(text(1).split()[1].split("/")[0]) > 90, text(1))

clock["got"] = 0
block(10_000, PERIOD * 400)                     # a 2 s timeout with no interrupt (audio stopped)
clock["got"] = 1
block(0, PERIOD)
for i in range(188):
    block(PERIOD // 10, PERIOD * 9 // 10)
check("after a wait that timed out, the next second measures cleanly again (10/10%)", text(1) == V + " 10/10%" + MB, text(1))

e.w32(CYC, 0xFFFFFFFF - PERIOD * (188 + 50))   # wraps during the second report; the jump itself is absorbed by the first
for i in range(188 * 2):
    block(PERIOD // 4, PERIOD * 3 // 4)
check("cycle counter wrapping past 2^32 does not disturb the reading (25/25%)", text(1) == V + " 25/25%" + MB, text(1))

e.uc.mem_write(TEXT[2] + 0x31, b"\x13\x37garbage\0")
for i in range(188):
    block(PERIOD // 2, PERIOD // 2)
check("a remembered pointer whose text no longer says 3.1. is not written", text(2) == "\x13\x37garbage" and text(1) == V + " 50/50%" + MB, (text(2), text(1)))
e.w32(STATE + 24, 0x08001234)
for i in range(188):
    block(PERIOD // 2, PERIOD // 2)
check("a pointer outside RAM is skipped, the others still update", text(1) == V + " 50/50%" + MB)

# --- the global cell's name: what the screens actually show
APP, ADDR, INFO = 0x24020088, 0x24070000, 0x24071000
e.uc.mem_write(ADDR, struct.pack("<IH", 0, 0x40))
e.uc.mem_write(INFO, b"\xee" * 0x60)
e.w32(APP + 0xE988, 12 * 1024 * 1024)           # memory figure the stock code formats next to the name
e.w32(APP + 0xE98C, 0)
e.stub(0x080C89F4, lambda: e.calls.append(("fmt", e.arg(0))))
c = e.call(0x0809AD74, APP, ADDR, INFO)
check("global cell info (stock function, patched copy): name reads version + load", no_mcl(e.cstr(INFO)) == V + " 50/50%" + MB, no_mcl(e.cstr(INFO)))
check("...and the stock code still formats its size field after it (at +0x40)", ("fmt", INFO + 0x40) in c, c)
check("name text stays well inside its 64 bytes", len(no_mcl(e.cstr(INFO))) < 24, no_mcl(e.cstr(INFO)))   # (two-character builds: 3.1.AA)

e.uc.mem_write(STATE, b"\xa5" * 36)            # fresh boot
e.w32(CYC, 777)
clock["idle"] = 0
for i in range(376):
    e.call("cpu_wait", 0x24001F00, 0x24001F80, 2000, 0)  # cycle counter never moves
e.call(0x0809AD74, APP, ADDR, INFO)
check("cycle counter dead: shows '--%' instead of nothing", no_mcl(e.cstr(INFO)) == V + " --%" + MB, no_mcl(e.cstr(INFO)))
e.uc.mem_write(STATE, b"\xa5" * 36)
e.call(0x0809AD74, APP, ADDR, INFO)
e.w32(EXT_FLOOR, 0xC4000000 - 3 * 1024 * 1024)
e.uc.mem_write(STATE, b"\xa5" * 36)
e.w32(CYC, 777)
for i in range(376):
    e.call("cpu_wait", 0x24001F00, 0x24001F80, 2000, 0)
e.call(0x0809AD74, APP, ADDR, INFO)
check("free SDRAM is read live from the stock allocator (3M after an allocation)", no_mcl(e.cstr(INFO)) == V + " --% 3M" + LS, no_mcl(e.cstr(INFO)))
e.uc.mem_write(STATE, b"\xa5" * 36)
e.call(0x0809AD74, APP, ADDR, INFO)
check("before anything is measured: version + free SDRAM + looper status", no_mcl(e.cstr(INFO)) == V + " 3M" + LS, no_mcl(e.cstr(INFO)))

# --- every boot (a watchdog or software reset keeps the RAM): main()'s FIRST call clears the magic, so start() runs once per boot, at the first
#     label constructor (the app object's constructor, still in main, builds the screens: 0x0808be4c -> 0x080ae8f0 / 0x080c70b8).
#     m9f..m9r cleared it at main's last call (0x0804428c), after those constructors: MCL booted twice, the second time over its live task.
from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs
img = open("out/solo+slice+duck+chord+cond+filter+cpu+od+comp+seqfix+fx2+munchi+cave/BLACKBOX.bin", "rb").read()
stock = open("firmware/BLACKBOX-3.1.9.bin", "rb").read()
dis = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
ins = next(dis.disasm(img[0x0804418C - 0x08040000:0x0804418C - 0x08040000 + 4], 0x0804418C))
check("main()'s first call (0x0804418c) goes to cpu_boot", ins.mnemonic == "bl" and int(ins.op_str.lstrip("#"), 16) == e.sym["cpu_boot"], ins.op_str)
check("main()'s call at 0x0804428c is the stock one again", img[0x0804428C - 0x08040000:][:4] == stock[0x0804428C - 0x08040000:][:4])
ctor = [i for i in dis.disasm(stock[0x0808BE4C - 0x08040000:0x0808BEA4 - 0x08040000], 0x0808BE4C) if i.mnemonic == "bl"]
check("(the app constructor, called in main before 0x0804428c, builds the label screens itself)",
      {0x080AE8F0, 0x080C70B8} <= {int(i.op_str.lstrip("#"), 16) for i in ctor})
called = []
e.stub(0x080778D4, lambda: called.append(1))
e.w32(0x2405FFD0, 0x43505532)
e.call("cpu_boot")
check("cpu_boot clears the state's magic and calls the stock function", e.r32(0x2405FFD0) == 0 and called == [1], (hex(e.r32(0x2405FFD0)), called))
# the audio code linked to run from ITCM (filter_process, od_process, comp_process ...) is copied in by cpu_boot, which every image has: an image without the Looper's hooks
# (no machines picked) has no other copier, and ran the compressor stage out of empty ITCM on its first audio block (a restart loop on the unit). The emulator's own helper
# fills ITCM when it is built, so empty it first.
ia, ib, il = e.sym["__itcm_start"], e.sym["__itcm_end"], e.sym["__itcm_load"]
want = bytes(e.uc.mem_read(il, ib - ia))
e.uc.mem_write(ia, bytes(ib - ia))
check("(ITCM is empty before cpu_boot)", bytes(e.uc.mem_read(ia, ib - ia)) != want)
called.clear()
e.call("cpu_boot")
got = bytes(e.uc.mem_read(ia, ib - ia))
check("cpu_boot copies the ITCM code in from flash (%d bytes), so no image depends on the Looper's hooks for it" % (ib - ia), got == want and len(want) > 1000, (len(got), len(want)))
TEXTP = 0x24060000
e.uc.mem_write(TEXTP, bytes(0x60))
starts = []
e.w32(0x2405FFD0, 0)
for k in range(3):
    e.call("cpu_text_b", TEXTP, 0x080CF290, count=30_000_000)                   # the label constructors: the first runs start(), the others do not
    starts.append(e.r32(0x2405FFD0))
block(1000, 1000000)
check("after cpu_boot: the first label constructor runs start() (magic set), later ones and the audio task's waits leave it alone", starts == [0x43505532] * 3 and e.r32(0x2405FFD0) == 0x43505532, [hex(v) for v in starts])

print(f"\n{fails} failure(s)")
sys.exit(1 if fails else 0)
