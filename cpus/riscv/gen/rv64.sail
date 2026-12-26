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

val doCSR : (csreg, xlenbits, regidx, csrop, CSRAccessType) -> ExecutionResult

val X : (regidx, xlenbits) -> unit
