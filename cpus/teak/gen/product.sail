register X1 : bits(16)
register Y1 : bits(16)
val factorProduct : (bits(16), bits(16), bool, bool, bits(1)) -> (bits(32), bits(1))
function factorProduct(x, y, sx, sy, unit) = {
    let upper = 0x00 @ y[15..8];
    let lower = 0x00 @ y[7..0];
    let hi = eq_bits(M0[5..5], 0b1);
    let lo = eq_bits(M0[6..6], 0b1);
    let factor = if eq_bits(unit, 0b0) then (if hi then upper else if lo then lower else y)
                 else (if lo then lower else if hi then upper else y);
    let lhs = if sx then sign_extend(x, 32) else zero_extend(x, 32);
    let rhs = if sy then sign_extend(factor, 32) else zero_extend(factor, 32);
    let v = mult_bits(lhs, rhs);
    (v, if or_bool(sx, sy) then v[31..31] else 0b0)
}
val writeProduct : (bits(16), bits(16), bool, bool, bits(1)) -> unit
function writeProduct(x, y, sx, sy, unit) = {
    let (v, e) = factorProduct(x, y, sx, sy, unit);
    if eq_bits(unit, 0b0) then { P0 = v; PE0 = e } else { P1 = v; PE1 = e }
}
val alignedProduct : (bits(1), bool) -> bits(64)
function alignedProduct(i, align) = {
    let p = productValue(i);
    if align then sign_extend(p[39..16], 64) else p
}
val multiplyAcc : (bits(4), bits(16), bits(16), bits(1)) -> unit
function multiplyAcc(op, x, y, d) = {
    let unit = flagBit(eq_bits(op, 0xa));
    let align = or_bool(eq_bits(op, 0x4), eq_bits(op, 0x7));
    let sub = eq_bits(op[3..1], 0b100);
    if neq_bits(op[3..1], 0b000) then sumTo(0b1 @ d, alignedProduct(unit, align), flagBit(sub), false);
    let sx = match op { 0x1 => false, 0x5 => false, 0x6 => false, 0x7 => false, 0x9 => false, _ => true };
    let sy = and_bool(neq_bits(op, 0x3), neq_bits(op, 0x5));
    writeProduct(x, y, sx, sy, unit)
}
val multiplyX : (bits(4), bits(16), bits(1)) -> unit
function multiplyX(op, x, d) = { X0 = x; multiplyAcc(op, x, Y0, d) }
val multiplyXY : (bits(4), bits(16), bits(16), bits(1)) -> unit
function multiplyXY(op, x, y, d) = { X0 = x; Y0 = y; multiplyAcc(op, x, y, d) }
val multiplyPair : (bits(4), bits(1), bits(2), bits(2), bits(2), bits(1)) -> unit
function multiplyPair(op, y, ys, x, xs, d) = {
    let vy = DataRead(StepAddress(0b10 @ y, ys));
    let vx = DataRead(StepAddress(0b0 @ x, xs));
    multiplyXY(op, vx, vy, d)
}
function MulLoad(op, r, s, imm, d) = multiplyXY(0b0 @ op, imm, DataRead(StepAddress(r, s)), d)
function MulRn(op, r, s, d) = multiplyX(0b0 @ op, DataRead(StepAddress(r, s)), d)
function MulReg(op, r, d) = multiplyX(0b0 @ op, ReadBus(0b0 @ r), d)
function MulPair(op, y, ys, x, xs, d) = multiplyPair(0b0 @ op, y, ys, x, xs, d)
function MulR6(op, d) = multiplyX(0b0 @ op, R6, d)
function MulPage(op, x, d) = multiplyX(0b0 @ op @ 0b0, DataRead(Paged(PAGE, x)), d)
function MulByte(x) = multiplyX(0x0, sign_extend(x, 16), 0b0)
function MsuPair(y, ys, x, xs, d) = multiplyPair(0x8, y, ys, x, xs, d)
function MsuLoad(r, s, imm, d) = multiplyXY(0x8, imm, DataRead(StepAddress(r, s)), d)
function MacSwap(d) = multiplyX(0x2, X1, d)
function Pacr(d) = {
    let (v, f) = modifySum(productValue(0b1), 0x0000000000008000, 0b0);
    FLAGS = f;
    WriteAcc(0b1 @ d, v)
}
val accumulate : (bits(2), bits(12), bits(16)) -> unit
function accumulate(d, cfg, sv) = {
    let base = match cfg[1..0] {
        0b00 => 0x0000000000000000, 0b01 => ReadAcc(d),
        0b10 => sign_extend(sv @ 0x0000, 64), _ => sign_extend(sv @ 0x8000, 64)
    };
    let p = alignedProduct(0b0, eq_bits(cfg[3..3], 0b1));
    let q = alignedProduct(0b1, eq_bits(cfg[5..5], 0b1));
    let (x, first) = accumulatorSum(base, p, cfg[2..2], FLAGS);
    let (y, last) = accumulatorSum(x, q, cfg[4..4], first);
    let combined = if eq_bits(cfg[2..2], cfg[4..4]) then first | last else xor_vec(first, last);
    let (v, f) = saturateSum(y, last[15..5] @ combined[4..3] @ last[2..0], M0);
    FLAGS = f;
    WriteAcc(d, v)
}
function App(d, cfg) = accumulate(d, cfg, SV)
function LoadApp(r, s, d, cfg) = {
    let (a, _) = arAddresses(r, s, false);
    let v = DataRead(a);
    SV = v;
    accumulate(d, cfg, v)
}
val dualProduct : (bits(12), bits(16), bits(16), bits(16), bits(16)) -> unit
function dualProduct(cfg, x0, y0, x1, y1) = {
    X0 = x0;
    X1 = x1;
    Y0 = y0;
    Y1 = y1;
    writeProduct(x0, y0, eq_bits(cfg[6..6], 0b1), eq_bits(cfg[7..7], 0b1), 0b0);
    writeProduct(x1, y1, eq_bits(cfg[8..8], 0b1), eq_bits(cfg[9..9], 0b1), 0b1)
}
function Mma(d, cfg) = {
    App(d, cfg);
    dualProduct(cfg, X1, Y0, X0, Y1)
}
function MmaPair(r, i, j, d, cfg) = {
    App(d, cfg);
    let (a, b) = arpAddresses(r, i, 0b0, cfg[10..10], true);
    let (c, e) = arpAddresses(r, j, 0b1, cfg[11..11], true);
    let x0 = DataRead(a);
    let y0 = DataRead(c);
    let x1 = DataRead(b);
    let y1 = DataRead(e);
    dualProduct(cfg, x0, y0, x1, y1)
}
function MmaAr(r, s, d, cfg, kind) = {
    App(d, cfg);
    let (a, b) = arAddresses(r, s, eq_bits(kind, 0x2));
    let v = DataRead(a);
    match kind {
        0x0 => dualProduct(cfg, X1, v, X0, Y1),
        0x1 => dualProduct(cfg, X1, Y0, X0, v),
        _ => dualProduct(cfg, v, Y0, DataRead(b), Y1)
    }
}
val satBus : bits(64) -> bits(64)
function satBus(v) = {
    let limit = if eq_bits(v[39..39], 0b1) then 0xffffffff80000000 else 0x000000007fffffff;
    if or_bool(eq_bits(M0[0..0], 0b1), eq_bits(v, sign_extend(v[31..0], 64))) then v else limit
}
val storeHighPair : (bits(2), bits(2), bits(2), bits(2)) -> unit
function storeHighPair(r, s, a, b) = {
    let (lo, hi) = arAddresses(r, s, true);
    DataWrite(hi, satBus(ReadAcc(b))[31..16]);
    DataWrite(lo, satBus(ReadAcc(a))[31..16])
}
function MmaStore(a, b, r, s, d, cfg) = { storeHighPair(r, s, 0b1 @ a, 0b0 @ b); Mma(d, cfg) }
function MmaCounter(r, s, d, cfg) = { storeHighPair(r, s, d, xor_vec(d, 0b01)); Mma(d, cfg) }
function Square(a, d) = {
    let x = ReadAcc(a);
    App(d, 0x001);
    dualProduct(0x3c0, x[31..16], x[31..16], x[15..0], x[15..0])
}
function SquareMix(a, d) = {
    let x = ReadAcc(a);
    App(d, 0x021);
    dualProduct(0x2c0, x[31..16], x[31..16], x[15..0], x[31..16])
}
function SquareMem(r, s, d) = {
    App(d, 0x001);
    let (a, b) = arAddresses(r, s, true);
    let h = DataRead(a);
    let l = DataRead(b);
    dualProduct(0x3c0, h, h, l, l)
}
function Msusu(r, s, d) = {
    let (a, _) = arAddresses(r, s, false);
    multiplyX(0x9, DataRead(a), d)
}
function MacOne(r, i, j, d) = {
    let (a, _) = arpAddresses(0b0 @ r, 0b0 @ i, 0b0, 0b0, false);
    let x = DataRead(a);
    let (b, _) = arpAddresses(0b0 @ r, 0b0 @ j, 0b1, 0b0, false);
    let y = DataRead(b);
    X1 = x;
    Y1 = y;
    multiplyAcc(0xa, x, y, d)
}
function AddHigh(r, s, p, d) = {
    let (a, _) = arAddresses(r, s, false);
    let high = sign_extend(DataRead(a) @ 0x8000, 64);
    let (v, f) = modifySum(high, productValue(p), 0b0);
    FLAGS = f;
    WriteAcc(0b1 @ d, v)
}
