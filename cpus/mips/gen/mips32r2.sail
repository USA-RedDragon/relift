$relift profile mips32r2

$relift patch execute CP0LLBit  = 0b1; ==> ();
$relift patch execute CP0LLAddr = pAddr; ==> ();
$relift patch execute CP0LLBit[0] & (CP0LLAddr == pAddr) ==> true

val MIPS_Branch : bits(64) -> unit
function execute_branch(pc) = MIPS_Branch(pc)

val mips_run : option(ast) -> unit
function mips_run(x) = match x {
  Some(a) => execute(a),
  None() => SignalException(ResI)
}

function NotWordVal (word) = false

union clause ast = MIPS32_CLZ : (regno, regno)
function clause decode (0b011100 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b100000) = Some(MIPS32_CLZ(rs, rd))
function clause execute (MIPS32_CLZ(rs, rd)) = {
  let x = rGPR(rs)[31 .. 0];
  wGPR(rd) = sign_extend(to_bits(32, count_leading_zeros(x)))
}

union clause ast = MIPS32_CLO : (regno, regno)
function clause decode (0b011100 @ rs : regno @ rt : regno @ rd : regno @ 0b00000 @ 0b100001) = Some(MIPS32_CLO(rs, rd))
function clause execute (MIPS32_CLO(rs, rd)) = {
  let x = rGPR(rs)[31 .. 0];
  wGPR(rd) = sign_extend(to_bits(32, count_leading_zeros(~(x))))
}

val MIPS_UserSync : unit -> unit

function clause execute (SYNC()) = MIPS_UserSync()

union clause ast = MIPS32_RDHWR_USERLOCAL : regno
function clause decode (0b011111 @ 0b00000 @ rt : regno @ 0b11101 @ 0b00000 @ 0b111011) = Some(MIPS32_RDHWR_USERLOCAL(rt))
function clause execute (MIPS32_RDHWR_USERLOCAL(rt)) = wGPR(rt) = CP0UserLocal

union clause ast = EXT : (regno, regno, regno, regno)
function clause decode (0b011111 @ rs : regno @ rt : regno @ msbd : regno @ lsb : regno @ 0b000000) = Some(EXT(rs, rt, msbd, lsb))
function clause execute (EXT(rs, rt, msbd, lsb)) = {
  let x = rGPR(rs)[31 .. 0];
  let m : bits(32) = 0xFFFFFFFF >> (31 - unsigned(msbd));
  wGPR(rt) = zero_extend((x >> unsigned(lsb)) & m)
}

union clause ast = INS : (regno, regno, regno, regno)
function clause decode (0b011111 @ rs : regno @ rt : regno @ msb : regno @ lsb : regno @ 0b000100) = Some(INS(rs, rt, msb, lsb))
function clause execute (INS(rs, rt, msb, lsb)) = {
  let x = rGPR(rs)[31 .. 0];
  let y = rGPR(rt)[31 .. 0];
  let m : bits(32) = (0xFFFFFFFF >> (31 - unsigned(msb))) & (0xFFFFFFFF << unsigned(lsb));
  wGPR(rt) = sign_extend((y & ~m) | ((x << unsigned(lsb)) & m))
}

union clause ast = WSBH : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b00010 @ 0b100000) = Some(WSBH(rt, rd))
function clause execute (WSBH(rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  wGPR(rd) = sign_extend(x[23 .. 16] @ x[31 .. 24] @ x[7 .. 0] @ x[15 .. 8])
}

union clause ast = SEB : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b10000 @ 0b100000) = Some(SEB(rt, rd))
function clause execute (SEB(rt, rd)) = wGPR(rd) = sign_extend(rGPR(rt)[7 .. 0])

union clause ast = SEH : (regno, regno)
function clause decode (0b011111 @ 0b00000 @ rt : regno @ rd : regno @ 0b11000 @ 0b100000) = Some(SEH(rt, rd))
function clause execute (SEH(rt, rd)) = wGPR(rd) = sign_extend(rGPR(rt)[15 .. 0])

val MIPS_DivZero : unit -> unit

function clause execute (DIV(rs, rt)) = {
  let n = signed(rGPR(rs)[31 .. 0]);
  let d = signed(rGPR(rt)[31 .. 0]);
  if d == 0 then MIPS_DivZero() else {
    LO = sign_extend(get_slice_int(32, quot_round_zero(n, d), 0));
    HI = sign_extend(get_slice_int(32, rem_round_zero(n, d), 0))
  }
}

function clause execute (DIVU(rs, rt)) = {
  let n = unsigned(rGPR(rs)[31 .. 0]);
  let d = unsigned(rGPR(rt)[31 .. 0]);
  if d == 0 then MIPS_DivZero() else {
    LO = sign_extend(get_slice_int(32, quot_round_zero(n, d), 0));
    HI = sign_extend(get_slice_int(32, rem_round_zero(n, d), 0))
  }
}

function isAddressAligned (addr, wordType) = match wordType {
  B => true,
  H => addr[0] == bitzero,
  W => addr[1 .. 0] == 0b00,
  D => addr[2 .. 0] == 0b000
}

union clause ast = MIPS32_ROTR : (regno, regno, regno)
function clause decode (0b000000 @ 0b00001 @ rt : regno @ rd : regno @ sa : regno @ 0b000010) = Some(MIPS32_ROTR(rt, rd, sa))
function clause execute (MIPS32_ROTR(rt, rd, sa)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(sa);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

union clause ast = MIPS32_ROTRV : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00001 @ 0b000110) = Some(MIPS32_ROTRV(rs, rt, rd))
function clause execute (MIPS32_ROTRV(rs, rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(rGPR(rs)[4 .. 0]);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

val readD : regno -> bits(64)
val writeD : (regno, bits(64)) -> unit
function readD(n) = rFPR(n | 0b00001)[31 .. 0] @ rFPR(n & 0b11110)[31 .. 0]
function writeD(n, v) = {
  wFPR(n & 0b11110, 0x00000000 @ v[31 .. 0]);
  wFPR(n | 0b00001, 0x00000000 @ v[63 .. 32])
}
