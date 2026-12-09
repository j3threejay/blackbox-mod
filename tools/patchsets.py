"""The patch sets of the mod, their dependencies and the presets. Single source of truth for tools/combo.py (build + test a combination),
for docs/patch-sets.md (generated: `python3 tools/combo.py table`) and for the web patcher's export.

How the image is made: `build.sh` compiles ALL the code into one block (the cave); every set in patches/ is only a list of hooks (a few bytes each in the stock
image) that point into it, plus `cave` itself, which appends the block. So choosing sets chooses which hooks exist, never how much code is in the image.

Fields:
  requires  hard dependency: the set is never offered, built or tested without these (its hooks call code that needs the other set's hooks to have set
            things up, or it is only a part of the other set's feature).
  mcl       needs the MCL blob (out/mcl.bin, built by tools/mcl/build_blob.sh / build_mcl.sh from the MCL checkout).
  evidence  where the dependency is known from. "doc" = the module's docstring says so; "code" = read in src/; "test" = a test builds it.
            None of the `requires` below is proven by a negative test (a build WITHOUT the required set): every test image has the full chain.
            They are the safe rule, and combinations that break it are never offered.
"""

# The order patch.py was always given (and the order the web patcher applies). Measured: the order of the non-MCL sets does not change a byte of the
# image (tools/combo.py verify-order: 20 sets, 7 permutations, identical SHA-256). Only `cave` -> `mclblob` -> `mclsd` is a hard order: mclblob overwrites
# bytes the cave set writes (the 0xFF fill, `mcl_entry`), mclsd's pointers are cave variables.
CANON = ("solo slice duck chord cond filter cpu od comp tools seqfix savexml fx2 munchi b2 looper hide_looper hide_samplr hide_trig hide_drone clkmon screenrec lira lirarec lirasave crash cave "
         "mclblob mclsd").split()

