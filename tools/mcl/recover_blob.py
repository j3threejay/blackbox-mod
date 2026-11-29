#!/usr/bin/env python3
"""Rebuild out/mcl.bin and out/mcl.elf (only the symbols the patches use, as absolute values) from an old docs/data.json that carries the MCL program.
For when the MCL checkout is not at hand: the blob in that file is the real 5.10+ build and its hooks name every address the patches need.
  python3 tools/mcl/recover_blob.py <(git show 5705211:docs/data.json)
Not a build: replace out/mcl.bin / out/mcl.elf with the output of tools/mcl/build_blob.sh whenever there is one (it has all the symbols the test_mcl_* tests use)."""
import base64
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "patches"))
import b2guard  # noqa: E402

BASE, BLOB_ORG = 0x08040000, 0x08120000
d = json.load(open(sys.argv[1]))
raw = lambda w: base64.b64decode(w["b64"]) if "b64" in w else bytes.fromhex(w["hex"])
blob_w = [w for w in d["sets"]["mclblob"] if w["o"] + BASE == BLOB_ORG]
assert len(blob_w) == 1
blob = raw(blob_w[0])
at = {w["o"] + BASE: raw(w) for w in d["sets"]["mclblob"] if len(raw(w)) == 4}
sd = [raw(w) for w in d["sets"]["mclsd"]]
sym = {"mcl_entry_table": BLOB_ORG}
tgt = lambda a: b2guard._dec(a, at[a])[1]
word = lambda a: int.from_bytes(at[a], "little") & ~1
sym.update(mcl_rx_tap=tgt(0x080446D4), mcl_tx_hook=tgt(0x08044DFC), mcl_usart6_isr=word(0x0804015C), mcl_tim6_isr=word(0x08040118),
           mcl_softq_take=tgt(0x080449C4), bb_tim7_isr=word(0x0804011C), bb_swirq1_isr=word(0x080400B8), bb_swirq2_isr=word(0x080400F0), bb_swirq3_isr=word(0x080400F4),
           mcl_sd_pump=int.from_bytes(sd[0], "little") & ~1, mcl_sd_inner=int.from_bytes(sd[1], "little") & ~1)
assert all(BLOB_ORG <= v < BLOB_ORG + len(blob) for v in sym.values()), sym
os.makedirs(os.path.join(ROOT, "out"), exist_ok=True)
open(os.path.join(ROOT, "out", "mcl.bin"), "wb").write(blob)
src = os.path.join(ROOT, "out", "mcl_empty.S")
open(src, "w").write("    .thumb\n")
subprocess.check_call(["arm-none-eabi-gcc", "-mcpu=cortex-m7", "-mthumb", "-c", "-o", os.path.join(ROOT, "out", "mcl_empty.o"), src])
subprocess.check_call(["arm-none-eabi-ld", "-e", "0", "-o", os.path.join(ROOT, "out", "mcl.elf")] + [f"--defsym={k}={v:#x}" for k, v in sym.items()] + [os.path.join(ROOT, "out", "mcl_empty.o")])
print(f"out/mcl.bin {len(blob):,} bytes, {len(sym)} symbols")
