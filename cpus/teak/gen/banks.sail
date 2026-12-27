register AR0 : bits(16)
register AR1 : bits(16)
register ARP0 : bits(16)
register ARP1 : bits(16)
register ARP2 : bits(16)
register ARP3 : bits(16)
register R0B : bits(16)
register R1B : bits(16)
register R4B : bits(16)
register R7B : bits(16)
register STEPIB : bits(16)
register STEPJB : bits(16)
register MODIB : bits(16)
register MODJB : bits(16)
register STEPI0B : bits(16)
register STEPJ0B : bits(16)
register REPCS : bits(16)
register A1S : bits(64)
register B1S : bits(64)
register SFLAGS : bits(16)
register SFC1 : bits(16)
register SPCMHI : bits(16)
register SPS0 : bits(16)
register SPS1 : bits(16)
register SPAGE : bits(16)
register SM0 : bits(16)
register SM1 : bits(16)
register SM2 : bits(16)
register SM3 : bits(16)
register SAR0 : bits(16)
register SAR1 : bits(16)
register SARP0 : bits(16)
register SARP1 : bits(16)
register SARP2 : bits(16)
register SARP3 : bits(16)
val ReadStatus : bits(4) -> bits(16)
function ReadStatus(r) = if eq_bits(r[3..3], 0b1) then ReadBus(0b100 @ r[2..0]) else
    if eq_bits(r[2..1], 0b00) then ReadAr(r[0..0]) else ReadArp(sub_bits(r[1..0], 0b10))
