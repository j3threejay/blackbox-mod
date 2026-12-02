"""Tools "Mono Out" (src/looper.c looper_mono_out), under Unicorn: Out 1 left and right become their average; off leaves them alone; Out 2 / 3 that no bus is using are left alone.
NOT checked: the sound on the unit, the Tools page."""
import struct
import subprocess
import sys

from emu import Emu, STACK

SETS = "solo slice duck chord cond filter cpu od comp seqfix fx2 munchi b2 looper lira lirarec lirasave cave".split()
subprocess.run([sys.executable, "patch.py"] + SETS, check=True, capture_output=True)
e = Emu("out/" + "+".join(SETS) + "/FULL.bin", "out/cave.elf")
fails = 0


def check(msg, ok):
    global fails
    print(("PASS " if ok else "FAIL ") + msg)
    fails += not ok


L, R, N = 0x24010000, 0x24011000, 8
def put(l, r):
    e.uc.mem_write(L, struct.pack("<8f", *l)); e.uc.mem_write(R, struct.pack("<8f", *r))
def same(a, b):
    return all(abs(x - y) < 1e-6 for p, q in zip(a, b) for x, y in zip(p, q))


def get():
    return list(struct.unpack("<8f", bytes(e.uc.mem_read(L, 32)))), list(struct.unpack("<8f", bytes(e.uc.mem_read(R, 32))))

def call(o):                         # (bufs, o, n, l, r): the fifth argument goes on the stack, where the call starts
    e.uc.mem_write(STACK, struct.pack('<I', R)); e.call('looper_mono_out', 0, o, N, L)


l0, r0 = [1.0, 0.5, -0.5, 0.0, 0.25, 0.75, -1.0, 0.1], [0.0, 0.5, 0.5, 0.2, -0.25, 0.25, 1.0, 0.1]
avg = [(a + b) / 2 for a, b in zip(l0, r0)]
for o, label in ((0, "off"), (4, "a value outside 1..3")):
    put(l0, r0); call(o)
    check(f"mono out {label}: the block is untouched", same(get(), (l0, r0)))
put(l0, r0); call(1)
l, r = get()
check("Out 1: left and right are both their average", all(abs(a - b) < 1e-6 for a, b in zip(l, avg)) and l == r)
# Out 2 / 3: the stock bus lookup (FUN_0805f37c) hands back a bus that is not in use (frames this block = 0): nothing happens
BUS = 0x24012000
e.uc.mem_write(BUS, struct.pack("<4I", 256, 0, L, R))
e.stub(0x0805F37C, value=BUS)
put(l0, r0); call(2)
check("Out 2 with no bus using it: left alone", same(get(), (l0, r0)))
print(f"{fails} failure(s)")
sys.exit(1 if fails else 0)
