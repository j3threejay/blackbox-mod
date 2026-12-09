"""Screen recorder (diagnostics): shows the Tools setting "Screen Rec" (Off / On) on the Clock page, 7th id, after tools.py's. Needs `tools` (the page ids) and
a machine (the recorder's code lives with the machines, in the pool lira_pad.c allocates). The setting itself is registered by comp (always)."""
import struct

PATCHES = [
    (0x080EEDF0 + 12, struct.pack("<H", 0), struct.pack("<H", 0x1A8)),
]
