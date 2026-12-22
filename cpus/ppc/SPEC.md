# PowerPC reciprocal estimates

Scope: `fres`, `frsqrte`, per-lane `ps_res` and `ps_rsqrte`, and VMX `vrefp`, `vrsqrtefp`, `vlogefp` and `vexptefp`. In the descriptions below, signs, exponent fields and fractions are IEEE binary32/binary64 fields; fraction bit 0 is its least significant bit.

## Published hardware contract

Scalar operations take a binary64 register value. `fres` produces a single-precision estimate of `1/x`; `frsqrte` produces a double-precision estimate of `1/sqrt(x)`. `ps_res` and `ps_rsqrte` apply the corresponding single-precision operation to each of two lanes. For 750CL, the four estimate operations are insensitive to FPSCR rounding mode (the final result corresponds to rounding toward zero) and the specified relative error bound is 1/4096. Status exceptions of either paired lane contribute, but result classification comes from lane 0.[1][2][3]

| Operand class | Reciprocal | Reciprocal square root |
|---|---|---|
| ±0 | same-sign infinity, ZX | same-sign infinity, ZX |
| +infinity | +0 | +0 |
| −infinity | −0 | quiet NaN, VXSQRT |
| Negative finite nonzero | negative estimate | quiet NaN, VXSQRT |
| Signaling NaN | quiet NaN, VXSNAN | quiet NaN, VXSNAN |
| Quiet NaN | quiet NaN | quiet NaN |

Enabled scalar ZX/invalid exceptions suppress the register write; that instruction-level behavior belongs to the caller, not the numeric estimates.[1][2][3]

The two VMX reciprocal operations compute a binary32 result independently in each of four word lanes. The class results are the same as above without scalar status updates. Non-Java mode (VSCR.NJ) treats subnormal operands as signed zero and flushes subnormal results to signed zero. The specified relative error bound for ordinary results is 1/4096.[4]

## Calibration data and evidence boundary

The four scalar data sets are isolated in `src/estimate_data.rs` and `../../runtime/cpus/ppc/estimate_data.h`. They preserve the values in both copies at relift gate `52de4385937471f7bfda173297f7859d60fd40d7`: 32 two-value 750 reciprocal rows, 32 two-value 750 square-root rows, and 128 and 16 Xenon output fraction entries. The 750 rows retain calibration values from the earlier model; the Xenon rows retain that model's legacy Cell PPE reference values, not a capture from Xenon hardware. The manuals leave the exact estimates implementation-dependent and do not publish these calibration values or their complete indexing and interpolation scheme.[1][2][3][4]

## Scalar compatibility model for gate 52de43859

**Everything in this section is a relift compatibility fact, not a claim
about unmeasured hardware.** It was specified from the isolated numeric data
and black-box calls to the compiled, pinned gate's C numeric-core API. The
scalar handoff records a separate implementation based on the specification,
isolated data and numeric API signatures. Partitioning the input uses
integer bit fields, not the host floating-point environment. `bits(H:L)` means
an inclusive bit slice; `floor` applies before an expression is packed.

`E` is the *biased* input exponent field and `F` its stored fraction. For
positive or negative nonzero subnormal magnitudes, when normalization is
called for, define `k = W − floor(log2(F))` where `W` is the fraction width.
Use `(E′, F′) = (1 − k, F × 2^k − 2^W)`; with a normal input use `(E, F)`.
This normalized exponent is signed; parity is modulo two. For all outputs,
use each format's unsigned bit layout and add the sign separately. The scalar
core result is packed into 128 bits: low 64 are binary64 data; the higher
bits are status. A status of `0x10` in the upper 64 is packed bit 68.

### Scalar inputs, dispatch and exceptional results

- Operation 11 supplies `fres` and `ps_res`; operation 12 supplies `frsqrte`
  and `ps_rsqrte`. The same numeric estimate is applied independently to each
  paired lane. Existing scalar/paired instruction logic supplies its lane's
  input, installs the result, handles NaN/infinity/zero/negative-square-root
  instruction cases, and applies the paired output conversion. Do not change
  that instruction logic.
- On the *raw numeric-core API* (before those instruction cases), either
  signed zero or `E=2047` returns all-zero packed bits for both operations.
  For other inputs only reciprocal carries the input sign to the numeric
  result; reciprocal-square-root estimation uses the magnitude. This is
  intentional and does not turn a negative-square-root instruction into a
  valid numerical estimate.
- Control bit 6 selects the Xenon scalar data; bit 5 selects NI. NI only
  changes 750 reciprocal underflow behavior here. Other control bits do
  not change the numeric estimate or its status.

