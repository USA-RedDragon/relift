# Reproducing the PPC VMX estimate tables

Normal builds use the committed Rust and C tables. To check their exact bytes
from the repository root, without any external input or Git history, run:

```sh
sha256sum -c tools/ppc-recip-proof/vmx.sha256
```

Regeneration requires a **separate calibration tree**. Supply the three files
listed in `oracle.sha256`, at the indicated paths relative to that tree's root,
from an independently retained snapshot of relift gate
`52de4385937471f7bfda173297f7859d60fd40d7`. The identifier records provenance;
the scripts neither resolve it nor fetch anything. The current implementation
is not a substitute: it reads the very tables being generated.

From the repository root on Linux with Bash, GNU coreutils, diff, Clang and
Python 3 (standard library, including `ctypes`):

```sh
bash tools/ppc-recip-proof/test-generate.sh /path/to/calibration-tree
bash tools/ppc-recip-proof/generate.sh /path/to/calibration-tree
```

The test regenerates in scratch without Git metadata or preexisting tables
and checks rejection of input and output mismatches. The second command
replaces the checked-in tables only after both generated files match
`vmx.sha256`. Neither command updates the pins. Set `CC` to select another
C compiler or `PPC_PROOF_SCRATCH` to select an existing scratch directory.

`generate.py` samples only numeric operation 13 results from the compiled
`rl_ppc_fcore` gate via the two raw-bit wrappers in `generate.c`. It records
integer units of 2^-23 for reciprocal, reciprocal square root (even then odd
exponents), log2 and exp2. `check.py` compares every C and Rust entry with
alternate gate inputs and checks selector order and NJ behavior.

The calibration gate modeled Cell PPE estimates
using RPCS3 as a reference. Reproduction checks those sampled results, not
Xenon hardware accuracy or exhaustive equivalence of the current cores.
