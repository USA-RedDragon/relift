register M0 : bits(16)
register X0 : bits(16)
register Y0 : bits(16)
val WriteBusFlags : (bits(6), bits(16), bits(16)) -> unit
val ProductParts : bits(1) -> (bits(32), bits(16), bits(16))
val scaledProduct : (bits(32), bits(16), bits(16)) -> bits(64)
function scaledProduct(p, e, mode) = {
    let v = e[0..0] @ p;
    if eq_bits(mode[1..1], 0b1) then
        if eq_bits(mode[0..0], 0b1) then sign_extend(v @ 0b00, 64) else sign_extend(v @ 0b0, 64)
    else if eq_bits(mode[0..0], 0b1) then sign_extend(v[32..1], 64) else sign_extend(v, 64)
}
val productValue : bits(1) -> bits(64)
function productValue(i) = { let (p, e, mode) = ProductParts(i); scaledProduct(p, e, mode) }

val accumulatorSum : (bits(64), bits(64), bits(1), bits(16)) -> (bits(64), bits(16))
function accumulatorSum(x, y, sub, f) = {
    let a = 0b0 @ x[39..0];
    let b = 0b0 @ y[39..0];
    let subtract = eq_bits(sub, 0b1);
    let result = if subtract then sub_bits(a, b) else add_bits(a, b);
    let signs = xor_vec(a, b);
    let sensitive = if subtract then signs else not_vec(signs);
    let overflow = sensitive & xor_vec(a, result);
    let sticky = or_vec(f[7..7], overflow[39..39]);
    (sign_extend(result[39..0], 64), f[15..8] @ sticky @ f[6..5] @ overflow[39..39] @ result[40..40] @ f[2..0])
}
val saturateSum : (bits(64), bits(16), bits(16)) -> (bits(64), bits(16))
function saturateSum(v, flags, mode) = {
    let f = accFlags(flags, v);
    let clamp = and_bool(eq_bits(f[5..5], 0b1), eq_bits(mode[1..1], 0b0));
    let limit = if eq_bits(v[39..39], 0b1) then 0xffffffff80000000 else 0x000000007fffffff;
    (if clamp then limit else v, f[15..7] @ or_vec(f[6..6], flagBit(clamp)) @ f[5..0])
}
val sumTo : (bits(2), bits(64), bits(1), bool) -> unit
function sumTo(d, y, sub, compare) = {
    let (v, f) = accumulatorSum(ReadAcc(d), y, sub, FLAGS);
    if compare then FLAGS = accFlags(f, v) else {
        let (result, flags) = saturateSum(v, f, M0);
        FLAGS = flags;
        WriteAcc(d, result)
    }
}
function AccSum(sub, a, d) = sumTo(d, ReadAcc(a), sub, false)
function ProductSum(sub, a, d) = sumTo(d, productValue(a), sub, false)
function OrAcc(a, b, d) = {
    let v = ReadAcc(a) | ReadAcc(b);
    FLAGS = accFlags(FLAGS, v);
    WriteAcc(0b1 @ d, v)
}
val almMul : (bits(16), bool) -> unit
function almMul(x, square) = {
    let y = if square then x else Y0;
    let factor = if eq_bits(M0[5..5], 0b1) then 0x00 @ y[15..8] else
                 if eq_bits(M0[6..6], 0b1) then 0x00 @ y[7..0] else y;
    let prod = mults_vec(x, factor);
    X0 = x;
    if square then Y0 = x;
    P0 = prod;
    PE0 = 0b000000000000000 @ prod[31..31]
}
val almOperand : (bits(4), bits(16)) -> bits(64)
function almOperand(op, v) = match op {
    0x3 => sign_extend(v, 64), 0x6 => sign_extend(v, 64), 0x7 => sign_extend(v, 64),
    0x9 => sign_extend(v @ 0x0000, 64), 0xb => sign_extend(v @ 0x0000, 64),
    _ => zero_extend(v, 64)
}
val almLogical : (bits(2), bits(64), bool) -> unit
function almLogical(d, v, byteAnd) = {
    FLAGS = accFlags(FLAGS, v);
    WriteAcc(d, if byteAnd then v | (ReadAcc(d) & 0x000000000000ff00) else v)
}
val alm : (bits(4), bits(64), bits(1), bool) -> unit
function alm(op, y, ax, byteAnd) = {
    let d = 0b1 @ ax;
    match op {
        0x0 => almLogical(d, ReadAcc(d) | y, false),
        0x1 => almLogical(d, ReadAcc(d) & y, byteAnd),
        0x2 => almLogical(d, xor_vec(ReadAcc(d), y), false),
        0x3 => sumTo(d, y, 0b0, false),
        0x4 => FLAGS = FLAGS[15..1] @ flagBit(eq_bits(ReadAcc(d)[15..0] & y[15..0], 0x0000)),
        0x5 => FLAGS = FLAGS[15..1] @ flagBit(eq_bits(ReadAcc(d)[15..0] & not_vec(y[15..0]), 0x0000)),
        0x6 => sumTo(d, y, 0b1, true),
        0x7 => sumTo(d, y, 0b1, false),
        0x8 => { sumTo(d, productValue(0b0), 0b1, false); almMul(y[15..0], false) },
        0x9 => sumTo(d, y, 0b0, false),
        0xa => sumTo(d, y, 0b0, false),
        0xb => sumTo(d, y, 0b1, false),
        0xc => sumTo(d, y, 0b1, false),
        0xd => almMul(y[15..0], true),
        0xe => { sumTo(d, productValue(0b0), 0b0, false); almMul(y[15..0], true) },
        _ => sumTo(d, y, 0b1, true)
    }
}
function AlmPage(op, a, d) = alm(op, almOperand(op, DataRead(Paged(PAGE, a))), d, false)
function AlmStep(op, r, s, d) = alm(op, almOperand(op, DataRead(StepAddress(r,s))), d, false)
function AlmR6(op, d) = alm(op, almOperand(op, R6), d, false)
function AlmReg(op, r, d) = {
    let word = almOperand(op, ReadBus(0b0 @ r));
    let v = if eq_bits(r, 0b01011) then productValue(0b0) else
            if eq_bits(r, 0b11000) then ReadAcc(0b10) else
            if eq_bits(r, 0b11001) then ReadAcc(0b11) else word;
    alm(op, v, d, false)
}
function AluAbs(op, a, d) = alm(0b0 @ op, almOperand(0b0 @ op, DataRead(a)), d, false)
function AluOffset(op, a, d) = AluAbs(op, add_bits(R7, a), d)
function AluImmediate(op, a, d) = alm(0b0 @ op, almOperand(0b0 @ op, a), d, false)
function AluByte(op, a, d) = alm(0b0 @ op, zero_extend(a, 64), d, true)