### 750 scalar reciprocal

| Condition after scalar exceptional cases | Numeric core result |
|---|---|
| `E < 895` | Signed binary32 max finite (`0x7f7fffff` or `0xff7fffff`), widened to binary64 |
| `E ≥ 1172`, or NI and `E ≥ 1149` | Signed zero |
| All others | Binary32 value described below, exactly widened to binary64 |

For the table region, take row `F.bits(51:47)` in `RES_750`; within the
row, let `t = F.bits(46:37)`. With data `(base, delta)`, the 23-bit output
fraction is `P = floor((base + delta × t)/2)`. The binary32 result exponent
field before subnormal adjustment is `J = 1149 − E`. For `J ≥ 1`, encode
`(sign, J, P)`. For `J ≤ 0`, encode `(sign, 0,
floor((2^23 + P)/2^(1 − J)))`, with no round-to-nearest. No status bits are
set for any 750 scalar reciprocal case.

### 750 scalar reciprocal square root

Normalize with `W=52`. Let `p` be the parity of `E′` and take row
`16p + F′.bits(51:48)` in `RSQRTE_750`. For `(base, delta)` in that row,
compute `P = base + delta × F′.bits(47:37)`. The output has sign zero,
binary64 exponent `floor((3068 − E′)/2)`, fraction `P × 2^26`, and no
status bits set. This is a direct binary64 value, including when the input
was subnormal; there is no host float or iterative calculation.

### Xenon scalar reciprocal and reciprocal square root

For reciprocal, exponents outside `895..=1148` (after scalar exceptional
cases) return binary64 +0, status `0x10`. For the in-range exponents, use
input sign, binary64 exponent `2045 − E`, and fraction
`RES_XENON[F.bits(51:45)] × 2^29`. For reciprocal square root, a subnormal
returns +0, status `0x10`; otherwise output sign zero, exponent
`floor((3068 − E)/2)`, and fraction
`RSQRTE_XENON[8 × (1 − (E mod 2)) + F.bits(51:49)] × 2^32`.
In-range table results have zero status. Note the opposite table-bank order
between the 750 and Xenon square-root data.

### VMX sampled functions, not coefficients

The [VMX reproduction guide](../../tools/ppc-recip-proof/README.md) identifies
the generator's pinned inputs and the two generated tables. The generator
samples the prior compiled relift gate's numeric interface, not RPCS3 or
Xenon hardware directly. The gate modeled Cell PPE estimates using RPCS3
as a reference. The VMX follow-up recorded the same author for specification
and implementation, using black-box gate output; this is not the separate
handoff recorded for the scalar implementation.

The generator characterizes binary32 fraction prefixes in `[1, 2)` for the
reciprocal and log, plus `[2, 4)` for the reciprocal square root. For the
power of two it also uses negative inputs to measure the finer phase grid.
The table keys are:

| Operation | Table key |
|---|---|
| `vrefp` | 14 high bits of the normalized fraction |
| `vrsqrtefp` | exponent parity and 14 high bits of the normalized fraction |
| `vlogefp` | 11 high bits of the normalized fraction |
| `vexptefp` | bits 14 through 4 of the 15-bit phase (bit 0 is least significant) |

The generator checks that the 16 phases in each power-of-two bucket have
equal samples before folding them. Input conversion still uses the full
15-bit phase. The reciprocal tables store each sample relative to its block
minimum; this is not interpolation.

The table manifest verifies the generated bytes. No new hardware validation
or exhaustive equivalence of the current integrated cores is implied.

## Sources

[1] [IBM PowerPC 750CL RISC Microprocessor User’s Manual v1.0](https://fail0verflow.com/media/files/ppc_750cl.pdf), pp. 95, 424, 427, 594–595.

[2] [IBM AIX: fres (Floating Reciprocal Estimate Single) instruction](https://www.ibm.com/docs/en/aix/7.2.0?topic=set-fres-floating-reciprocal-estimate-single-instruction).

[3] [IBM AIX: frsqrte (Floating Reciprocal Square Root Estimate) instruction](https://www.ibm.com/docs/fi/aix/7.2.0?topic=set-frsqrte-floating-reciprocal-square-root-estimate-instruction).

[4] [IBM Vector/SIMD Multimedia Extension Technology Programming Environments Manual v2.07c](https://arcm.csc.ncsu.edu/~mueller/cluster/ps3/SDK3.0/docs/arch/vector_simd_pem_v_2.07c_26Oct2006_cell.pdf), pp. 235, 244 and §4.4.
