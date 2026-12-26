$relift profile rv32i_m
$relift patch execute zero_extend(X(rs2)[asidlen - 1 .. 0]) ==> (zero_extend(X(rs2)[asidlen - 1 .. 0]) : asidbits)

let xlen = 32
let log2_xlen = 5
let xlen_bytes = 4
type xlenbits = bits(32)
type regtype = bits(32)
let base_E_enabled = false
let regidx_bit_width = 5
let zreg : regidx = Regidx(0b00000)
let asidlen = 9
type asidbits = bits(9)

val doCSR : (csreg, xlenbits, regidx, csrop, CSRAccessType) -> ExecutionResult

val X : (regidx, xlenbits) -> unit
