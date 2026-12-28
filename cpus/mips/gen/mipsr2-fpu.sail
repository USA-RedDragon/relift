val rFPR : bits(5) -> bits(64)
val wFPR : (bits(5), bits(64)) -> unit
val MIPS_Fp : (bits(6), bits(5), bits(64), bits(64)) -> bits(64)

union clause ast = MFC1 : (regno, regno)
function clause decode (0b010001 @ 0b00000 @ rt : regno @ fs : regno @ 0b00000000000) = Some(MFC1(rt, fs))
function clause execute (MFC1(rt, fs)) = wGPR(rt) = sign_extend(rFPR(fs)[31 .. 0])

union clause ast = MTC1 : (regno, regno)
function clause decode (0b010001 @ 0b00100 @ rt : regno @ fs : regno @ 0b00000000000) = Some(MTC1(rt, fs))
function clause execute (MTC1(rt, fs)) = wFPR(fs, 0x00000000 @ rGPR(rt)[31 .. 0])

union clause ast = MIPS_FP_S : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000000) = Some(MIPS_FP_S(0b000000, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000001) = Some(MIPS_FP_S(0b000001, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000010) = Some(MIPS_FP_S(0b000010, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ fd : regno @ 0b000011) = Some(MIPS_FP_S(0b000011, ft, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000101) = Some(MIPS_FP_S(0b000101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000110) = Some(MIPS_FP_S(0b000110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000111) = Some(MIPS_FP_S(0b000111, 0b00000, fs, fd))
function clause execute (MIPS_FP_S(op, ft, fs, fd)) = {
  let x = rFPR(fs);
  let v = if op == 0b000110 then x else MIPS_Fp(op, 0b10000, x, rFPR(ft));
  wFPR(fd, 0x00000000 @ v[31 .. 0])
}
