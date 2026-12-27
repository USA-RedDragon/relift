val WriteAddress : (bits(3), bits(16)) -> unit
val WriteStatus : (bits(4), bits(16)) -> unit
val WriteBus : (bits(6), bits(16)) -> unit
function WriteStatus(r, v) = if eq_bits(r[3..3], 0b1) then WriteBus(0b100 @ r[2..0], v) else
    WriteAddress(r[2..0], if eq_bits(r[2..1], 0b00) then v else v & 0x6fff)
val NextWord : unit -> bits(32)
val ProgramRead : bits(32) -> bits(16)
val ProgramWrite : (bits(32), bits(16)) -> unit
val halfWord : (bits(64), bits(1)) -> bits(16)
function halfWord(x, high) = if eq_bits(high, 0b1) then x[31..16] else x[15..0]
function MovAcc(a, b) = finishAcc(b, ReadAcc(a))
function FromLow(a, kind) = match kind {
    0x0 => X0 = saturatedBus(a)[15..0], 0x1 => X1 = saturatedBus(a)[15..0],
    0x2 => Y1 = saturatedBus(a)[15..0], 0x3 => PRPAGE = zero_extend(ReadAcc(a)[3..0], 16),
    _ => REPC = saturatedBus(a)[15..0]
}
function ToPage(a, x, rn) = {
    let v = if eq_bits(rn, 0b1) then ReadBus(0b000 @ a) else halfWord(saturatedBus(a[2..1]), a[0..0]);
    DataWrite(Paged(PAGE, x), v)
}
val relativeAddress : (bits(16), bits(1)) -> bits(16)
function relativeAddress(x, relative) = if eq_bits(relative, 0b1) then add_bits(R7, x) else x
function StoreLow(a, x, relative) = DataWrite(relativeAddress(x, relative), saturatedBus(0b1 @ a)[15..0])
function LoadAx(x, a, relative) = finishAcc(0b1 @ a, sign_extend(DataRead(relativeAddress(x, relative)), 64))
function LoadPage(x, b, kind) = {
    let v = DataRead(Paged(PAGE, x));
    match kind {
        0x0 => finishAcc(b[1..0], sign_extend(v, 64)),
        0x1 => finishAcc(b[2..1], if eq_bits(b[0..0], 0b1) then sign_extend(v @ 0x0000, 64) else zero_extend(v, 64)),
        0x2 => {
            let d = 0b1 @ b[0..0];
            let y = ReadAcc(d)[63..32] @ v @ 0x0000;
            FLAGS = accFlags(FLAGS, y);
            WriteAcc(d, y)
        },
        _ => WriteBus(0b000 @ b, v)
    }
}
val setIcr : bits(16) -> unit
function setIcr(v) = {
    M3 = M3[15..4] @ v[3..0];
    STT2 = if eq_bits(v[4..4], 0b1) then STT2 & 0x000f else STT2
}
function FromSpecial(d, k) = {
    let v = match k {
        0x0 => 0x00 @ STT2[14..12] @ STT2[15..15] @ M3[3..0],
        0x1 => REPC, 0x2 => X0, 0x3 => X1, 0x4 => Y1,
        0x5 => PRPAGE, 0x6 => REPC, 0x7 => MIXP,
        0x8 => productValue(0b0)[31..16], _ => R6
    };
    finishAcc(d, if or_bool(eq_bits(k, 0x5), eq_bits(k, 0x6)) then zero_extend(v, 64) else sign_extend(v, 64))
}
function LoadImmediate(v, r, kind) = match kind {
    0x0 => finishAcc(r[1..0], sign_extend(v, 64)),
    0x1 => MoveDestination(r, v), 0x2 => setIcr(v),
    0x3 => finishAcc(0b1 @ r[0..0], shift_bits_left(sign_extend(v, 64), 16)),
    0x4 => MoveDestination(r, v),
    0x5 => finishAcc(0b1 @ r[0..0], zero_extend(v, 64)),
    0x6 => WriteStatus(0b0 @ r[2..0], v),
    _ => WriteStatus(0b1 @ r[2..0], v)
}
function SpecialBus(r, k) = match k {
    0x0 => MoveDestination(r, DataRead(SP)), 0x1 => MoveDestination(r, MIXP),
    0x2 => setIcr(MoveSource(r)), 0x3 => MIXP = MoveSource(r),
    0x4 => MoveDestination(r, productValue(0b0)[31..16]),
    0x5 => MoveDestination(r, R6), _ => R6 = MoveSource(r)
}
function FixedCopy(k) = match k {
    0x0 => STEPI0 = MoveSource(0b11100), 0x1 => STEPJ0 = MoveSource(0b11100),
    0x2 => MoveDestination(0b11100, STEPI0), 0x3 => MoveDestination(0b11100, STEPJ0),
    0x4 => R6 = MIXP, 0x5 => R6 = productValue(0b0)[31..16], _ => MIXP = R6
}
function RegToB(r, b) = {
    let x = match r {
        0b01011 => productValue(0b0), 0b11000 => ReadAcc(0b10), 0b11001 => ReadAcc(0b11),
        _ => sign_extend(MoveSource(r), 64)
    };
    finishAcc(0b0 @ b, x)
}
function RegCopy(a, b) = match a {
    0b01011 => finishAcc(0b1 @ b[0..0], productValue(0b0)),
    0b01100 => {
        let pc = NextWord();
        if eq_bits(b[4..1], 0xc) then finishAcc(0b1 @ b[0..0], zero_extend(pc, 64)) else MoveDestination(b, pc[15..0])
    },
    _ => MoveDestination(b, MoveSource(a))
}
val putProduct : (bits(1), bits(32)) -> unit
function putProduct(i, x) = if eq_bits(i, 0b0) then { P0 = x; PE0 = x[31..31] } else { P1 = x; PE1 = x[31..31] }
function MoveProduct(a, load) = if eq_bits(load, 0b1) then finishAcc(a, productValue(0b1)) else putProduct(0b0, saturatedBus(a)[31..0])
function WideMove(a, r, s, k) = {
    let (hi, lo) = arAddresses(r, s, true);
    let i = a[0..0];
    if or_bool(eq_bits(k, 0x2), eq_bits(k, 0x4)) then {
        let l = DataRead(lo);
        let w = DataRead(hi) @ l;
        if eq_bits(k, 0x2) then putProduct(i, w) else finishAcc(a, sign_extend(w, 64))
    } else {
        let v = match k {
            0x0 => if eq_bits(i, 0b0) then P0 else P1,
            0x1 => productValue(i)[31..0], _ => saturatedBus(a)[31..0]
        };
        DataWrite(lo, v[15..0]); DataWrite(hi, v[31..16])
    }
}
function HighY(a, r, s) = {
    let (hi, lo) = arAddresses(r, s, true);
    DataWrite(lo, Y0); DataWrite(hi, satBus(ReadAcc(0b1 @ a))[31..16])
}
function HighPair(a, b, r, s) = storeHighPair(0b0 @ r, 0b0 @ s, a, b)
val pairAddresses : (bits(2), bits(2), bits(2)) -> (bits(16), bits(16))
function pairAddresses(r, i, j) = {
    let (a, _) = arpAddresses(r, i, 0b0, 0b0, false);
    let (b, _) = arpAddresses(r, j, 0b1, 0b0, false);
    (a, b)
}
function PairMove(d, r, i, j, mode) = {
    let (a, b) = pairAddresses(0b0 @ r, 0b0 @ i, 0b0 @ j);
    let reverse = eq_bits(mode[0..0], 0b1);
    if eq_bits(mode[1..1], 0b0) then {
        let v = satBus(ReadAcc(d));
        DataWrite(if reverse then b else a, v[31..16]); DataWrite(if reverse then a else b, v[15..0])
    } else {
        let x = DataRead(a); let y = DataRead(b);
        WriteAcc(d, sign_extend(if reverse then y @ x else x @ y, 64))
    }
}
function Exchange(d, r, i, j, mode) = {
    let (a, b) = pairAddresses(r, i, j);
    let reverse = eq_bits(mode[1..1], 0b1);
    let reg = 0b1 @ d;
    DataWrite(if reverse then a else b, satBus(ReadAcc(reg))[31..16]);
    let x = DataRead(if reverse then b else a);
    WriteAcc(reg, sign_extend(x @ mode[0..0] @ 0b000000000000000, 64))
}
val programAddress : bits(16) -> bits(32)
function programAddress(v) = zero_extend(PCMHI @ v, 32)
function ProgramStore(r, s, u, t) = {
    let src = StepAddress(0b0 @ r, s);
    let dst = programAddress(StepAddress(0b10 @ u, t));
    ProgramWrite(dst, DataRead(src))
}
function ProgramLoad(a, d, full) = {
    let v = ReadAcc(0b1 @ a);
    let src = if eq_bits(full, 0b1) then zero_extend(v[17..0], 32) else programAddress(v[15..0]);
    MoveDestination(d, ProgramRead(src))
}
function ProgramCopy(r, s, u, t) = {
    let src = programAddress(StepAddress(r, s));
    let dst = StepAddress(0b0 @ u, t);
    DataWrite(dst, ProgramRead(src))
}