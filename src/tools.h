#ifndef TOOLS_H
#define TOOLS_H
/* General settings of our machines, on the stock Tools pages (src/comp.c registers them, patches/tools.py shows them). */
enum { T_CLKPPQ = 0x1a0, T_CLKLVL, T_MONO, T_DRONEOUT, T_SAMPLROUT, T_FILTERS, T_MONOOUT, T_PADSOUND, T_SCREENREC };
int tools_get(int id);   /* clock out: 0..6 (off, 1, 2, 4, 8, 12, 24 a quarter); level 50..1000 (0 = unregistered: 100 %); mono 0 / 1; outs 0..2; filters 0 = 12 dB, 1 = 24 dB; mono out 0 off, 1..3 = Out 1..3: that output's left and right become their average; screen recorder 0 Off / 1 On (src/screenrec.c); pad sound 0 = Stock (the stock pad filter and overdrive run for pads that use no Fidelity mode), 1 = Mod (src/filter.c, src/od.c) */
#endif
