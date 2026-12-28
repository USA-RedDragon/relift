$relift profile mips64r2

union clause ast = MIPS64_RDHWR_USERLOCAL : regno
function clause decode (0b011111 @ 0b00000 @ rt : regno @ 0b11101 @ 0b00000 @ 0b111011) = Some(MIPS64_RDHWR_USERLOCAL(rt))
function clause execute (MIPS64_RDHWR_USERLOCAL(rt)) = wGPR(rt) = CP0UserLocal

val MIPS_Branch : bits(64) -> unit
function execute_branch(pc) = MIPS_Branch(pc)

val mips_run : option(ast) -> unit
function mips_run(x) = match x {
  Some(a) => execute(a),
  None() => SignalException(ResI)
}

function NotWordVal (word) = false

function isAddressAligned (addr, wordType) = match wordType {
  B => true,
  H => addr[0] == bitzero,
  W => addr[1 .. 0] == 0b00,
  D => addr[2 .. 0] == 0b000
}

union clause ast = MIPS64_ROTR : (regno, regno, regno)
function clause decode (0b000000 @ 0b00001 @ rt : regno @ rd : regno @ sa : regno @ 0b000010) = Some(MIPS64_ROTR(rt, rd, sa))
function clause execute (MIPS64_ROTR(rt, rd, sa)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(sa);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

union clause ast = MIPS64_ROTRV : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00001 @ 0b000110) = Some(MIPS64_ROTRV(rs, rt, rd))
function clause execute (MIPS64_ROTRV(rs, rt, rd)) = {
  let x = rGPR(rt)[31 .. 0];
  let n = unsigned(rGPR(rs)[4 .. 0]);
  wGPR(rd) = sign_extend((x >> n) | (x << (32 - n)))
}

union clause ast = MIPS64_DROTR : (regno, regno, regno)
function clause decode (0b000000 @ 0b00001 @ rt : regno @ rd : regno @ sa : regno @ 0b111010) = Some(MIPS64_DROTR(rt, rd, sa))
function clause execute (MIPS64_DROTR(rt, rd, sa)) = {
  let x = rGPR(rt);
  let n = unsigned(sa);
  wGPR(rd) = (x >> n) | (x << (64 - n))
}

union clause ast = MIPS64_DROTR32 : (regno, regno, regno)
function clause decode (0b000000 @ 0b00001 @ rt : regno @ rd : regno @ sa : regno @ 0b111110) = Some(MIPS64_DROTR32(rt, rd, sa))
function clause execute (MIPS64_DROTR32(rt, rd, sa)) = {
  let x = rGPR(rt);
  let n = 32 + unsigned(sa);
  wGPR(rd) = (x >> n) | (x << (64 - n))
}

union clause ast = MIPS64_DROTRV : (regno, regno, regno)
function clause decode (0b000000 @ rs : regno @ rt : regno @ rd : regno @ 0b00001 @ 0b010110) = Some(MIPS64_DROTRV(rs, rt, rd))
function clause execute (MIPS64_DROTRV(rs, rt, rd)) = {
  let x = rGPR(rt);
  let n = unsigned(rGPR(rs)[5 .. 0]);
  wGPR(rd) = (x >> n) | (x << (64 - n))
}

val readD : regno -> bits(64)
val writeD : (regno, bits(64)) -> unit
function readD(n) = rFPR(n)
function writeD(n, v) = wFPR(n, v)
