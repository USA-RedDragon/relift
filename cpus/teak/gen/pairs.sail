register CBS : bits(16)
val pairedSum : (bits(2), bits(16), bits(16), bits(16), bits(16), bits(2)) -> unit
function pairedSum(d, h0, h1, l0, l1, mode) = {
    let x = sign_extend(h0, 48);
    let y = sign_extend(h1, 48);
    let hi = if eq_bits(mode[1..1], 0b1) then sub_bits(x, y) else add_bits(x, y);
    let lo = if eq_bits(mode[0..0], 0b1) then sub_bits(l0, l1) else add_bits(l0, l1);
    WriteAcc(d, hi @ lo)
}
function PairSv(r, s, d, mode) = {
    let (a, b) = arAddresses(0b0 @ r, 0b0 @ s, true);
    let h = DataRead(a);
    let l = DataRead(b);
    pairedSum(d, h, SV, l, SV, if eq_bits(mode, 0x4) then 0b01 else 0b10)
}
function PairSum(r, i, j, d, mode) = {
    let both = eq_bits(mode[3..2], 0b00);
    let reverse = eq_bits(mode[0..0], 0b1);
    let (a, b) = arpAddresses(0b0 @ r, 0b0 @ i, 0b0, 0b0, or_bool(both, not_bool(reverse)));
    let (c, e) = arpAddresses(0b0 @ r, 0b0 @ j, 0b1, 0b0, or_bool(both, reverse));
    if both then {
        let h0 = DataRead(c);
        let h1 = DataRead(a);
        let l0 = DataRead(e);
        let l1 = DataRead(b);
        pairedSum(d, h0, h1, l0, l1, mode[1..0])
    } else {
        let old = satBus(ReadAcc(d));
        let h = DataRead(if reverse then c else a);
        let l = DataRead(if reverse then e else b);
        let other = if reverse then a else c;
        let load = eq_bits(mode[3..3], 0b0);
        pairedSum(d, h, SV, l, SV, if load then 0b10 else 0b01);
        if load then SV = DataRead(other) else DataWrite(other, old[15..0])
    }
}
val history : (bits(1), bits(1)) -> unit
function history(hi, lo) = {
    VTR0 = hi @ VTR0[15..1];
    VTR1 = lo @ VTR1[15..1]
}
function VtrMove(a, op) = match op {
    0x0 => finishAcc(0b1 @ a, zero_extend(VTR0, 64)),
    0x1 => finishAcc(0b1 @ a, zero_extend(VTR1, 64)),
    0x2 => finishAcc(0b1 @ a, zero_extend(VTR1[15..8] @ VTR0[15..8], 64)),
    _ => history(FLAGS[3..3], FC1)
}
val ordered : (bits(64), bits(64), bits(1), bits(1)) -> bool
function ordered(x, y, minimum, strict) = {
    let delta = if eq_bits(minimum, 0b1) then sub_bits(x, y) else sub_bits(y, x);
    and_bool(eq_bits(delta[63..63], 0b0), or_bool(eq_bits(strict, 0b0), neq_bits(delta, 0x0000000000000000)))
}
function MinMax(a, s, mode) = {
    let d = 0b1 @ a;
    let ptr = ReadRn(0b000);
    let addr = StepAddress(0b000, s);
    let x = ReadAcc(d);
    let y = if eq_bits(mode[2..2], 0b1) then sign_extend(DataRead(addr), 64) else ReadAcc(xor_vec(d, 0b01));
    let choose = ordered(x, y, mode[1..1], mode[0..0]);
    FLAGS = FLAGS[15..2] @ flagBit(choose) @ FLAGS[0..0];
    MIXP = if choose then ptr else MIXP;
    WriteAcc(d, if choose then y else x)
}
function DivStep(offset, a) = {
    let d = 0b1 @ a;
    let x = ReadAcc(d);
    let trial = sub_bits(x, zero_extend(DataRead(Paged(PAGE, offset)) @ 0b000000000000000, 64));
    let y = if eq_bits(trial[63..63], 0b1) then x[38..0] @ 0b0 else trial[38..0] @ 0b1;
    let v = sign_extend(y, 64);
    FLAGS = accFlags(FLAGS, v);
    WriteAcc(d, v)
}
function Compare(a, b) = sumTo(b, ReadAcc(a), 0b1, true)
function CompareProd(a) = sumTo(0b1 @ a, productValue(0b1), 0b1, true)
val selectParts : (bits(2), bits(2), bits(1)) -> unit
function selectParts(a, b, minimum) = {
    let x = ReadAcc(a);
    let y = ReadAcc(b);
    let hi = ordered(sign_extend(x[39..16], 64), sign_extend(y[39..16], 64), minimum, 0b0);
    let lo = ordered(sign_extend(x[15..0], 64), sign_extend(y[15..0], 64), minimum, 0b0);
    FLAGS = FLAGS[15..4] @ flagBit(hi) @ FLAGS[2..0];
    FC1 = flagBit(lo);
    history(flagBit(hi), flagBit(lo));
    let h = if hi then y[39..16] else x[39..16];
    let l = if lo then y[15..0] else x[15..0];
    WriteAcc(a, sign_extend(h @ l, 64))
}
function VtrCounter(a, minimum) = selectParts(0b1 @ a, 0b1 @ not_vec(a), minimum)
function VtrSelect(a, b, minimum) = selectParts(0b1 @ a, 0b0 @ b, minimum)
function VtrStore(a, b, r, s, mode) = {
    let d = not_vec(mode[1..1]) @ a;
    selectParts(d, mode[1..1] @ b, mode[2..2]);
    let v = satBus(ReadAcc(xor_vec(d, 0b01)));
    let (addr, _) = arAddresses(0b0 @ r, 0b0 @ s, false);
    DataWrite(addr, halfWord(v, mode[0..0]))
}
function VtrPair(a, b, r, i, j, mode) = {
    VtrSelect(a, b, mode[1..1]);
    let v = satBus(ReadAcc(0b1 @ not_vec(a)));
    let (first, _) = arpAddresses(0b0 @ r, 0b0 @ i, 0b0, 0b0, false);
    DataWrite(first, halfWord(v, not_vec(mode[0..0])));
    let (second, _) = arpAddresses(0b0 @ r, 0b0 @ j, 0b1, 0b0, false);
    DataWrite(second, halfWord(v, mode[0..0]))
}
val search : (bits(16), bits(16), bits(16), bits(1)) -> unit
function search(u, v, ptr, strict) = {
    let choose = ordered(productValue(0b1), productValue(0b0), 0b0, strict);
    let x = if choose then Y1 else X0;
    let y = if choose then CBS else X1;
    MIXP = if choose then ptr else MIXP;
    let (p, e) = factorProduct(u, u, true, true, 0b0);
    let h = scaledProduct(p, zero_extend(e, 16), zero_extend(PS0, 16))[31..16];
    CBS = h;
    dualProduct(0x3c0, x, h, y, v)
}
function SearchA(a, gt) = search(ReadAcc(0b1 @ a)[31..16], ReadAcc(0b1 @ not_vec(a))[31..16], ReadRn(0b000), gt)
function SearchAb(a, b, gt) = search(ReadAcc(0b1 @ a)[31..16], ReadAcc(0b0 @ b)[31..16], ReadRn(0b000), gt)
function SearchMem(r, i, j, gt) = {
    let ptr = indexedWord(ReadArp(0b0 @ r)[11..10], 0b0);
    let (a, _) = arpAddresses(0b0 @ r, 0b0 @ i, 0b0, 0b0, false);
    let u = DataRead(a);
    let (b, _) = arpAddresses(0b0 @ r, 0b0 @ j, 0b1, 0b0, false);
    let v = DataRead(b);
    search(u, v, ptr, gt)
}
function TestIndex(r, s, d) = {
    let x = ReadAcc(0b10);
    let f = FLAGS;
    let lm = if eq_bits(d, 0b00) then f[6..6] else {
        let (v, after) = shiftAcc(x, SV, M0, f);
        WriteAcc(d, v);
        FC1 = after[3..3];
        after[6..6]
    };
    let (a, _) = arAddresses(r, s, false);
    let yes = shift_bits_right(DataRead(a), unsigned(x[3..0]))[0..0];
    FLAGS = f[15..7] @ lm @ f[5..4] @ yes @ f[2..1] @ yes
}
function MoveShift(x, d, n, mode) = {
    let v = match mode {
        0x0 => DataRead(Paged(PAGE, x)),
        0x1 => DataRead(StepAddress(x[4..2], x[1..0])),
        0x3 => R6,
        _ => ReadBus(x[5..0])
    };
    let sv = if eq_bits(mode, 0x4) then sign_extend(n, 16) else SV;
    let (result, f) = shiftAcc(sign_extend(v, 64), sv, M0, FLAGS);
    FLAGS = f; WriteAcc(d, result)
}
val roundWide : (bits(2), bits(64)) -> unit
function roundWide(d, v) = {
    let (x, f) = modifySum(v, 0x0000000000008000, 0b0);
    FLAGS = f; WriteAcc(d, x)
}
val roundWord : (bits(2), bits(16)) -> unit
function roundWord(d, v) = {
    let f = FLAGS[15..5] @ 0b0 @ v[15..15] @ FLAGS[2..0];
    let x = zero_extend(add_bits(v, 0x8000), 64);
    FLAGS = accFlags(f, x); WriteAcc(d, x)
}
function Rounded(r, d, mode) = match mode {
    0x0 => {
        let (a, _) = arAddresses(r[3..2], r[1..0], false);
        roundWide(d, sign_extend(DataRead(a) @ 0x0000, 64))
    },
    0x1 => roundWord(d, DataRead(StepAddress(r[4..2], r[1..0]))),
    0x2 => match r {
        0b01011 => roundWide(d, productValue(0b0)),
        0b11000 => roundWide(d, ReadAcc(0b10)),
        0b11001 => roundWide(d, ReadAcc(0b11)),
        _ => roundWord(d, ReadBus(0b0 @ r))
    },
    0x3 => roundWide(d, ReadAcc(r[1..0])),
    _ => roundWord(d, R6)
}
function Limit(a, b) = {
    let v = ReadAcc(0b1 @ a);
    let clamp = neq_bits(v, sign_extend(v[31..0], 64));
    let limit = if eq_bits(v[39..39], 0b1) then 0xffffffff80000000 else 0x000000007fffffff;
    let x = if clamp then limit else v;
    FLAGS = accFlags(FLAGS[15..7] @ or_vec(FLAGS[6..6], flagBit(clamp)) @ FLAGS[5..0], x);
    WriteAcc(0b1 @ b, x)
}
