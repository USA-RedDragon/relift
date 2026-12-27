register M1 : bits(16)
val addressModulo : (bits(16), bits(16), bits(16), bool) -> bits(16)
function addressModulo(addr, delta, modulus, legacy) = {
    let negative = eq_bits(delta[15..15], 0b1);
    let magnitude = if negative then not_vec(delta) else delta;
    let seed = if legacy then modulus | magnitude else modulus;
    let m1 = seed | shift_bits_right(seed, 1);
    let m2 = m1 | shift_bits_right(m1, 2);
    let m4 = m2 | shift_bits_right(m2, 4);
    let mask = m4 | shift_bits_right(m4, 8);
    let low = addr & mask;
    let high = addr & not_vec(mask);
    let sum = add_bits(addr, delta) & mask;
    let endp = add_bits(modulus, 0x0001);
    let wrap = if legacy then eq_bits(low, modulus) else eq_bits(sum, endp & mask);
    let ascending = if wrap then 0x0000 else sum;
    let base = if legacy then modulus else add_bits(endp, delta) & mask;
    let descending = if eq_bits(low, 0x0000) then base else sum;
    let next = if negative then high | descending else high | ascending;
    if or_bool(eq_bits(delta, 0x0000), eq_bits(modulus, 0x0000)) then addr else next
}
val addressMode : (bits(3), bits(16)) -> (bool, bool)
function addressMode(r, mode) = {
    let pair = shift_bits_right(mode, unsigned(r));
    (eq_bits(pair[0..0], 0b1), eq_bits(pair[8..8], 0b1))
}
val stepDelta : (bits(2), bits(16), bits(7), bool, bool, bits(16)) -> bits(16)
function stepDelta(step, full, small, modulo, reverse, mode) = {
    let wide = eq_bits(mode[13..12], 0b01);
    let modstep = if modulo then sign_extend(full[8..0], 16) else full;
    let shortstep = if reverse then full else sign_extend(small, 16);
    let increment = if wide then modstep else shortstep;
    if eq_bits(step, 0b00) then 0x0000 else if eq_bits(step, 0b01) then 0x0001 else
    if eq_bits(step, 0b10) then 0xffff else increment
}
function NextRn(r, step) = {
    let addr = ReadRn(r);
    let (modulo, br) = addressMode(r, M2);
    let reverse = and_bool(br, not_bool(modulo));
    let wrap = and_bool(modulo, not_bool(br));
    let j = eq_bits(r[2..2], 0b1);
    let full = if j then STEPJ0 else STEPI0;
    let small = if j then STEPJ else STEPI;
    let modulus = if j then MODJ else MODI;
    let delta = stepDelta(step, full, small, modulo, reverse, M1);
    let circular = addressModulo(addr, delta, zero_extend(modulus, 16), eq_bits(M1[13..13], 0b1));
    let next = if wrap then circular else add_bits(addr, delta);
    let reset = if j then M1[15..15] else M1[14..14];
    if and_bool(eq_bits(r[1..0], 0b11), eq_bits(reset, 0b1)) then 0x0000 else next
}
function StepAddress(r, step) = {
    let addr = ReadRn(r);
    let (modulo, br) = addressMode(r, M2);
    let reverse = and_bool(br, not_bool(modulo));
    WriteRn(r, NextRn(r, step));
    if reverse then reverseWord(addr) else addr
}
val MoveSource : bits(5) -> bits(16)
val MoveDestination : (bits(5), bits(16)) -> unit
function StepMove(r, s, d, kind) = match kind {
    0x0 => finishAcc(d[1..0], sign_extend(DataRead(StepAddress(r, s)), 64)),
    0x1 => MoveDestination(d, DataRead(StepAddress(r, s))),
    0x2 => { let value = MoveSource(d); DataWrite(StepAddress(r, s), value) },
    0x3 => { let value = R6; DataWrite(StepAddress(r, s), value) },
    _ => R6 = DataRead(StepAddress(r, s))
}
