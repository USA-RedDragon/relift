register FCR31 : bits(32)
val MIPS_FpTrap : regno -> unit
val checkFP : regno -> unit
function checkFP(rt) = {
  let v = FCR31;
  if (v[16 .. 12] & v[11 .. 7]) != 0b00000 then MIPS_FpTrap(rt)
}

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
  if op != 0b000110 then checkFP(0b00000);
  wFPR(fd, 0x00000000 @ v[31 .. 0])
}

val MIPS_FpCmp : (bits(4), bits(5), bits(64), bits(64), bits(3)) -> unit
val getFCC : bits(3) -> bit
function getFCC(cc) = {
  let flags = FCR31[31 .. 25] @ FCR31[23 .. 23];
  flags[unsigned(cc)]
}

union clause ast = MIPS_CFC1 : regno
function clause decode (0b010001 @ 0b00010 @ rt : regno @ 0b11111 @ 0b00000000000) = Some(MIPS_CFC1(rt))
function clause execute (MIPS_CFC1(rt)) = wGPR(rt) = sign_extend(FCR31)

union clause ast = MIPS_CTC1 : regno
function clause decode (0b010001 @ 0b00110 @ rt : regno @ 0b11111 @ 0b00000000000) = Some(MIPS_CTC1(rt))
function clause execute (MIPS_CTC1(rt)) = {
  FCR31 = rGPR(rt)[31 .. 0];
  checkFP(rt)
}

union clause ast = MIPS_BC1 : (bits(3), bit, bit, imm16)
function clause decode (0b010001 @ 0b01000 @ cc : bits(3) @ 0b00 @ imm : imm16) = Some(MIPS_BC1(cc, bitzero, bitzero, imm))
function clause decode (0b010001 @ 0b01000 @ cc : bits(3) @ 0b01 @ imm : imm16) = Some(MIPS_BC1(cc, bitone, bitzero, imm))
function clause decode (0b010001 @ 0b01000 @ cc : bits(3) @ 0b10 @ imm : imm16) = Some(MIPS_BC1(cc, bitzero, bitone, imm))
function clause decode (0b010001 @ 0b01000 @ cc : bits(3) @ 0b11 @ imm : imm16) = Some(MIPS_BC1(cc, bitone, bitone, imm))
function clause execute (MIPS_BC1(cc, tf, likely, imm)) = {
  if (InBranchDelay) then SignalException(ResI);
  if (getFCC(cc) == tf) then {
    let offset : bits(64) = (sign_extend(imm @ 0b00) + 4) in
    execute_branch(PC + offset)
  } else if likely == bitone then NextPC = PC + 8 else NextInBranchDelay = 0b1
}

union clause ast = MIPS_MOV_G : (bits(3), bit, regno, regno)
function clause decode (0b000000 @ rs : regno @ cc : bits(3) @ 0b00 @ rd : regno @ 0b00000 @ 0b000001) = Some(MIPS_MOV_G(cc, bitzero, rs, rd))
function clause decode (0b000000 @ rs : regno @ cc : bits(3) @ 0b01 @ rd : regno @ 0b00000 @ 0b000001) = Some(MIPS_MOV_G(cc, bitone, rs, rd))
function clause execute (MIPS_MOV_G(cc, tf, rs, rd)) = if getFCC(cc) == tf then wGPR(rd) = rGPR(rs)

union clause ast = MIPS_MOV_S : (bits(3), bit, regno, regno)
function clause decode (0b010001 @ 0b10000 @ cc : bits(3) @ 0b00 @ rs : regno @ rd : regno @ 0b010001) = Some(MIPS_MOV_S(cc, bitzero, rs, rd))
function clause decode (0b010001 @ 0b10000 @ cc : bits(3) @ 0b01 @ rs : regno @ rd : regno @ 0b010001) = Some(MIPS_MOV_S(cc, bitone, rs, rd))
function clause execute (MIPS_MOV_S(cc, tf, rs, rd)) = if getFCC(cc) == tf then wFPR(rd, 0x00000000 @ rFPR(rs)[31 .. 0])

union clause ast = MIPS_MOV_D : (bits(3), bit, regno, regno)
function clause decode (0b010001 @ 0b10001 @ cc : bits(3) @ 0b00 @ rs : regno @ rd : regno @ 0b010001) = Some(MIPS_MOV_D(cc, bitzero, rs, rd))
function clause decode (0b010001 @ 0b10001 @ cc : bits(3) @ 0b01 @ rs : regno @ rd : regno @ 0b010001) = Some(MIPS_MOV_D(cc, bitone, rs, rd))
function clause execute (MIPS_MOV_D(cc, tf, rs, rd)) = if getFCC(cc) == tf then writeD(rd, readD(rs))

