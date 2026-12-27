$relift profile mips32r2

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