val albSum : (bits(16), bits(16), bool, bits(16)) -> (bits(16), bits(16))
function albSum(a, b, sub, f) = {
    let lhs = sign_extend(b, 32);
    let rhs = sign_extend(a, 32);
    let s = if sub then sub_bits(lhs, rhs) else add_bits(lhs, rhs);
    let x = 0b0 @ b;
    let y = 0b0 @ a;
    let u = if sub then sub_bits(x, y) else add_bits(x, y);
    (u[15..0], f[15..4] @ u[16..16] @ f[2..2] @ s[31..31] @ f[0..0])
}
val albLogic : (bits(16), bits(16)) -> (bits(16), bits(16))
function albLogic(v, f) = (v, f[15..2] @ v[15..15] @ f[0..0])
val alb : (bits(3), bits(16), bits(16)) -> (bits(16), bits(16), bool)
function alb(op, a, b) = {
    let (v, f) = match op {
        0b000 => albLogic(a | b, FLAGS), 0b001 => albLogic(not_vec(a) & b, FLAGS),
        0b010 => albLogic(xor_vec(a,b), FLAGS), 0b011 => albSum(a, b, false, FLAGS),
        0b100 => (a & b, FLAGS), 0b101 => (a & not_vec(b), FLAGS),
        _ => albSum(a, b, true, FLAGS)
    };
    let write = match op { 0b100 => false, 0b101 => false, 0b110 => false, _ => true };
    (v, f[15..1] @ flagBit(eq_bits(v, 0x0000)), write)
}
val albMemory : (bits(3), bits(16), bits(16)) -> unit
function albMemory(op, a, addr) = {
    let (v, f, write) = alb(op, a, DataRead(addr));
    FLAGS = f;
    if write then DataWrite(addr, v)
}
val albBus : (bits(3), bits(16), bits(6)) -> unit
function albBus(op, a, r) = {
    let (v, f, write) = alb(op, a, ReadBus(r));
    if write then WriteBusFlags(r, v, f) else FLAGS = f
}
function AlbPage(op, a, addr) = albMemory(op, a, Paged(PAGE, addr))
function AlbStep(op, a, r, s) = albMemory(op, a, StepAddress(r, s))
function AlbReg(op, a, r) = albBus(op, a, 0b0 @ r)
function AlbStatus(op, a, r) = albBus(op, a, 0b100 @ r)
function AlbR6(op, a) = albBus(op, a, 0b101000)