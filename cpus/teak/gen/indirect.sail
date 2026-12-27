val ReadArp : bits(2) -> bits(16)
val indexedWord : (bits(2), bits(1)) -> bits(16)
function indexedWord(r, bank) = {
    let a = if eq_bits(r[0..0], 0b0) then ReadRn(bank @ 0b00) else ReadRn(bank @ 0b01);
    let b = if eq_bits(r[0..0], 0b0) then ReadRn(bank @ 0b10) else ReadRn(bank @ 0b11);
    if eq_bits(r[1..1], 0b0) then a else b
}
val writeIndexed : (bits(2), bits(1), bits(16)) -> unit
function writeIndexed(r, bank, x) = {
    WriteRn(bank @ 0b00, if eq_bits(r, 0b00) then x else ReadRn(bank @ 0b00));
    WriteRn(bank @ 0b01, if eq_bits(r, 0b01) then x else ReadRn(bank @ 0b01));
    WriteRn(bank @ 0b10, if eq_bits(r, 0b10) then x else ReadRn(bank @ 0b10));
    WriteRn(bank @ 0b11, if eq_bits(r, 0b11) then x else ReadRn(bank @ 0b11))
}
val doubleStep : (bits(16), bits(16), bits(16), bool) -> bits(16)
function doubleStep(addr, delta, modulus, minus) = {
    let m1 = modulus | shift_bits_right(modulus, 1);
    let m2 = m1 | shift_bits_right(m1, 2);
    let m4 = m2 | shift_bits_right(m2, 4);
    let mask = m4 | shift_bits_right(m4, 8);
    let high = addr & not_vec(mask);
    let boundary = and_bool(neq_bits(mask, modulus), eq_bits(addr & mask, if minus then 0x0000 else modulus));
    let edge = if minus then modulus else 0x0000;
    let value = if boundary then edge else add_bits(addr, delta) & mask;
    if eq_bits(modulus[15..1], 0b000000000000000) then addr else high | value
}
val updateAddress : (bits(16), bits(3), bits(3), bits(1)) -> bits(16)
function updateAddress(addr, r, step, disable) = {
    let (modulo, br) = addressMode(r, M2);
    let reverse = and_bool(br, not_bool(modulo));
    let wrap = and_bool(eq_bits(disable, 0b0), and_bool(modulo, not_bool(br)));
    let j = eq_bits(r[2..2], 0b1);
    let full = if j then STEPJ0 else STEPI0;
    let small = if j then STEPJ else STEPI;
    let modulus = zero_extend(if j then MODJ else MODI, 16);
    let legacy = eq_bits(M1[13..13], 0b1);
    let dbl = eq_bits(step[2..2], 0b1);
    let minus = eq_bits(step[0..0], 0b1);
    let single = if minus then 0xffff else 0x0001;
    let delta = if dbl then add_bits(single, single) else stepDelta(step[1..0], full, small, modulo, reverse, M1);
    let circular = if and_bool(dbl, not_bool(legacy)) then
        (if eq_bits(step[1..1], 0b1) then doubleStep(addr, delta, modulus, minus) else
        addressModulo(addressModulo(addr, single, modulus, legacy), single, modulus, legacy))
        else addressModulo(addr, delta, modulus, legacy);
    let next = if wrap then circular else add_bits(addr, delta);
    let reset = if j then M1[15..15] else M1[14..14];
    if and_bool(not_bool(dbl), and_bool(eq_bits(r[1..0], 0b11), eq_bits(reset, 0b1))) then 0x0000 else next
}
function Adjust(r, s, disable) = {
    let next = updateAddress(ReadRn(r), r, s, disable);
    WriteRn(r, next);
    FLAGS = FLAGS[15..9] @ flagBit(eq_bits(next, 0x0000)) @ FLAGS[7..0]
}
function AdjustPair(r, i, j, mode) = {
    let pair = ReadArp(r);
    let a = pair[11..10];
    let b = pair[14..13];
    let x = updateAddress(indexedWord(a, 0b0), 0b0 @ a, ReadArp(i)[2..0], mode[1..1]);
    let y = updateAddress(indexedWord(b, 0b1), 0b1 @ b, ReadArp(j)[7..5], mode[0..0]);
    writeIndexed(a, 0b0, x);
    writeIndexed(b, 0b1, y)
}
val ReadAr : bits(1) -> bits(16)
val CheckOffset : bool -> unit
val addressPair : (bits(16), bits(3), bits(2), bits(1), bool) -> (bits(16), bits(16))
function addressPair(addr, r, off, disable, offset) = {
    let (modulo, br) = addressMode(r, M2);
    let reverse = and_bool(br, not_bool(modulo));
    let wrap = and_bool(eq_bits(disable, 0b0), and_bool(modulo, not_bool(br)));
    let a = if reverse then reverseWord(addr) else addr;
    if offset then {
        let modulus = zero_extend(if eq_bits(r[2..2], 0b1) then MODJ else MODI, 16);
        let m1 = modulus | shift_bits_right(modulus, 1);
        let m2 = m1 | shift_bits_right(m1, 2);
        let m4 = m2 | shift_bits_right(m2, 4);
        let mask = or_vec(or_vec(m4, shift_bits_right(m4, 8)), 0x0001);
        let boundary = and_bool(wrap, eq_bits(a & mask, modulus));
        let plus = if boundary then a & not_vec(mask) else add_bits(a, 0x0001);
        CheckOffset(and_bool(wrap, eq_bits(off, 0b10)));
        let b = if eq_bits(off[1..1], 0b1) then sub_bits(a, 0x0001) else
                if eq_bits(off[0..0], 0b1) then plus else a;
        (a, b)
    } else (a, a)
}
val arAddresses : (bits(2), bits(2), bool) -> (bits(16), bits(16))
function arAddresses(r, s, offset) = {
    let a = ReadAr(r[1..1]);
    let b = ReadAr(s[1..1]);
    let unit = if eq_bits(r[0..0], 0b0) then a[15..13] else a[12..10];
    let mode = if eq_bits(s[0..0], 0b0) then b[9..5] else b[4..0];
    let idx = unit[1..0];
    let low = indexedWord(idx, 0b0);
    let high = indexedWord(idx, 0b1);
    let j = eq_bits(unit[2..2], 0b1);
    let addr = if j then high else low;
    let next = updateAddress(addr, unit, mode[2..0], 0b0);
    writeIndexed(idx, 0b0, if j then low else next);
    writeIndexed(idx, 0b1, if j then next else high);
    addressPair(addr, unit, mode[4..3], 0b0, offset)
}
val arpAddresses : (bits(2), bits(2), bits(1), bits(1), bool) -> (bits(16), bits(16))
function arpAddresses(r, s, bank, disable, offset) = {
    let a = ReadArp(r);
    let b = ReadArp(s);
    let j = eq_bits(bank, 0b1);
    let idx = if j then a[14..13] else a[11..10];
    let mode = if j then b[9..5] else b[4..0];
    let unit = bank @ idx;
    let addr = indexedWord(idx, bank);
    let next = updateAddress(addr, unit, mode[2..0], disable);
    writeIndexed(idx, bank, next);
    addressPair(addr, unit, mode[4..3], disable, offset)
}