SETS = {
    # ---- 3.1.n: each one only needs the cave -------------------------------------------------------------------------------------------------------
    "solo":     dict(feature="core", title="Mixer Solo", requires=[], evidence="doc"),
    "slice":    dict(feature="core", title="Slicer knobs (Start / End / Zoom)", requires=[], evidence="doc"),
    "duck":     dict(feature="core", title="Pad-1 ducker (EXP1 / EXP2 / PUMP / LINR)", requires=[], evidence="doc"),
    "chord":    dict(feature="core", title="Keys chords", requires=[], evidence="doc"),
    "cond":     dict(feature="core", title="Note conditions 1:2 .. 8:8", requires=[], evidence="doc"),
    "filter":   dict(feature="core", title="Fidelity (crunch, machine modes) + 24 dB filter", requires=["comp"], evidence="doc"),
    "cpu":      dict(feature="core", title="CPU meter; boots the MCL blob when there is one", requires=[], evidence="doc"),
    "od":       dict(feature="core", title="Saturation", requires=["comp"], evidence="doc"),
    "comp":     dict(feature="core", title="Master compressor models + registers the Tools settings", requires=[], evidence="doc"),
    "seqfix":   dict(feature="core", title="Sequencer: note just ahead of the playhead plays", requires=[], evidence="doc"),
    "savexml":  dict(feature="core", title="Save / Save As / Pack written by streaming (stock ran out of memory on big projects and restarted)", requires=[], evidence="test"),
    "fx2":      dict(feature="core", title="Reverb Type (Plate / Room)", requires=[], evidence="doc"),
    "munchi":   dict(feature="core", title="Delay Type (Delay / Munchi)", requires=[], evidence="doc"),
    # ---- the machines ---------------------------------------------------------------------------------------------------------------------------------
    "tools":    dict(feature="tools", title="Tools settings: Mono Input, ELIRA-8 / SMPLER Out, Machine Filters, Clock Out 2, Clock Level",
                     requires=["comp"], evidence="doc",
                     note="comp registers the settings, tools only shows them. Without a machine the settings do nothing useful."),
    "b2":       dict(feature="bank2", title="Flash bank 2: the card loader for BBEXTRA.BIN (the machines' code), which every machine needs", requires=["cpu"], evidence="code",
                     note="Needs `cpu`: its boot hook forgets last boot's pairing verdict (b2_boot) and copies the core's ITCM code. On some units the stock installer writes flash bank 1 only, so the machines are a second file the unit programs into bank 2 itself (src/b2.h). Hooks the disk task's file loop."),
    "looper":   dict(feature="looper", title="BLOOP 45000, and the doorway to the SMPLER, TRIG (Trigger2MIDI), ELIRA-8 and MCL pages",
                     requires=["solo", "b2", "seqfix", "munchi"], evidence="doc+code",
                     note="Needs `seqfix` (its hooks hand the sequencer's clock to BLOOP 45000, SMPLER and Trigger2MIDI: looper_clock, t2m_seq) and `munchi` (its delay hook joins the BLOOP 45000 delay send into the delay: looper_fx_inject). The SONG button cycles BLOOP 45000 -> SMPLER -> TRIG -> ELIRA-8 -> (MCL) -> stock song screen (solo.c solo_song_pressed). All those pages are tabs of "
                          "BLOOP 45000 page (looper_page.c), so SMPLER, Trigger2MIDI and the ELIRA-8 page cannot be left out while `looper` is in, nor offered without it."),
    # The pages the `looper` hooks host. Without any of these sets every page is there; each one takes its page out of the SONG round, BACK, MIX and the pad
    # recorder's Rec Input list. Markers: patches/cave.py sets the bytes (bb_hide) from the set list.
    "hide_looper": dict(feature="pages", title="Leave out BLOOP 45000 page (MAIN / FX / SETUP / MORE)", requires=["looper"], evidence="code"),
    "hide_samplr": dict(feature="pages", title="Leave out the SMPLER page", requires=["looper"], evidence="code"),
    "hide_trig":   dict(feature="pages", title="Leave out the Trigger2MIDI page", requires=["looper"], evidence="code"),
    "hide_drone":  dict(feature="pages", title="Leave out the ELIRA-8 page", requires=["looper"], evidence="code",
                        note="Without `hide_drone` the ELIRA-8 page is in the round, and it needs the engine: `lira` (see PAGE_NEEDS)."),
    "screenrec": dict(feature="diag", title="Screen recorder (Tools: Screen Rec) -> SCRNnnnn.BBS on the card", requires=["tools", "looper"], evidence="test",
                      note="The setting is registered by comp; this shows it on the Clock page. The code lives with the machines (bank 2)."),
    "clkmon":   dict(feature="diag", title="MIDI clock monitor (diagnostics)", requires=["looper"], evidence="doc"),
    "lira":     dict(feature="drone", title="ELIRA-8 engine: Fidelity LIRA on Sample pads, MIDI learn", requires=["filter", "b2"], evidence="code",
                     note="Needs `filter`: ELIRA-8's controls and memory are registered by lira_register, which only the filter set's Fidelity hook (filter.c interp_register) calls; without it every ELIRA-8 button is dead (reported 5 Dec; the emulator tests call the functions directly and do not run that boot call). With Pad Sound on Stock (the default) the filter set does not change the sound. The ELIRA-8 page itself is part of `looper`; without `looper` the engine is only the pad mode."),
    "lirarec":  dict(feature="drone", title="Record ELIRA-8 / BLOOP 45000 / SMPLER onto a pad (Rec Input)", requires=["b2"], evidence="test",
                     note="Does not need `lira`: test_lira_rec passes on an image without it (checked). The list only offers the machines whose page is in the image."),
    "lirasave": dict(feature="save", title="Save ELIRA-8 / BLOOP 45000 / SMPLER / Trigger2MIDI settings with the project (bbmod.bin, bbgen.bin) and the SAVE buttons",
                     requires=["b2"], evidence="test",
                     note="Comes with every part (tools/combo.py from_parts). Does not need `lira`: the state is allocated by a `filter` hook, and test_lira_save / test_lira_roundtrip pass on an image with `lirasave` and no `lira` (checked). Shares two hook points in the card task (0x080743E8, 0x0807443E) with `mclsd`: with both in the image the cave's hook runs first and calls MCL's."),
    "crash":    dict(feature="diag", title="Restart record (fault vectors, watchdog stamps)", requires=[], evidence="doc"),
    "cave":     dict(feature="base", title="The compiled code (all of it) + the 3.1.<letter> version string", requires=[], evidence="doc"),
    # ---- MCL -----------------------------------------------------------------------------------------------------------------------------------------
    "mclblob":  dict(feature="mcl", title="MCL 5.10+ program (separate block, ~402 KB) + its MIDI / clock hooks", requires=["looper", "cpu"], mcl=True, evidence="doc+code",
                     note="Needs `looper` (the MCL page is a tab of it) and `cpu` (cpu_boot starts the blob). Must be applied after `cave`."),
    "mclsd":    dict(feature="mcl", title="SD card access for MCL", requires=["mclblob"], mcl=True, evidence="doc",
                     note="TWO forms: with `lirasave` in the image it writes cave variables (the chain above), without it it hooks the card task itself. The form is chosen by "
                          "whether `lirasave` is in the list (patches/mclsd.py reads sys.argv), so a per-set export needs both."),
}

# Not offered (test images only): mclpad (flash window test), mclspy (SD recon), version_tag (bootloader test).
TEST_ONLY = ["mclpad", "mclspy", "version_tag"]

CORE = [s for s in CANON if s in SETS and SETS[s]["feature"] == "core"]

