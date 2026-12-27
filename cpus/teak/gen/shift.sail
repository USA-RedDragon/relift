val condition : (bits(4), bits(16)) -> bool
function condition(cc, f) = {
    let mask = if eq_bits(cc, 0x0) then 0x0000 else
               if eq_bits(cc, 0x1) then 0x0001 else if eq_bits(cc, 0x2) then 0x0001 else
               if eq_bits(cc, 0x3) then 0x0003 else if eq_bits(cc, 0x4) then 0x0002 else
               if eq_bits(cc, 0x5) then 0x0002 else if eq_bits(cc, 0x6) then 0x0003 else
               if eq_bits(cc, 0x7) then 0x0004 else if eq_bits(cc, 0x8) then 0x0008 else
               if eq_bits(cc, 0x9) then 0x0010 else if eq_bits(cc, 0xa) then 0x0020 else
               if eq_bits(cc, 0xb) then 0x00c0 else if eq_bits(cc, 0xc) then 0x0100 else
               if eq_bits(cc, 0xf) then 0x0400 else 0x0200;
    let clear = shift_bits_right(0x309d, unsigned(cc));
    eq_bits(flagBit(eq_bits(f & mask, 0x0000)), clear[0..0])
}
val shiftAcc : (bits(64), bits(16), bits(16), bits(16)) -> (bits(64), bits(16))
function shiftAcc(x, sv, mode, f) = {
    let logic = eq_bits(mode[7..7], 0b1);
    let right = eq_bits(sv[15..15], 0b1);
    let negative = eq_bits(x[39..39], 0b1);
    let amount = if right then sub_bits(0x0000, sv) else sv;
    let small = lt_int(unsigned(amount), 40);
    let n = unsigned(if small then amount else 0x0028);
    let raw = zero_extend(x[39..0], 64);
    let left = shift_bits_left(raw, n);
    let down = if logic then shift_bits_right(raw, n) else shift_bits_right_arith(x, n);
    let tmp = if right then down else left;
    let v = sign_extend(tmp[39..0], 64);
    let out = shift_bits_right(shift_bits_left(raw, 1), n);
    let carry = if right then (if small then out[0..0] else flagBit(and_bool(negative, not_bool(logic)))) else
                (if small then left[40..40] else 0b0);
    let lost = neq_bits(shift_bits_right_arith(v, n), x);
    let overflow = and_bool(not_bool(right), lost);
    let ov = if logic then f[4..4] else flagBit(overflow);
    let sticky = if logic then f[7..7] else or_vec(f[7..7], ov);
    let flags = accFlags(f[15..8] @ sticky @ f[6..5] @ ov @ carry @ f[2..0], v);
    let clamp = and_bool(and_bool(not_bool(logic), eq_bits(mode[1..1], 0b0)), or_bool(overflow, eq_bits(flags[5..5], 0b1)));
    let limit = if negative then 0xffffffff80000000 else 0x000000007fffffff;
    (if clamp then limit else v, flags[15..7] @ or_vec(flags[6..6], flagBit(clamp)) @ flags[5..0])
}
val writeConditional : (bits(2), bool, bits(64), bits(16)) -> unit
function writeConditional(d, active, v, f) = {
    FLAGS = if active then f else FLAGS;
    WriteAcc(d, if active then v else ReadAcc(d))
}
function ShiftCond(a, d, cc) = {
    let (v, f) = shiftAcc(ReadAcc(a), SV, M0, FLAGS);
    writeConditional(d, condition(cc, FLAGS), v, f)
}
function ShiftImm(a, d, n) = {
    let (v, f) = shiftAcc(ReadAcc(a), sign_extend(n, 16), M0, FLAGS);
    FLAGS = f;
    WriteAcc(d, v)
}
val modifySum : (bits(64), bits(64), bits(1)) -> (bits(64), bits(16))
function modifySum(x, y, sub) = {
    let (v, f) = accumulatorSum(x, y, sub, FLAGS);
    saturateSum(v, f, M0)
}
val rotateAcc : (bits(64), bool, bits(16)) -> (bits(64), bits(16))
function rotateAcc(x, right, f) = {
    let v = if right then f[3..3] @ x[39..1] else x[38..0] @ f[3..3];
    let carry = if right then x[0..0] else x[39..39];
    let result = sign_extend(v, 64);
    (result, accFlags(f[15..4] @ carry @ f[2..0], result))
}
function Modify(op, a, cc) = {
    let (v, f) = match op {
        0x0 => shiftAcc(ReadAcc(a), 0xffff, M0, FLAGS),
        0x1 => shiftAcc(ReadAcc(a), 0xfffc, M0, FLAGS),
        0x2 => shiftAcc(ReadAcc(a), 0x0001, M0, FLAGS),
        0x3 => shiftAcc(ReadAcc(a), 0x0004, M0, FLAGS),
        0x4 => rotateAcc(ReadAcc(a), true, FLAGS),
        0x5 => rotateAcc(ReadAcc(a), false, FLAGS),
        0x6 => saturateSum(0x0000000000000000, FLAGS, M0),
        0x7 => saturateSum(0x0000000000008000, FLAGS, M0),
        0x8 => { let inv = not_vec(ReadAcc(a)); (inv, accFlags(FLAGS, inv)) },
        0x9 => modifySum(0x0000000000000000, ReadAcc(a), 0b1),
        0xa => modifySum(ReadAcc(a), 0x0000000000008000, 0b0),
        0xb => modifySum(productValue(0b0), 0x0000000000008000, 0b0),
        0xc => saturateSum(0x0000000000008000, FLAGS, M0),
        0xd => modifySum(ReadAcc(a), 0x0000000000000001, 0b0),
        0xe => modifySum(ReadAcc(a), 0x0000000000000001, 0b1),
        _ => saturateSum(ReadAcc(xor_vec(a, 0b01)), FLAGS, M0)
    };
    writeConditional(a, condition(cc, FLAGS), v, f)
}
val NextRn : (bits(3), bits(2)) -> bits(16)
function Norm(a, r, s) = {
    let active = eq_bits(FLAGS[2..2], 0b0);
    let old = ReadRn(r);
    let d = 0b1 @ a;
    let x = ReadAcc(d);
    let (v, f) = accumulatorSum(x, x, 0b0, FLAGS);
    let updated = NextRn(r, s);
    let zero = flagBit(eq_bits(updated, 0x0000));
    WriteRn(r, if active then updated else old);
    writeConditional(d, active, v, accFlags(f[15..9] @ zero @ f[7..0], v))
}