union clause ast = MIPS_EXT_S : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b000100) = Some(MIPS_EXT_S(0b000100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001100) = Some(MIPS_EXT_S(0b001100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001101) = Some(MIPS_EXT_S(0b001101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001110) = Some(MIPS_EXT_S(0b001110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b001111) = Some(MIPS_EXT_S(0b001111, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b100001) = Some(MIPS_EXT_S(0b100001, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10000 @ 0b00000 @ fs : regno @ fd : regno @ 0b100100) = Some(MIPS_EXT_S(0b100100, 0b00000, fs, fd))
function clause execute (MIPS_EXT_S(op, ft, fs, fd)) = {
  let x = rFPR(fs);
  let v = if op == 0b000110 then x else MIPS_Fp(op, 0b10000, x, rFPR(ft));
  checkFP(0b00000);
  if (op == 0b100001) then writeD(fd, v) else wFPR(fd, 0x00000000 @ v[31 .. 0])
}

union clause ast = MIPS_CMP_S : (bits(4), regno, regno, bits(3))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110000) = Some(MIPS_CMP_S(0b0000, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110001) = Some(MIPS_CMP_S(0b0001, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110010) = Some(MIPS_CMP_S(0b0010, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110011) = Some(MIPS_CMP_S(0b0011, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110100) = Some(MIPS_CMP_S(0b0100, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110101) = Some(MIPS_CMP_S(0b0101, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110110) = Some(MIPS_CMP_S(0b0110, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110111) = Some(MIPS_CMP_S(0b0111, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111000) = Some(MIPS_CMP_S(0b1000, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111001) = Some(MIPS_CMP_S(0b1001, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111010) = Some(MIPS_CMP_S(0b1010, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111011) = Some(MIPS_CMP_S(0b1011, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111100) = Some(MIPS_CMP_S(0b1100, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111101) = Some(MIPS_CMP_S(0b1101, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111110) = Some(MIPS_CMP_S(0b1110, ft, fs, cc))
function clause decode (0b010001 @ 0b10000 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111111) = Some(MIPS_CMP_S(0b1111, ft, fs, cc))
function clause execute (MIPS_CMP_S(cond, ft, fs, cc)) = {
  MIPS_FpCmp(cond, 0b10000, rFPR(fs), rFPR(ft), cc);
  checkFP(0b00000)
}

union clause ast = MIPS_EXT_D : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ fd : regno @ 0b000000) = Some(MIPS_EXT_D(0b000000, ft, fs, fd))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ fd : regno @ 0b000001) = Some(MIPS_EXT_D(0b000001, ft, fs, fd))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ fd : regno @ 0b000010) = Some(MIPS_EXT_D(0b000010, ft, fs, fd))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ fd : regno @ 0b000011) = Some(MIPS_EXT_D(0b000011, ft, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b000100) = Some(MIPS_EXT_D(0b000100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b000101) = Some(MIPS_EXT_D(0b000101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b000110) = Some(MIPS_EXT_D(0b000110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b000111) = Some(MIPS_EXT_D(0b000111, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b001100) = Some(MIPS_EXT_D(0b001100, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b001101) = Some(MIPS_EXT_D(0b001101, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b001110) = Some(MIPS_EXT_D(0b001110, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b001111) = Some(MIPS_EXT_D(0b001111, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b100000) = Some(MIPS_EXT_D(0b100000, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10001 @ 0b00000 @ fs : regno @ fd : regno @ 0b100100) = Some(MIPS_EXT_D(0b100100, 0b00000, fs, fd))
function clause execute (MIPS_EXT_D(op, ft, fs, fd)) = {
  let x = readD(fs);
  let v = if op == 0b000110 then x else MIPS_Fp(op, 0b10001, x, readD(ft));
  if op != 0b000110 then checkFP(0b00000);
  if (op[5 .. 3] == 0b000) then writeD(fd, v) else wFPR(fd, 0x00000000 @ v[31 .. 0])
}

union clause ast = MIPS_CMP_D : (bits(4), regno, regno, bits(3))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110000) = Some(MIPS_CMP_D(0b0000, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110001) = Some(MIPS_CMP_D(0b0001, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110010) = Some(MIPS_CMP_D(0b0010, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110011) = Some(MIPS_CMP_D(0b0011, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110100) = Some(MIPS_CMP_D(0b0100, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110101) = Some(MIPS_CMP_D(0b0101, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110110) = Some(MIPS_CMP_D(0b0110, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b110111) = Some(MIPS_CMP_D(0b0111, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111000) = Some(MIPS_CMP_D(0b1000, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111001) = Some(MIPS_CMP_D(0b1001, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111010) = Some(MIPS_CMP_D(0b1010, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111011) = Some(MIPS_CMP_D(0b1011, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111100) = Some(MIPS_CMP_D(0b1100, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111101) = Some(MIPS_CMP_D(0b1101, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111110) = Some(MIPS_CMP_D(0b1110, ft, fs, cc))
function clause decode (0b010001 @ 0b10001 @ ft : regno @ fs : regno @ cc : bits(3) @ 0b00 @ 0b111111) = Some(MIPS_CMP_D(0b1111, ft, fs, cc))
function clause execute (MIPS_CMP_D(cond, ft, fs, cc)) = {
  MIPS_FpCmp(cond, 0b10001, readD(fs), readD(ft), cc);
  checkFP(0b00000)
}

union clause ast = MIPS_EXT_W : (bits(6), regno, regno, regno)
function clause decode (0b010001 @ 0b10100 @ 0b00000 @ fs : regno @ fd : regno @ 0b100000) = Some(MIPS_EXT_W(0b100000, 0b00000, fs, fd))
function clause decode (0b010001 @ 0b10100 @ 0b00000 @ fs : regno @ fd : regno @ 0b100001) = Some(MIPS_EXT_W(0b100001, 0b00000, fs, fd))
function clause execute (MIPS_EXT_W(op, ft, fs, fd)) = {
  let x = rFPR(fs);
  let v = if op == 0b000110 then x else MIPS_Fp(op, 0b10100, x, rFPR(ft));
  checkFP(0b00000);
  if (op == 0b100001) then writeD(fd, v) else wFPR(fd, 0x00000000 @ v[31 .. 0])
}
