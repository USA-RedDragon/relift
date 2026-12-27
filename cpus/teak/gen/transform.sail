register M2 : bits(16)
val ReadRn : bits(3) -> bits(16)
val WriteRn : (bits(3), bits(16)) -> unit
val reverseWord : bits(16) -> bits(16)
val leadingZeros : bits(64) -> bits(16)
val finishAcc : (bits(2), bits(64)) -> unit
function finishAcc(d, x) = {
    let (v, f) = saturateSum(x, FLAGS, M0);
    FLAGS = f;
    WriteAcc(d, v)
}
val exchange : (bits(2), bits(2), bits(2), bits(2)) -> unit
function exchange(a, b, da, db) = {
    let x = ReadAcc(a);
    let y = ReadAcc(b);
    finishAcc(da, x);
    finishAcc(db, y)
}
function Swap(op) = match op {
    0x0 => exchange(0b10, 0b00, 0b00, 0b10),
    0x1 => exchange(0b10, 0b01, 0b01, 0b10),
    0x2 => exchange(0b11, 0b00, 0b00, 0b11),
    0x3 => exchange(0b11, 0b01, 0b01, 0b11),
    0x4 => { exchange(0b01, 0b11, 0b11, 0b01); exchange(0b10, 0b00, 0b00, 0b10) },
    0x5 => { exchange(0b00, 0b11, 0b11, 0b00); exchange(0b10, 0b01, 0b01, 0b10) },
    0x6 => exchange(0b10, 0b00, 0b00, 0b11),
    0x7 => exchange(0b10, 0b01, 0b01, 0b11),
    0x8 => exchange(0b11, 0b00, 0b00, 0b10),
    0x9 => exchange(0b11, 0b01, 0b01, 0b10),
    0xa => exchange(0b10, 0b00, 0b01, 0b10),
    0xb => exchange(0b11, 0b00, 0b01, 0b11),
    0xc => exchange(0b10, 0b01, 0b00, 0b10),
    _ => exchange(0b11, 0b01, 0b00, 0b11)
}
function ClearPair(a, b, rnd) = {
    let d = match a {
        0b00 => 0b01, 0b01 => 0b00,
        0b10 => if eq_bits(b, 0b10) then 0b11 else b,
        _ => if eq_bits(b, 0b01) then 0b01 else 0b00
    };
    let value = if eq_bits(rnd, 0b1) then 0x0000000000008000 else 0x0000000000000000;
    finishAcc(a, value);
    finishAcc(d, value)
}
function Reverse(r, mode) = {
    WriteRn(r, reverseWord(ReadRn(r)));
    if neq_bits(mode, 0x0) then {
        let mask = shift_bits_left(0x0100, unsigned(r));
        M2 = if eq_bits(mode, 0x1) then M2 & not_vec(mask) else M2 | mask
    }
}
val exponent : (bits(64), bits(2)) -> unit
function exponent(x, d) = {
    let v = if eq_bits(x[39..39], 0b1) then not_vec(x) else x;
    let s = sub_bits(leadingZeros(v), 0x0021);
    SV = s;
    if neq_bits(d, 0b00) then WriteAcc(d, sign_extend(s, 64))
}
function ExpStep(r, step, d) = exponent(sign_extend(DataRead(StepAddress(r, step)) @ 0x0000, 64), d)
function ExpReg(r, d) = {
    let x = if eq_bits(r[5..1], 0b10001) then ReadAcc(0b0 @ r[0..0]) else
            if eq_bits(r[5..1], 0b01100) then ReadAcc(0b1 @ r[0..0]) else
            if eq_bits(r, 0b100000) then sign_extend(R6 @ 0x0000, 64) else sign_extend(ReadBus(r) @ 0x0000, 64);
    exponent(x, d)
}
