/* The rv64i_m profile: the configuration values sail-riscv reads from its
   configuration file, fixed for RV64 (XLEN 64, 32 integer registers). */
$relift profile rv64i_m
$relift patch execute zero_extend(X(rs2)[asidlen - 1 .. 0]) ==> (zero_extend(X(rs2)[asidlen - 1 .. 0]) : asidbits)

let xlen = 64
let log2_xlen = 6
let xlen_bytes = 8
type xlenbits = bits(64)
type regtype = bits(64)
let base_E_enabled = false
let regidx_bit_width = 5
let zreg : regidx = Regidx(0b00000)
let asidlen = 16
type asidbits = bits(16)

/* The CSR instructions' common part, with the type of its operand. */
val doCSR : (csreg, xlenbits, regidx, csrop, CSRAccessType) -> ExecutionResult

/* The register write `X(r) = v` as a function, which gives `v` its width. */
val X : (regidx, xlenbits) -> unit