# The 3.1.n features as the page offers them: each can be left out (the machines do not need them, except what `requires` pulls in: Mixer Solo and the CPU meter's boot hook
# for the looper host and the bank 2 loader, the Fidelity / filter hooks for ELIRA-8, the compressor's settings for the Tools page). Unticked = the stock sound and screens.
CORE_FEATURES = {
    "solo":   dict(title="Mixer Solo", sets=["solo"]),
    "slice":  dict(title="Slicer knobs (Start / End / Zoom)", sets=["slice"]),
    "duck":   dict(title="Pad-1 ducker", sets=["duck"]),
    "chord":  dict(title="Keys chords", sets=["chord"]),
    "cond":   dict(title="Note conditions 1:2 .. 8:8", sets=["cond"]),
    "filter": dict(title="Fidelity modes and the state-variable pad filter (changes how some stock presets sound)", sets=["filter"]),
    "od":     dict(title="Saturation: a softer pad overdrive (changes how some stock presets sound)", sets=["od"]),
    "comp":   dict(title="Master compressor models", sets=["comp"]),
    "fx2":    dict(title="Reverb Type (Plate / Room)", sets=["fx2"]),
    "munchi": dict(title="Delay Type (Delay / Munchi)", sets=["munchi"]),
    "seqfix": dict(title="Sequencer: a note just ahead of the playhead plays", sets=["seqfix"]),
    "savexml": dict(title="Save / Save As / Pack by streaming (big projects)", sets=["savexml"]),
    "cpu":    dict(title="CPU meter on the version label", sets=["cpu"]),
}
assert sorted(s for f in CORE_FEATURES.values() for s in f["sets"]) == sorted(CORE), "every core set is a core feature"

# Presets: the combinations that are tested and offered. A preset is a list of sets; requirements are added by tools/combo.py.
# All the machine pages (BLOOP 45000, SMPLER, TRIG, ELIRA-8) come together with `looper` (see its note); the presets below differ by what is wired around them.
PRESETS = {
    "core":        dict(title="3.1.n features only (no machines)", sets=CORE),
    "looper-family": dict(title="BLOOP 45000, SMPLER, Trigger2MIDI + Tools settings (no ELIRA-8)", sets=CORE + ["tools", "looper", "hide_drone", "lirasave"]),
    "drone-family": dict(title="ELIRA-8 with BLOOP 45000, SMPLER, Trigger2MIDI", sets=CORE + ["tools", "looper", "lira", "lirarec", "lirasave"]),
    "all":         dict(title="Everything except MCL", sets=CORE + ["tools", "looper", "clkmon", "lira", "lirarec", "lirasave", "crash"]),
    "all+mcl":     dict(title="Everything with MCL", sets=CORE + ["tools", "looper", "clkmon", "lira", "lirarec", "lirasave", "crash", "mclblob", "mclsd"],
                        experimental=True),
}

CAVE_LIMIT = 0xE188          # bytes, src/cave.ld.in CAVE (the core: ends at the end of flash bank 1)
MCL_BLOB_RANGE = (300_000, 450_000)   # the real MCL program is ~402,000 bytes (5.10+; 5.02+ was ~386,000); the SD test build is ~19,000

# A page that is NOT hidden needs these sets too (the page is useless or unsafe without its engine). Checked by tools/combo.py problems().
PAGE_NEEDS = {"drone": ["lira"]}          # no `hide_drone` -> `lira`
# The parts a user picks, and what each one is made of. `looper` (the host) comes with any page; a part that is not picked gets its hide_ set (MCL has none: no blob, no page).
FEATURES = {
    "looper": dict(title="BLOOP 45000", sets=[], hide="hide_looper"),
    "samplr": dict(title="SMPLER", sets=[], hide="hide_samplr"),
    "trig":   dict(title="Trigger2MIDI", sets=[], hide="hide_trig"),
    "drone":  dict(title="ELIRA-8", sets=["lira"], hide="hide_drone"),
    "mcl":    dict(title="MCL", sets=["mclblob", "mclsd"], hide=None),
}
# Add-ons: independent switches on top of the parts.
ADDONS = {
    "tools": dict(title="Tools settings", sets=["tools"]),
    "rec":   dict(title="Record ELIRA-8 / BLOOP 45000 / SMPLER onto a pad", sets=["lirarec"]),
    "clkmon": dict(title="MIDI clock monitor", sets=["looper", "clkmon"], group="diagnostics"),
    "screenrec": dict(title="Screen recorder", sets=["tools", "looper", "screenrec"], group="diagnostics"),
    "crash": dict(title="Restart record", sets=["crash"], group="diagnostics"),
}

# Tests that walk several pages need those pages in the image (they fail on a combination that leaves one out, by design: SONG then ends earlier). They are "n/a"
# there; the page logic of every combination is covered by test_pages.py (all 16 sets of hidden pages, with and without MCL). MCL is not needed: they fake its blob.
TEST_PAGES = {
    "test_looper.py": ["looper", "samplr", "trig", "drone"],
    "test_t2m_page.py": ["looper", "samplr", "trig", "drone"],
    "test_lira_screen.py": ["looper", "samplr", "trig", "drone"],
    "test_lira_rec.py": ["looper", "samplr", "drone"],
}

assert not set(PRESETS) & set(SETS), "a preset must not share a set's name (tools/combo.py would expand the wrong one)"

# Slow tests whose result cannot depend on which parts are picked (they test hooks every combination has). They run in the full runs (presets, single parts), not in --fast.
SLOW_CORE_ONLY = ["test_savexml.py"]
