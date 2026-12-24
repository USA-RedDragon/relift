# relift-cpu-sh

The Hitachi SuperH frontend: the decode table and lifting templates
generated from our own Sail model of the SH-2 (SH7604), `sail/sh2.sail`
(MIT), by `gen` (see `gen/README.md`). One table serves every `Variant`;
the SH-4 adds its encodings with an overlay model.

Registers (`src/regs.rs`): R0 to R15, the SR fields T, S, Q, M and IMASK
as slots of their own, GBR, VBR, MACH, MACL, PR, and the exception entries'
return address and vector number. A later variant appends its slots after
the SH-2's.
