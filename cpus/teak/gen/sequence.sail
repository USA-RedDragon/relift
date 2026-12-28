register REP : bits(16)
register LOOP0START : bits(16)
register LOOP0END : bits(16)
register LOOP0HIGH : bits(16)
register LOOP1START : bits(16)
register LOOP1END : bits(16)
register LOOP1HIGH : bits(16)
register LOOP2START : bits(16)
register LOOP2END : bits(16)
register LOOP2HIGH : bits(16)
register LOOP3START : bits(16)
register LOOP3END : bits(16)
register LOOP3HIGH : bits(16)
val SetPc : bits(32) -> unit
val CheckLoop : bool -> unit
val StoreIf : (bool, bits(16), bits(16)) -> unit
val LoadIf : (bool, bits(16)) -> bits(16)
val BeginGuard : bool -> unit
val EndGuard : unit -> unit
val StaticNext : unit -> bits(32)
val DirectExit : (bits(32), bits(32), bool, bool) -> unit
val depthStatus : (bits(16), bits(3)) -> bits(16)
function depthStatus(status, n) = flagBit(not_bool(eq_bits(n, 0b000))) @ n @ status[11..0]
val Sequence : unit -> unit
function Sequence() = {
    let pc = NextWord();
    let enabled = not_bool(eq_bits(REP, 0x0000));
    let again = and_bool(enabled, not_bool(eq_bits(REPC, 0x0000)));
    REPC = if again then sub_bits(REPC, 0x0001) else REPC;
    REP = if again then REP else 0x0000;
    let base = if again then sub_bits(pc, 0x00000001) else pc;
    let status = STT2;
    let n = status[14..12];
    let end0 = 0b00000000000000 @ LOOP0HIGH[9..8] @ LOOP0END;
    let hit0 = and_bool(eq_bits(status[15..12], 0x9), eq_bits(base, add_bits(end0, 0x00000001)));
    let done0 = and_bool(hit0, eq_bits(LC, 0x0000));
    let jump0 = and_bool(hit0, not_bool(done0));
    LC = if jump0 then sub_bits(LC, 0x0001) else LC;
    let next0 = if jump0 then 0b00000000000000 @ LOOP0HIGH[1..0] @ LOOP0START else base;
    let end1 = 0b00000000000000 @ LOOP1HIGH[9..8] @ LOOP1END;
    let hit1 = and_bool(eq_bits(status[15..12], 0xa), eq_bits(base, add_bits(end1, 0x00000001)));
    let done1 = and_bool(hit1, eq_bits(LOOP1COUNT, 0x0000));
    let jump1 = and_bool(hit1, not_bool(done1));
    LOOP1COUNT = if jump1 then sub_bits(LOOP1COUNT, 0x0001) else LOOP1COUNT;
    let next1 = if jump1 then 0b00000000000000 @ LOOP1HIGH[1..0] @ LOOP1START else next0;
    let end2 = 0b00000000000000 @ LOOP2HIGH[9..8] @ LOOP2END;
    let hit2 = and_bool(eq_bits(status[15..12], 0xb), eq_bits(base, add_bits(end2, 0x00000001)));
    let done2 = and_bool(hit2, eq_bits(LOOP2COUNT, 0x0000));
    let jump2 = and_bool(hit2, not_bool(done2));
    LOOP2COUNT = if jump2 then sub_bits(LOOP2COUNT, 0x0001) else LOOP2COUNT;
    let next2 = if jump2 then 0b00000000000000 @ LOOP2HIGH[1..0] @ LOOP2START else next1;
    let end3 = 0b00000000000000 @ LOOP3HIGH[9..8] @ LOOP3END;
    let hit3 = and_bool(eq_bits(status[15..12], 0xc), eq_bits(base, add_bits(end3, 0x00000001)));
    let done3 = and_bool(hit3, eq_bits(LOOP3COUNT, 0x0000));
    let jump3 = and_bool(hit3, not_bool(done3));
    LOOP3COUNT = if jump3 then sub_bits(LOOP3COUNT, 0x0001) else LOOP3COUNT;
    let next3 = if jump3 then 0b00000000000000 @ LOOP3HIGH[1..0] @ LOOP3START else next2;
    let done = or_bool(or_bool(done0, done1), or_bool(done2, done3));
    STT2 = if done then depthStatus(status, sub_bits(n, 0b001)) else status;
    SetPc(next3)
}
val repeatCount : (bits(2), bits(8)) -> bits(16)
function repeatCount(kind, v) = if eq_bits(kind, 0b00) then 0x00 @ v else if eq_bits(kind, 0b01) then ReadBus(v[5..0]) else R6
function RepeatOne(kind, v) = {
    REPC = repeatCount(kind, v);
    REP = 0x0001
}
function BlockRepeat(kind, v, last) = {
    let pc = NextWord();
    let high = if eq_bits(kind, 0b00) then pc[17..16] else last[17..16];
    let packed = 0b000000 @ high @ 0b000000 @ pc[17..16];
    let count = repeatCount(kind, v);
    let n = STT2[14..12];
    CheckLoop(eq_bits(n[2..2], 0b1));
    LOOP0START = if eq_bits(n, 0b000) then pc[15..0] else LOOP0START;
    LOOP0END = if eq_bits(n, 0b000) then last[15..0] else LOOP0END;
    LOOP0HIGH = if eq_bits(n, 0b000) then packed else LOOP0HIGH;
    LC = if eq_bits(n, 0b000) then count else LC;
    LOOP1START = if eq_bits(n, 0b001) then pc[15..0] else LOOP1START;
    LOOP1END = if eq_bits(n, 0b001) then last[15..0] else LOOP1END;
    LOOP1HIGH = if eq_bits(n, 0b001) then packed else LOOP1HIGH;
    LOOP1COUNT = if eq_bits(n, 0b001) then count else LOOP1COUNT;
    LOOP2START = if eq_bits(n, 0b010) then pc[15..0] else LOOP2START;
    LOOP2END = if eq_bits(n, 0b010) then last[15..0] else LOOP2END;
    LOOP2HIGH = if eq_bits(n, 0b010) then packed else LOOP2HIGH;
    LOOP2COUNT = if eq_bits(n, 0b010) then count else LOOP2COUNT;
    LOOP3START = if eq_bits(n, 0b011) then pc[15..0] else LOOP3START;
    LOOP3END = if eq_bits(n, 0b011) then last[15..0] else LOOP3END;
    LOOP3HIGH = if eq_bits(n, 0b011) then packed else LOOP3HIGH;
    LOOP3COUNT = if eq_bits(n, 0b011) then count else LOOP3COUNT;
    STT2 = depthStatus(STT2, add_bits(n, 0b001))
}
function LeaveLoop(dummy) = {
    let n = STT2[14..12];
    CheckLoop(eq_bits(n, 0b000));
    STT2 = depthStatus(STT2, sub_bits(n, 0b001))
}
val slideFrames : (bits(3), bits(1)) -> unit
function slideFrames(n, restore) = {
    let valid0 = not_bool(eq_bits(n, 0b000));
    let valid1 = and_bool(valid0, not_bool(eq_bits(n, 0b001)));
    let valid2 = and_bool(valid1, not_bool(eq_bits(n, 0b010)));
    let valid3 = and_bool(valid2, not_bool(eq_bits(n, 0b011)));
    if eq_bits(restore, 0b1) then {
        LOOP3START = if valid2 then LOOP2START else LOOP3START;
        LOOP3END = if valid2 then LOOP2END else LOOP3END;
        LOOP3HIGH = if valid2 then LOOP2HIGH else LOOP3HIGH;
        LOOP3COUNT = if valid2 then LOOP2COUNT else LOOP3COUNT;
        LOOP2START = if valid1 then LOOP1START else LOOP2START;
        LOOP2END = if valid1 then LOOP1END else LOOP2END;
        LOOP2HIGH = if valid1 then LOOP1HIGH else LOOP2HIGH;
        LOOP2COUNT = if valid1 then LOOP1COUNT else LOOP2COUNT;
        LOOP1START = if valid0 then LOOP0START else LOOP1START;
        LOOP1END = if valid0 then LOOP0END else LOOP1END;
        LOOP1HIGH = if valid0 then LOOP0HIGH else LOOP1HIGH;
        LOOP1COUNT = if valid0 then LC else LOOP1COUNT
    } else {
        LOOP0START = if valid1 then LOOP1START else LOOP0START;
        LOOP0END = if valid1 then LOOP1END else LOOP0END;
        LOOP0HIGH = if valid1 then LOOP1HIGH else LOOP0HIGH;
        LC = if valid1 then LOOP1COUNT else LC;
        LOOP1START = if valid2 then LOOP2START else LOOP1START;
        LOOP1END = if valid2 then LOOP2END else LOOP1END;
        LOOP1HIGH = if valid2 then LOOP2HIGH else LOOP1HIGH;
        LOOP1COUNT = if valid2 then LOOP2COUNT else LOOP1COUNT;
        LOOP2START = if valid3 then LOOP3START else LOOP2START;
        LOOP2END = if valid3 then LOOP3END else LOOP2END;
        LOOP2HIGH = if valid3 then LOOP3HIGH else LOOP2HIGH;
        LOOP2COUNT = if valid3 then LOOP3COUNT else LOOP2COUNT
    }
}
function RepeatFrame(restore, a) = {
    let n = STT2[14..12];
    let useSp = eq_bits(a, 0b100);
    let ar = ReadAr(a[1..1]);
    let r = if eq_bits(a[0..0], 0b0) then ar[15..13] else ar[12..10];
    let orig = if eq_bits(r[2..2], 0b0) then indexedWord(r[1..0], 0b0) else indexedWord(r[1..0], 0b1);
    let p = if useSp then SP else orig;
    let load = eq_bits(restore, 0b1);
    if load then {
        CheckLoop(eq_bits(n[2..2], 0b1));
        slideFrames(n, restore);
        let f = DataRead(p);
        CheckLoop(and_bool(not_bool(eq_bits(n, 0b000)), eq_bits(f[15..15], 0b0)));
        LOOP0HIGH = f & 0x0303;
        LOOP0END = DataRead(add_bits(p, 0x0001));
        LOOP0START = DataRead(add_bits(p, 0x0002));
        LC = DataRead(add_bits(p, 0x0003));
        STT2 = depthStatus(STT2, add_bits(n, 0b00 @ f[15..15]))
    } else {
        DataWrite(sub_bits(p, 0x0001), LC);
        DataWrite(sub_bits(p, 0x0002), LOOP0START);
        DataWrite(sub_bits(p, 0x0003), LOOP0END);
        DataWrite(sub_bits(p, 0x0004), LOOP0HIGH | (STT2 & 0x8000));
        slideFrames(n, restore);
        STT2 = depthStatus(STT2, if eq_bits(n, 0b000) then n else sub_bits(n, 0b001))
    };
    let q = if load then add_bits(p, 0x0004) else sub_bits(p, 0x0004);
    if useSp then SP = q else {
        writeIndexed(r[1..0], 0b0, if eq_bits(r[2..2], 0b0) then q else indexedWord(r[1..0], 0b0));
        writeIndexed(r[1..0], 0b1, if eq_bits(r[2..2], 0b1) then q else indexedWord(r[1..0], 0b1))
    }
}
function ProgramJump(a, indirect) = {
    let acc = ReadAcc(a);
    if eq_bits(indirect, 0b0) then SetPc(acc[31..0]) else {
        let ptr = zero_extend(acc[17..0], 32);
        let hi = ProgramRead(ptr);
        let lo = ProgramRead(add_bits(ptr, 0x00000001));
        SetPc(hi @ lo)
    }
}
val savePc : (bits(32), bool) -> unit
function savePc(pc, active) = {
    let cpc = eq_bits(M3[14..14], 0b1);
    let second = sub_bits(SP, 0x0002);
    StoreIf(active, sub_bits(SP, 0x0001), if cpc then pc[31..16] else pc[15..0]);
    StoreIf(active, second, if cpc then pc[15..0] else pc[31..16]);
    SP = if active then second else SP
}
function branch(address, relative, cc) = {
    let active = condition(cc, FLAGS);
    let always = eq_bits(cc, 0x0);
    if eq_bits(relative, 0b1) then
        DirectExit(add_bits(StaticNext(), address), add_bits(NextWord(), address), active, always)
    else DirectExit(address, address, active, always)
}
function CallDirect(address, relative, cc) = {
    savePc(NextWord(), condition(cc, FLAGS));
    branch(address, relative, cc)
}
function CallAcc(a, full) = {
    savePc(NextWord(), true);
    let x = ReadAcc(0b1 @ a);
    SetPc(if eq_bits(full, 0b0) then zero_extend(x[15..0], 32) else zero_extend(x[17..0], 32))
}
function ReturnPc(cc, mode, drop) = {
    let active = condition(cc, FLAGS);
    let pc = NextWord();
    let a = LoadIf(active, SP);
    let b = LoadIf(active, add_bits(SP, 0x0001));
    let target = if eq_bits(M3[14..14], 0b1) then b @ a else a @ b;
    SP = if active then add_bits(SP, add_bits(0x0002, 0x00 @ drop)) else SP;
    if not_bool(eq_bits(mode, 0b00)) then IE = if active then 0b1 else IE else ();
    if eq_bits(mode, 0b10) then {
        BeginGuard(active);
        Context(0b1);
        EndGuard()
    } else ();
    SetPc(if active then target else pc)
}

val InterruptVector : unit -> bits(32)
val Interrupt : unit -> unit
function Interrupt() = {
    let pc = NextWord();
    let vector = InterruptVector();
    let pending = M3[11..8] & STT2[3..0];
    let ready = and_bool(eq_bits(IE, 0b1), eq_bits(REP, 0x0000));
    let active = and_bool(ready, not_bool(eq_bits(pending, 0x0)));
    let first = eq_bits(pending[0..0], 0b1);
    let second = eq_bits(pending[1..1], 0b1);
    let third = eq_bits(pending[2..2], 0b1);
    let mask = if first then 0xfffe else if second then 0xfffd else if third then 0xfffb else 0xfff7;
    let entry = if first then 0x00000006 else if second then 0x0000000e else if third then 0x00000016 else zero_extend(vector[17..0], 32);
    let swap = if first then M3[1..1] else if second then M3[2..2] else if third then M3[3..3] else vector[31..31];
    STT2 = if active then STT2 & mask else STT2;
    IE = if active then 0b0 else IE;
    savePc(pc, active);
    BeginGuard(and_bool(active, eq_bits(swap, 0b1)));
    Context(0b0);
    EndGuard();
    SetPc(if active then entry else pc)
}
