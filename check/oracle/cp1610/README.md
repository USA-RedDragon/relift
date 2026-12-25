# CP1610 oracle

`cp1610-step.cpp` builds MAME's CP1610 core (`src/devices/cpu/cp1610`,
BSD-3-Clause, Frank Palazzolo; pinned commit and sha256 in `build.sh` and
`mame.sha256`) standalone over `emu.h`, a minimal stand-in for the parts of
the MAME device API the core uses. It is test-only: the MAME sources are
downloaded into a cache, never into the tree, and the binary never links
with relift. Nothing of MAME is vendored or shipped, so the tree carries no
NOTICE for it; the model takes only facts from it.

`build.sh [CACHE]` fetches and checks the sources and prints the binary's
path. `cp1610-step [N]` writes SingleStepTests-style vectors as JSON lines
from a fixed seed: N per decle (16N for the jump decle 0x004, N per form of
its second word), N per decle 0x280 to 0x3FF after SDBD, and 64N with
INTRM pending. Each line has the registers R0 to R7, the status word (S Z O
C in bits 7 to 4), I and the words read before and after, the cycle count,
whether the interrupt was taken, the BEXT condition lines, and every bus
access in order. Memory not set by the case reads as fresh random words.

`scripts/ci/cp1610-sst.sh` builds it, checks the vectors against
`scripts/ci/cp1610-sst.sha256` and runs `cpus/cp1610/tests/sst.rs` on them.