function LowStatus(a, r, k) = {
    let idx = k[0..0] @ r;
    if eq_bits(k[1..1], 0b0) then WriteStatus(idx, saturatedBus(a)[15..0]) else
        finishAcc(a, zero_extend(ReadStatus(idx), 64))
}
function StatusMemory(r, s, d, k) = {
    let (addr, _) = arAddresses(0b0 @ r, 0b0 @ s, false);
    match k {
        0x0 => DataWrite(addr, REPC), 0x1 => DataWrite(addr, ReadStatus(0b0 @ d)),
        0x2 => DataWrite(addr, ReadStatus(0b1 @ d)), 0x3 => REPC = DataRead(addr),
        0x4 => WriteStatus(0b0 @ d, DataRead(addr)), _ => WriteStatus(0b1 @ d, DataRead(addr))
    }
}
function StatusOffset(r, x, load) = {
    let addr = add_bits(R7, x);
    if eq_bits(load, 0b1) then WriteStatus(r, DataRead(addr)) else DataWrite(addr, ReadStatus(r))
}
function PushImm(x) = {
    let addr = sub_bits(SP, 0x0001);
    SP = addr;
    DataWrite(addr, x)
}
val popWord : unit -> bits(16)
function popWord() = {
    let addr = SP;
    SP = add_bits(addr, 0x0001);
    DataRead(addr)
}
val pushDouble : bits(32) -> unit
function pushDouble(x) = { PushImm(x[15..0]); PushImm(x[31..16]) }
val popDouble : unit -> bits(32)
function popDouble() = { let hi = popWord(); let lo = popWord(); hi @ lo }
function StackBus(r, load) = if eq_bits(load, 0b1) then MoveDestination(r, popWord()) else PushImm(MoveSource(r))
function StackExt(a, load) = if eq_bits(load, 0b1) then {
    let x = sign_extend(popWord()[7..0] @ ReadAcc(a)[31..0], 64);
    FLAGS = accFlags(FLAGS, x); WriteAcc(a, x)
} else PushImm(saturatedBus(a)[47..32])
function StackStatus(r, load) = if eq_bits(load, 0b1) then WriteStatus(r, popWord()) else PushImm(ReadStatus(r))
function StackProduct(i, load) = if eq_bits(load, 0b1) then putProduct(i, popDouble()) else pushDouble(productValue(i)[31..0])
function StackSpecial(r, load) = if eq_bits(load, 0b0) then {
    let v = match r { 0x0 => PRPAGE, 0x1 => R6, 0x2 => REPC, 0x3 => X0, 0x4 => X1, _ => Y1 };
    PushImm(v)
} else {
    let v = popWord();
    match r {
        0x0 => PRPAGE = v, 0x1 => R6 = v, 0x2 => REPC = v,
        0x3 => X0 = v, 0x4 => X1 = v, 0x5 => Y1 = v,
        _ => finishAcc(0b0 @ r[0..0], sign_extend(v, 64))
    }
}
function StackAcc(a, load) = if eq_bits(load, 0b1) then {
    let x = sign_extend(popDouble(), 64);
    FLAGS = accFlags(FLAGS, x); WriteAcc(a, x)
} else pushDouble(saturatedBus(a)[31..0])
function Bank(mask) = {
    let wide = eq_bits(M1[12..12], 0b1);
    let r4 = ReadRn(0b100);
    let change4 = eq_bits(mask[1..1], 0b1);
    WriteRn(0b100, if change4 then R4B else r4);
    R4B = if change4 then r4 else R4B;
    let r1 = ReadRn(0b001);
    let change1 = eq_bits(mask[2..2], 0b1);
    WriteRn(0b001, if change1 then R1B else r1);
    R1B = if change1 then r1 else R1B;
    let r0 = ReadRn(0b000);
    let change0 = eq_bits(mask[3..3], 0b1);
    WriteRn(0b000, if change0 then R0B else r0);
    R0B = if change0 then r0 else R0B;
    let r7 = ReadRn(0b111);
    let change7 = eq_bits(mask[4..4], 0b1);
    WriteRn(0b111, if change7 then R7B else r7);
    R7B = if change7 then r7 else R7B;
    let swapI = eq_bits(mask[0..0], 0b1);
    let prevSTEPI = STEPI;
    STEPI = if swapI then STEPIB[6..0] else prevSTEPI;
    STEPIB = if swapI then zero_extend(prevSTEPI, 16) else STEPIB;
    let prevMODI = MODI;
    MODI = if swapI then MODIB[8..0] else prevMODI;
    MODIB = if swapI then zero_extend(prevMODI, 16) else MODIB;
    let prevSTEPI0 = STEPI0;
    STEPI0 = if and_bool(wide, swapI) then STEPI0B[15..0] else prevSTEPI0;
    STEPI0B = if and_bool(wide, swapI) then zero_extend(prevSTEPI0, 16) else STEPI0B;
    let swapJ = eq_bits(mask[5..5], 0b1);
    let prevSTEPJ = STEPJ;
    STEPJ = if swapJ then STEPJB[6..0] else prevSTEPJ;
    STEPJB = if swapJ then zero_extend(prevSTEPJ, 16) else STEPJB;
    let prevMODJ = MODJ;
    MODJ = if swapJ then MODJB[8..0] else prevMODJ;
    MODJB = if swapJ then zero_extend(prevMODJ, 16) else MODJB;
    let prevSTEPJ0 = STEPJ0;
    STEPJ0 = if and_bool(wide, swapJ) then STEPJ0B[15..0] else prevSTEPJ0;
    STEPJ0B = if and_bool(wide, swapJ) then zero_extend(prevSTEPJ0, 16) else STEPJ0B
}
function BankAddress(mode, a, b) = {
    let chooseAR0 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b11), eq_bits(a, 0b00)));
    let oldAR0 = AR0;
    AR0 = if chooseAR0 then SAR0 else oldAR0;
    SAR0 = if chooseAR0 then oldAR0 else SAR0;
    let chooseAR1 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b11), eq_bits(a, 0b01)));
    let oldAR1 = AR1;
    AR1 = if chooseAR1 then SAR1 else oldAR1;
    SAR1 = if chooseAR1 then oldAR1 else SAR1;
    let chooseARP0 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b01), eq_bits(b, 0b00)));
    let oldARP0 = ARP0;
    ARP0 = if chooseARP0 then SARP0 else oldARP0;
    SARP0 = if chooseARP0 then oldARP0 else SARP0;
    let chooseARP1 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b01), eq_bits(b, 0b01)));
    let oldARP1 = ARP1;
    ARP1 = if chooseARP1 then SARP1 else oldARP1;
    SARP1 = if chooseARP1 then oldARP1 else SARP1;
    let chooseARP2 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b01), eq_bits(b, 0b10)));
    let oldARP2 = ARP2;
    ARP2 = if chooseARP2 then SARP2 else oldARP2;
    SARP2 = if chooseARP2 then oldARP2 else SARP2;
    let chooseARP3 = or_bool(eq_bits(mode, 0b00), and_bool(neq_bits(mode, 0b01), eq_bits(b, 0b11)));
    let oldARP3 = ARP3;
    ARP3 = if chooseARP3 then SARP3 else oldARP3;
    SARP3 = if chooseARP3 then oldARP3 else SARP3
}
function Context(restore) = {
    let save = eq_bits(restore, 0b0);
    let f = FLAGS;
    let carry = FC1;
    let saved = SFLAGS;
    let c = SFC1;
    SFLAGS = if save then zero_extend(f[8..0], 16) else saved;
    SFC1 = if save then zero_extend(carry, 16) else c;
    FC1 = if save then carry else c[0..0];
    let origPCMHI = PCMHI;
    PCMHI = SPCMHI[1..0];
    SPCMHI = zero_extend(origPCMHI, 16);
    let origPS0 = PS0;
    PS0 = SPS0[1..0];
    SPS0 = zero_extend(origPS0, 16);
    let origPS1 = PS1;
    PS1 = SPS1[1..0];
    SPS1 = zero_extend(origPS1, 16);
    let origPAGE = PAGE;
    PAGE = SPAGE[7..0];
    SPAGE = zero_extend(origPAGE, 16);
    let origM1 = M1;
    M1 = SM1[15..0];
    SM1 = zero_extend(origM1, 16);
    let origM2 = M2;
    M2 = SM2[15..0];
    SM2 = zero_extend(origM2, 16);
    let old0 = M0;
    let old3 = M3;
    M0 = (old0 & 0xff1c) | SM0;
    M3 = (old3 & 0xf0ff) | SM3;
    SM0 = old0 & 0x00e3;
    SM3 = old3 & 0x0f00;
    BankAddress(0b00, 0b00, 0b00);
    let change = eq_bits(old3[15..15], 0b0);
    let counter = REPC;
    let shadow = REPCS;
    REPCS = if and_bool(save, change) then counter else shadow;
    REPC = if and_bool(not_bool(save), change) then shadow else counter;
    let exchange = eq_bits(old3[13..13], 0b1);
    let a = ReadAcc(0b11);
    let b = ReadAcc(0b01);
    let asaved = A1S;
    let bsaved = B1S;
    A1S = if and_bool(save, not_bool(exchange)) then a else asaved;
    B1S = if and_bool(save, not_bool(exchange)) then b else bsaved;
    WriteAcc(0b11, if exchange then b else if save then a else asaved);
    WriteAcc(0b01, if exchange then a else if save then b else bsaved);
    FLAGS = if save then (if exchange then accFlags(f, b) else f) else f[15..9] @ saved[8..0]
}
