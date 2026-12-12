# VDL2 sources

The burst steps of this decoder follow two open source programs. Their
facts (constants, tables, field layouts) were read from the upstream source
and the code here is a port in the project's own style.

| Part here | Upstream | Terms |
|---|---|---|
| `vdl2.c`: preamble phase table, sync metric, differential symbol decision, Gray map, scrambler | dumpvdl2 `demod.c`, `bitstream.c`, `dumpvdl2.h` | GPL-3.0-or-later, Copyright (c) 2017-2026 Tomasz Lemiech |
| `vdl2_burst.c`: header check table and syndromes, block and parity split, deinterleaver, HDLC unstuffing, FCS | dumpvdl2 `decode.c`, `bitstream.c`, `avlc.c`, `crc.c` | GPL-3.0-or-later, same copyright |
| `vdl2_rs.c`: RS(255,249) with first root 120 over GF(256) polynomial 0x187, written as an errors and erasures decoder | dumpvdl2 `rs.c` parameters (decoder in libfec by Phil Karn, LGPL, not used) | parameters only |
| `vdl2_avlc.c`: address, control, XID location parameters | dumpvdl2 `avlc.c`, `xid.c` | GPL-3.0-or-later, same copyright |
| `vdl2_avlc.c`: ACARS message layout and BCS check | libacars `acars.c` | MIT, Copyright (c) 2018-2026 Tomasz Lemiech |

dumpvdl2: https://github.com/szpajder/dumpvdl2
libacars: https://github.com/szpajder/libacars
