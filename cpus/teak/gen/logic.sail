val ReadAcc : bits(2) -> bits(64)
val WriteAcc : (bits(2), bits(64)) -> unit
val ReadBus : bits(6) -> bits(16)
val StepAddress : (bits(3), bits(2)) -> bits(16)

val flagBit : bool -> bits(1)
function flagBit(b) = if b then 0b1 else 0b0

val accFlags : (bits(16), bits(64)) -> bits(16)
function accFlags(f, v) = {
    let z = eq_bits(v, 0x0000000000000000);
    let ext = neq_bits(v, sign_extend(v[31..0], 64));
    let norm = or_bool(z, and_bool(not_bool(ext), neq_bits(v[31..31], v[30..30])));
    f[15..6] @ flagBit(ext) @ f[4..3] @ flagBit(norm) @ v[39..39] @ flagBit(z)
}

function AndAcc(a, b, d) = {
    let v = ReadAcc(a) & ReadAcc(b);
    FLAGS = accFlags(FLAGS, v);
    WriteAcc(0b1 @ d, v)
}

val testBit : (bits(16), bits(16)) -> unit
function testBit(v, n) = {
    let shifted = shift_bits_right(0x0000 @ v, unsigned(n));
    FLAGS = FLAGS[15..1] @ shifted[0..0]
}
function TestPage(a, n) = testBit(DataRead(Paged(PAGE, a)), 0x000 @ n)
function TestStep(r, s, n) = testBit(DataRead(StepAddress(r, s)), 0x000 @ n)
function TestReg(r, n) = testBit(ReadBus(r), 0x000 @ n)
function TestStatus(r, n) = testBit(ReadBus(0b100 @ r), n)
