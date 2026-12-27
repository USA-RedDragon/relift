register PS0 : bits(2)
register PS1 : bits(2)
register STEPI : bits(7)
register STEPJ : bits(7)
register PAGE : bits(8)
register MODI : bits(9)
register MODJ : bits(9)
register PCMHI : bits(2)
register IE : bits(1)

register EXT0 : bits(16)
register EXT1 : bits(16)
register EXT2 : bits(16)
register EXT3 : bits(16)
register SV : bits(16)
register PRPAGE : bits(16)
register VTR0 : bits(16)
register VTR1 : bits(16)
register P0 : bits(32)
register P1 : bits(32)
register PE0 : bits(1)
register PE1 : bits(1)

register R6 : bits(16)
register REPC : bits(16)
register STEPI0 : bits(16)
register STEPJ0 : bits(16)

register R7 : bits(16)
register SP : bits(16)
val DataRead : bits(16) -> bits(16)
val DataWrite : (bits(16), bits(16)) -> unit
val Offset : (bits(16), bits(16)) -> bits(16)
val Paged : (bits(8), bits(8)) -> bits(16)
register FLAGS : bits(16)
val Branch : (bits(18), bits(1), bits(4), bits(96), bits(96), bits(16)) -> unit
val branch : (bits(18), bits(1), bits(4)) -> unit
function branch(address, relative, cc) = Branch(address, relative, cc, 0x004 @ 0x003 @ 0x002 @ 0x002 @ 0x003 @ 0x001 @ 0x001 @ 0x000,
    0x400 @ 0x200 @ 0x200 @ 0x100 @ 0x0c0 @ 0x020 @ 0x010 @ 0x008, 0x309d)

val AlmPage : (bits(4), bits(8), bits(1)) -> unit
val AlmStep : (bits(4), bits(3), bits(2), bits(1)) -> unit
val AlmReg : (bits(4), bits(5), bits(1)) -> unit
val AlmR6 : (bits(4), bits(1)) -> unit
val AluAbs : (bits(3), bits(16), bits(1)) -> unit
val AluOffset : (bits(3), bits(16), bits(1)) -> unit
val AluImmediate : (bits(3), bits(16), bits(1)) -> unit
val AluByte : (bits(3), bits(8), bits(1)) -> unit
val OrAcc : (bits(2), bits(2), bits(1)) -> unit
val AlbPage : (bits(3), bits(16), bits(8)) -> unit
val AlbStep : (bits(3), bits(16), bits(3), bits(2)) -> unit
val AlbReg : (bits(3), bits(16), bits(5)) -> unit
val AlbR6 : (bits(3), bits(16)) -> unit
val AlbStatus : (bits(3), bits(16), bits(3)) -> unit
val AccSum : (bits(1), bits(2), bits(2)) -> unit
val ProductSum : (bits(1), bits(1), bits(2)) -> unit

val App : (bits(2), bits(12)) -> unit
val PairSum : (bits(1), bits(1), bits(1), bits(2), bits(4)) -> unit
val PairSv : (bits(1), bits(1), bits(2), bits(4)) -> unit
val MulLoad : (bits(3), bits(3), bits(2), bits(16), bits(1)) -> unit
val MulRn : (bits(3), bits(3), bits(2), bits(1)) -> unit
val MulReg : (bits(3), bits(5), bits(1)) -> unit
val MulPair : (bits(3), bits(1), bits(2), bits(2), bits(2), bits(1)) -> unit
val MulR6 : (bits(3), bits(1)) -> unit
val MulPage : (bits(2), bits(8), bits(1)) -> unit
val MulByte : bits(8) -> unit
val MsuPair : (bits(1), bits(2), bits(2), bits(2), bits(1)) -> unit
val MsuLoad : (bits(3), bits(2), bits(16), bits(1)) -> unit
val Msusu : (bits(2), bits(2), bits(1)) -> unit
val MacSwap : bits(1) -> unit
val MacOne : (bits(1), bits(1), bits(1), bits(1)) -> unit
val Pacr : bits(1) -> unit
val Square : (bits(2), bits(2)) -> unit
val SquareMem : (bits(2), bits(2), bits(2)) -> unit
val SquareMix : (bits(2), bits(2)) -> unit
val LoadApp : (bits(2), bits(2), bits(2), bits(12)) -> unit
val Mma : (bits(2), bits(12)) -> unit
val MmaPair : (bits(2), bits(2), bits(2), bits(2), bits(12)) -> unit
val MmaAr : (bits(2), bits(2), bits(2), bits(12), bits(4)) -> unit
val MmaStore : (bits(1), bits(1), bits(2), bits(2), bits(2), bits(12)) -> unit
val MmaCounter : (bits(2), bits(2), bits(2), bits(12)) -> unit
val AddHigh : (bits(2), bits(2), bits(1), bits(1)) -> unit

val VtrMove : (bits(1), bits(4)) -> unit
val MinMax : (bits(1), bits(2), bits(4)) -> unit
val DivStep : (bits(8), bits(1)) -> unit
val Compare : (bits(2), bits(2)) -> unit
val CompareProd : bits(1) -> unit
val VtrCounter : (bits(1), bits(1)) -> unit
val VtrSelect : (bits(1), bits(1), bits(1)) -> unit
val VtrStore : (bits(1), bits(1), bits(1), bits(1), bits(4)) -> unit
val VtrPair : (bits(1), bits(1), bits(1), bits(1), bits(1), bits(4)) -> unit
val SearchA : (bits(1), bits(1)) -> unit
val SearchAb : (bits(1), bits(1), bits(1)) -> unit
val SearchMem : (bits(1), bits(1), bits(1), bits(1)) -> unit

val Norm : (bits(1), bits(3), bits(2)) -> unit
val Swap : bits(4) -> unit
val Modify : (bits(4), bits(2), bits(4)) -> unit
val ClearPair : (bits(2), bits(2), bits(1)) -> unit
val Reverse : (bits(3), bits(4)) -> unit
val ShiftCond : (bits(2), bits(2), bits(4)) -> unit
val ShiftImm : (bits(2), bits(2), bits(6)) -> unit
val TestIndex : (bits(2), bits(2), bits(2)) -> unit
val TestPage : (bits(8), bits(4)) -> unit
val TestStep : (bits(3), bits(2), bits(4)) -> unit
val TestReg : (bits(6), bits(4)) -> unit
val TestStatus : (bits(3), bits(16)) -> unit
val AndAcc : (bits(2), bits(2), bits(1)) -> unit
val ExpReg : (bits(6), bits(2)) -> unit
val ExpStep : (bits(3), bits(2), bits(2)) -> unit
val Adjust : (bits(3), bits(3), bits(1)) -> unit
val AdjustPair : (bits(2), bits(2), bits(2), bits(2)) -> unit

val MovAcc : (bits(2), bits(2)) -> unit
val FromLow : (bits(2), bits(4)) -> unit
val ToPage : (bits(3), bits(8), bits(1)) -> unit
val StoreLow : (bits(1), bits(16), bits(1)) -> unit
val LoadAx : (bits(16), bits(1), bits(1)) -> unit
val LoadPage : (bits(8), bits(3), bits(4)) -> unit
val FromSpecial : (bits(2), bits(4)) -> unit
val LoadImmediate : (bits(16), bits(5), bits(4)) -> unit
val StepMove : (bits(3), bits(2), bits(5), bits(4)) -> unit
val SpecialBus : (bits(5), bits(4)) -> unit
val RegToB : (bits(5), bits(1)) -> unit
val RegCopy : (bits(5), bits(5)) -> unit
val FixedCopy : bits(4) -> unit
val LowStatus : (bits(2), bits(3), bits(2)) -> unit
val StatusMemory : (bits(1), bits(1), bits(3), bits(4)) -> unit
val StatusOffset : (bits(4), bits(16), bits(1)) -> unit
val MoveProduct : (bits(2), bits(1)) -> unit
val WideMove : (bits(2), bits(2), bits(2), bits(4)) -> unit
val MoveShift : (bits(8), bits(2), bits(5), bits(4)) -> unit
val HighY : (bits(1), bits(2), bits(2)) -> unit
val PairMove : (bits(2), bits(1), bits(1), bits(1), bits(2)) -> unit
val HighPair : (bits(2), bits(2), bits(1), bits(1)) -> unit
val Exchange : (bits(1), bits(2), bits(2), bits(2), bits(2)) -> unit
val Rounded : (bits(5), bits(2), bits(4)) -> unit
val Limit : (bits(1), bits(1)) -> unit

val PushImm : bits(16) -> unit
val StackBus : (bits(5), bits(1)) -> unit
val StackExt : (bits(2), bits(1)) -> unit
val StackStatus : (bits(4), bits(1)) -> unit
val StackProduct : (bits(1), bits(1)) -> unit
val StackSpecial : (bits(4), bits(1)) -> unit
val StackAcc : (bits(2), bits(1)) -> unit
val ProgramStore : (bits(2), bits(2), bits(1), bits(2)) -> unit
val ProgramLoad : (bits(1), bits(5), bits(1)) -> unit
val ProgramCopy : (bits(3), bits(2), bits(2), bits(2)) -> unit
val ProgramJump : (bits(2), bits(1)) -> unit

val Bank : bits(6) -> unit
val BankAddress : (bits(2), bits(2), bits(2)) -> unit
val CallDirect : (bits(18), bits(1), bits(4)) -> unit
val CallAcc : (bits(1), bits(1)) -> unit
val Context : bits(1) -> unit
val ReturnPc : (bits(4), bits(2), bits(8)) -> unit

val BlockRepeat : (bits(2), bits(8), bits(18)) -> unit
val RepeatOne : (bits(2), bits(8)) -> unit
val RepeatFrame : (bits(1), bits(3)) -> unit
val LeaveLoop : bits(1) -> unit

val execute : instruction -> unit
scattered function execute
function clause execute(T000_nop()) = ()
function clause execute(T120_load_ps(x)) = PS0 = x
function clause execute(T121_load_stepi(x)) = STEPI = x
function clause execute(T122_load_stepj(x)) = STEPJ = x
function clause execute(T123_load_page(x)) = PAGE = x
function clause execute(T124_load_modi(x)) = MODI = x
function clause execute(T125_load_modj(x)) = MODJ = x
function clause execute(T126_load_movpd(x, _)) = PCMHI = x
function clause execute(T127_load_ps01(x)) = { PS0 = x[1..0]; PS1 = x[3..2] }
function clause execute(T166_dint()) = IE = 0b0
function clause execute(T167_eint()) = IE = 0b1
function clause execute(T207_mov_ext0(x)) = EXT0 = sign_extend(x, 16)
function clause execute(T208_mov_ext1(x)) = EXT1 = sign_extend(x, 16)
function clause execute(T209_mov_ext2(x)) = EXT2 = sign_extend(x, 16)
function clause execute(T210_mov_ext3(x)) = EXT3 = sign_extend(x, 16)
function clause execute(T212_mov_sv(x)) = SV = sign_extend(x, 16)
function clause execute(T237_mov_prpage(x)) = PRPAGE = zero_extend(x, 16)
function clause execute(T307_vtrclr0()) = VTR0 = 0x0000
function clause execute(T308_vtrclr1()) = VTR1 = 0x0000
function clause execute(T309_vtrclr()) = { VTR0 = 0x0000; VTR1 = 0x0000 }
function clause execute(T314_clrp0()) = { P0 = 0x00000000; PE0 = 0b0 }
function clause execute(T315_clrp1()) = { P1 = 0x00000000; PE1 = 0b0 }
function clause execute(T316_clrp()) = { P0 = 0x00000000; PE0 = 0b0; P1 = 0x00000000; PE1 = 0b0 }
function clause execute(T232_mov_r6(x)) = R6 = x
function clause execute(T233_mov_repc(x)) = REPC = x
function clause execute(T234_mov_stepi0(x)) = STEPI0 = x
function clause execute(T235_mov_stepj0(x)) = STEPJ0 = x
function clause execute(T104_br(low, high, cc)) = branch(high @ low, 0b0, cc)
function clause execute(T105_brr(off, cc)) = branch(sign_extend(off, 18), 0b1, cc)
function clause execute(T200_mov_sv(x)) = SV = DataRead(Paged(PAGE, x))
function clause execute(T227_mov_sv_to(x)) = DataWrite(Paged(PAGE, x), SV)
function clause execute(T261_mov_repc_to(x, _, _, _)) = DataWrite(Offset(R7, x), REPC)
function clause execute(T263_mov_repc(x, _, _, _)) = REPC = DataRead(Offset(R7, x))
function clause execute(T283_mov_memsp_r6(_, _, _)) = R6 = DataRead(SP)
function clause execute(T004_alm(op, a, d)) = AlmPage(op, a, d)
function clause execute(T005_alm(op, r, s, d)) = AlmStep(op, r, s, d)
function clause execute(T006_alm(op, r, d)) = AlmReg(op, r, d)
function clause execute(T007_alm_r6(d)) = AlmR6(0x0, d)
function clause execute(T008_alm_r6(d)) = AlmR6(0x1, d)
function clause execute(T009_alm_r6(d)) = AlmR6(0x2, d)
function clause execute(T010_alm_r6(d)) = AlmR6(0x3, d)
function clause execute(T011_alm_r6(d)) = AlmR6(0x4, d)
function clause execute(T012_alm_r6(d)) = AlmR6(0x5, d)
function clause execute(T013_alm_r6(d)) = AlmR6(0x6, d)
function clause execute(T014_alm_r6(d)) = AlmR6(0x7, d)
function clause execute(T015_alm_r6(d)) = AlmR6(0x8, d)
function clause execute(T016_alm_r6(d)) = AlmR6(0x9, d)
function clause execute(T017_alm_r6(d)) = AlmR6(0xa, d)
function clause execute(T018_alm_r6(d)) = AlmR6(0xb, d)
function clause execute(T019_alm_r6(d)) = AlmR6(0xc, d)
function clause execute(T020_alm_r6()) = AlmR6(0xd, 0b0)
function clause execute(T021_alm_r6(d, _)) = AlmR6(0xe, d)
function clause execute(T022_alm_r6(d)) = AlmR6(0xf, d)
function clause execute(T023_alu(op, a, d)) = AluAbs(op, a, d)
function clause execute(T024_alu(op, a, d)) = AluOffset(op, a, d)
function clause execute(T025_alu(op, a, d)) = AluImmediate(op, a, d)
function clause execute(T026_alu(op, a, d)) = AluByte(op, a, d)
function clause execute(T027_alu(op, a, d)) = AluOffset(op, sign_extend(a, 16), d)
function clause execute(T028_or_(a, b, d)) = OrAcc(a, 0b1 @ b, d)
function clause execute(T029_or_(a, b, d)) = OrAcc(0b1 @ a, 0b0 @ b, d)
function clause execute(T030_or_(a, b, d)) = OrAcc(0b0 @ a, 0b0 @ b, d)
function clause execute(T031_alb(op, x, a)) = AlbPage(op, x, a)
function clause execute(T032_alb(op, x, r, s)) = AlbStep(op, x, r, s)
function clause execute(T033_alb(op, x, r)) = AlbReg(op, x, r)
function clause execute(T034_alb_r6(op, x)) = AlbR6(op, x)
function clause execute(T035_alb(x, r)) = AlbStatus(0b000, x, r)
function clause execute(T036_alb(x, r)) = AlbStatus(0b001, x, r)
function clause execute(T037_alb(x, r)) = AlbStatus(0b010, x, r)
function clause execute(T038_alb(x, r)) = AlbStatus(0b100, x, r)
function clause execute(T039_alb(x, r)) = AlbStatus(0b101, x, r)
function clause execute(T040_add(a, d)) = AccSum(0b0, a, 0b0 @ d)
function clause execute(T041_add(a, d)) = AccSum(0b0, 0b0 @ a, 0b1 @ d)
function clause execute(T042_add_p1(d)) = ProductSum(0b0, 0b1, 0b1 @ d)
function clause execute(T043_add(a, d)) = ProductSum(0b0, a, 0b0 @ d)
function clause execute(T044_sub(a, d)) = AccSum(0b1, a, 0b0 @ d)
function clause execute(T045_sub(a, d)) = AccSum(0b1, 0b0 @ a, 0b1 @ d)
function clause execute(T046_sub_p1(d)) = ProductSum(0b1, 0b1, 0b1 @ d)
function clause execute(T047_sub(a, d)) = ProductSum(0b1, a, 0b0 @ d)
function clause execute(T048_app(a)) = App(a, 0x000)
function clause execute(T049_app(a)) = App(a, 0x020)
function clause execute(T050_app(a)) = App(a, 0x001)
function clause execute(T051_app(a)) = App(a, 0x021)
function clause execute(T052_app(a)) = App(a, 0x029)
function clause execute(T053_app(a)) = App(a, 0x010)
function clause execute(T054_app(a)) = App(a, 0x030)
function clause execute(T055_app(a)) = App(a, 0x015)
function clause execute(T056_app(a)) = App(a, 0x035)
function clause execute(T057_app(a)) = App(a, 0x03d)
function clause execute(T058_app(a)) = App(a, 0x011)
function clause execute(T059_app(a)) = App(a, 0x005)
function clause execute(T060_app(a)) = App(a, 0x031)
function clause execute(T061_app(a)) = App(a, 0x025)
function clause execute(T062_add_add(a, b, c, d)) = PairSum(a, b, c, d, 0x0)
function clause execute(T063_add_sub(a, b, c, d)) = PairSum(a, b, c, d, 0x1)
function clause execute(T064_sub_add(a, b, c, d)) = PairSum(a, b, c, d, 0x2)
function clause execute(T065_sub_sub(a, b, c, d)) = PairSum(a, b, c, d, 0x3)
function clause execute(T066_add_sub_sv(a, b, c)) = PairSv(a, b, c, 0x4)
function clause execute(T067_sub_add_sv(a, b, c)) = PairSv(a, b, c, 0x5)
function clause execute(T068_sub_add_i_mov_j_sv(a, b, c, d)) = PairSum(a, b, c, d, 0x6)
function clause execute(T069_sub_add_j_mov_i_sv(a, b, c, d)) = PairSum(a, b, c, d, 0x7)
function clause execute(T070_add_sub_i_mov_j(a, b, c, d)) = PairSum(a, b, c, d, 0x8)
function clause execute(T071_add_sub_j_mov_i(a, b, c, d)) = PairSum(a, b, c, d, 0x9)
function clause execute(T072_mul(a, b, c, d, e)) = MulLoad(a, b, c, d, e)
function clause execute(T073_mul_y0(a, b, c, d)) = MulRn(a, b, c, d)
function clause execute(T074_mul_y0(a, b, c)) = MulReg(a, b, c)
function clause execute(T075_mul(a, b, c, d, e, f)) = MulPair(a, b, c, d, e, f)
function clause execute(T076_mul_y0_r6(a, b)) = MulR6(a, b)
function clause execute(T077_mul_y0(a, b, c)) = MulPage(a, b, c)
function clause execute(T078_mpyi(a)) = MulByte(a)
function clause execute(T079_msu(a, b, c, d, e)) = MsuPair(a, b, c, d, e)
function clause execute(T080_msu(a, b, c, d)) = MsuLoad(a, b, c, d)
function clause execute(T081_msusu(a, b, c)) = Msusu(a, b, c)
function clause execute(T082_mac_x1to0(a, _)) = MacSwap(a)
function clause execute(T083_mac1(a, b, c, d)) = MacOne(a, b, c, d)
function clause execute(T086_pacr1(a)) = Pacr(a)
function clause execute(T326_sqr_sqr_add3(a, b)) = Square(a, b)
function clause execute(T327_sqr_sqr_add3(a, b, c)) = SquareMem(a, b, c)
function clause execute(T328_sqr_mpysu_add3a(a, b)) = SquareMix(a, b)
function clause execute(T350_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b0 @ b, 0b0 @ c, 0x006)
function clause execute(T351_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b1 @ b, 0b0 @ c, 0x006)
function clause execute(T352_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b0 @ b, 0b0 @ c, 0x007)
function clause execute(T353_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b1 @ b, 0b0 @ c, 0x007)
function clause execute(T354_mov_sv_app(a, b)) = LoadApp(0b0 @ a, 0b0 @ b, 0b00, 0x016)
function clause execute(T355_mov_sv_app(a, b)) = LoadApp(0b0 @ a, 0b0 @ b, 0b01, 0x016)
function clause execute(T356_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b1 @ b, 0b0 @ c, 0x016)
function clause execute(T357_mov_sv_app(a, b)) = LoadApp(0b0 @ a, 0b0 @ b, 0b00, 0x017)
function clause execute(T358_mov_sv_app(a, b)) = LoadApp(0b0 @ a, 0b0 @ b, 0b01, 0x017)
function clause execute(T359_mov_sv_app(a, b, c)) = LoadApp(0b0 @ a, 0b1 @ b, 0b0 @ c, 0x017)
function clause execute(T363_mma(a)) = Mma(0b1 @ a, 0x3d0)
function clause execute(T364_mma(a)) = Mma(0b0 @ a, 0x3d0)
function clause execute(T365_mma(a)) = Mma(a, 0x3c0)
function clause execute(T366_mma(a)) = Mma(a, 0x3c1)
function clause execute(T367_mma(a)) = Mma(a, 0x3e1)
function clause execute(T368_mma(a)) = Mma(a, 0x3d5)
function clause execute(T369_mma(a)) = Mma(a, 0x3f5)
function clause execute(T370_mma(a)) = Mma(a, 0x3e9)
function clause execute(T371_mma(a)) = Mma(a, 0x3d1)
function clause execute(T372_mma(a)) = Mma(0b1 @ a, 0x1d0)
function clause execute(T373_mma(a)) = Mma(0b0 @ a, 0x1d0)
function clause execute(T374_mma(a)) = Mma(a, 0x1c0)
function clause execute(T375_mma(a)) = Mma(a, 0x1c1)
function clause execute(T376_mma(a)) = Mma(a, 0x1e1)
function clause execute(T377_mma(a)) = Mma(a, 0x1d5)
function clause execute(T378_mma(a)) = Mma(a, 0x1f5)
function clause execute(T379_mma(a)) = Mma(a, 0x1e9)
function clause execute(T380_mma(a)) = Mma(a, 0x1d1)
function clause execute(T381_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2b5)
function clause execute(T382_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1b5)
function clause execute(T383_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2bd)
function clause execute(T384_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1bd)
function clause execute(T385_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2a1)
function clause execute(T386_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1a1)
function clause execute(T387_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2a9)
function clause execute(T388_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1a9)
function clause execute(T389_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2d5)
function clause execute(T390_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1d5)
function clause execute(T391_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2f5)
function clause execute(T392_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1f5)
function clause execute(T393_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2c1)
function clause execute(T394_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1c1)
function clause execute(T395_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x2e1)
function clause execute(T396_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x1e1)
function clause execute(T397_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x9e1)
function clause execute(T398_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x5e1)
function clause execute(T399_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0xde1)
function clause execute(T400_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0xbc1)
function clause execute(T401_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x7c1)
function clause execute(T402_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0xfc1)
function clause execute(T403_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0xbe1)
function clause execute(T404_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x7e1)
function clause execute(T405_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0xfe1)
function clause execute(T406_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3d1)
function clause execute(T407_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3f1)
function clause execute(T408_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3c0)
function clause execute(T409_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3e0)
function clause execute(T410_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3e1)
function clause execute(T411_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3f5)
function clause execute(T412_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3d0)
function clause execute(T413_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, d, 0x3f0)
function clause execute(T414_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x3c2)
function clause execute(T415_mma(a, b, c, d)) = MmaPair(0b0 @ a, 0b0 @ b, 0b0 @ c, 0b1 @ d, 0x3c3)
function clause execute(T416_mma(a, b, c, d)) = MmaPair(a, b, c, d, 0x3c1)
function clause execute(T417_mma(a, b, c, d)) = MmaPair(a, b, c, d, 0x3d5)
function clause execute(T418_mma_mx_xy(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3d5, 0x0)
function clause execute(T419_mma_mx_xy(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3c1, 0x0)
function clause execute(T420_mma_xy_mx(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3d5, 0x1)
function clause execute(T421_mma_xy_mx(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3c1, 0x1)
function clause execute(T422_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x1d5, 0x2)
function clause execute(T423_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x1f5, 0x2)
function clause execute(T424_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x1c1, 0x2)
function clause execute(T425_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x1e1, 0x2)
function clause execute(T426_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3d5, 0x2)
function clause execute(T427_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x2d5, 0x2)
function clause execute(T428_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3f5, 0x2)
function clause execute(T429_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x2f5, 0x2)
function clause execute(T430_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3c1, 0x2)
function clause execute(T431_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x2c1, 0x2)
function clause execute(T432_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x3e1, 0x2)
function clause execute(T433_mma_my_my(a, b, c)) = MmaAr(0b0 @ a, 0b0 @ b, 0b1 @ c, 0x2e1, 0x2)
function clause execute(T434_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, e, 0x3c1)
function clause execute(T435_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, e, 0x3d1)
function clause execute(T436_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, 0b1 @ e, 0x3d2)
function clause execute(T437_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, 0b1 @ e, 0x3d3)
function clause execute(T438_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, 0b1 @ e, 0x3c2)
function clause execute(T439_mma_mov(a, b, c, d, e)) = MmaStore(a, b, 0b0 @ c, 0b0 @ d, 0b1 @ e, 0x3c3)
function clause execute(T440_mma_mov(a, b, c)) = MmaCounter(a, 0b0 @ b, 0b1 @ c, 0x3d2)
function clause execute(T441_mma_mov(a, b, c)) = MmaCounter(a, 0b0 @ b, 0b1 @ c, 0x3d3)
function clause execute(T442_addhp(a, b, c, d)) = AddHigh(a, b, c, d)
function clause execute(T310_vtrmov0(a)) = VtrMove(a, 0x0)
function clause execute(T311_vtrmov1(a)) = VtrMove(a, 0x1)
function clause execute(T312_vtrmov(a)) = VtrMove(a, 0x2)
function clause execute(T313_vtrshr()) = VtrMove(0b0, 0x3)
function clause execute(T317_max_ge(a, b)) = MinMax(a, b, 0x0)
function clause execute(T318_max_gt(a, b)) = MinMax(a, b, 0x1)
function clause execute(T319_min_le(a, b)) = MinMax(a, b, 0x2)
function clause execute(T320_min_lt(a, b)) = MinMax(a, b, 0x3)
function clause execute(T321_max_ge_r0(a, b)) = MinMax(a, b, 0x4)
function clause execute(T322_max_gt_r0(a, b)) = MinMax(a, b, 0x5)
function clause execute(T323_min_le_r0(a, b)) = MinMax(a, b, 0x6)
function clause execute(T324_min_lt_r0(a, b)) = MinMax(a, b, 0x7)
function clause execute(T325_divs(a, b)) = DivStep(a, b)
function clause execute(T329_cmp(a, b)) = Compare(0b1 @ a, 0b0 @ b)
function clause execute(T330_cmp_b0_b1()) = Compare(0b00, 0b01)
function clause execute(T331_cmp_b1_b0()) = Compare(0b01, 0b00)
function clause execute(T332_cmp(a, b)) = Compare(0b0 @ a, 0b1 @ b)
function clause execute(T333_cmp_p1_to(a)) = CompareProd(a)
function clause execute(T334_max2_vtr(a)) = VtrCounter(a, 0b0)
function clause execute(T335_min2_vtr(a)) = VtrCounter(a, 0b1)
function clause execute(T336_max2_vtr(a, b)) = VtrSelect(a, b, 0b0)
function clause execute(T337_min2_vtr(a, b)) = VtrSelect(a, b, 0b1)
function clause execute(T338_max2_vtr_movl(a, b, c, d)) = VtrStore(a, b, c, d, 0x0)
function clause execute(T339_max2_vtr_movh(a, b, c, d)) = VtrStore(a, b, c, d, 0x1)
function clause execute(T340_max2_vtr_movl(a, b, c, d)) = VtrStore(a, b, c, d, 0x2)
function clause execute(T341_max2_vtr_movh(a, b, c, d)) = VtrStore(a, b, c, d, 0x3)
function clause execute(T342_min2_vtr_movl(a, b, c, d)) = VtrStore(a, b, c, d, 0x4)
function clause execute(T343_min2_vtr_movh(a, b, c, d)) = VtrStore(a, b, c, d, 0x5)
function clause execute(T344_min2_vtr_movl(a, b, c, d)) = VtrStore(a, b, c, d, 0x6)
function clause execute(T345_min2_vtr_movh(a, b, c, d)) = VtrStore(a, b, c, d, 0x7)
function clause execute(T346_max2_vtr_movij(a, b, c, d, e)) = VtrPair(a, b, c, d, e, 0x0)
function clause execute(T347_max2_vtr_movji(a, b, c, d, e)) = VtrPair(a, b, c, d, e, 0x1)
function clause execute(T348_min2_vtr_movij(a, b, c, d, e)) = VtrPair(a, b, c, d, e, 0x2)
function clause execute(T349_min2_vtr_movji(a, b, c, d, e)) = VtrPair(a, b, c, d, e, 0x3)
function clause execute(T360_cbs(a, b)) = SearchA(a, b)
function clause execute(T361_cbs(a, b, c)) = SearchAb(a, b, c)
function clause execute(T362_cbs(a, b, c, d)) = SearchMem(a, b, c, d)
function clause execute(T001_norm(a, b, c)) = Norm(a, b, c)
function clause execute(T002_swap(a)) = Swap(a)
function clause execute(T084_moda4(a, b, c)) = Modify(a, 0b1 @ b, c)
function clause execute(T085_moda3(a, b, c)) = Modify(0b0 @ a, 0b0 @ b, c)
function clause execute(T087_clr(a, b)) = ClearPair(a, b, 0b0)
function clause execute(T088_clrr(a, b)) = ClearPair(a, b, 0b1)
function clause execute(T101_bitrev(a)) = Reverse(a, 0x0)
function clause execute(T102_bitrev_dbrv(a)) = Reverse(a, 0x1)
function clause execute(T103_bitrev_ebrv(a)) = Reverse(a, 0x2)
function clause execute(T156_shfc(a, b, c)) = ShiftCond(a, b, c)
function clause execute(T157_shfi(a, b, c)) = ShiftImm(a, b, c)
function clause execute(T158_tst4b(a, b)) = TestIndex(a, b, 0b00)
function clause execute(T159_tst4b(a, b, c)) = TestIndex(a, b, 0b1 @ c)
function clause execute(T160_tstb(a, b)) = TestPage(a, b)
function clause execute(T161_tstb(a, b, c)) = TestStep(a, b, c)
function clause execute(T162_tstb(a, b)) = TestReg(0b0 @ a, b)
function clause execute(T163_tstb_r6(a)) = TestReg(0b101000, a)
function clause execute(T164_tstb(a, b)) = TestStatus(a, b)
function clause execute(T165_and_(a, b, c)) = AndAcc(a, b, c)
function clause execute(T168_exp(a)) = ExpReg(0b10001 @ a, 0b00)
function clause execute(T169_exp(a, b)) = ExpReg(0b10001 @ a, 0b1 @ b)
function clause execute(T170_exp(a, b)) = ExpStep(a, b, 0b00)
function clause execute(T171_exp(a, b, c)) = ExpStep(a, b, 0b1 @ c)
function clause execute(T172_exp(a)) = ExpReg(0b0 @ a, 0b00)
function clause execute(T173_exp(a, b)) = ExpReg(0b0 @ a, 0b1 @ b)
function clause execute(T174_exp_r6()) = ExpReg(0b100000, 0b00)
function clause execute(T175_exp_r6(a)) = ExpReg(0b100000, 0b1 @ a)
function clause execute(T176_modr(a, b)) = Adjust(a, 0b0 @ b, 0b0)
function clause execute(T177_modr_dmod(a, b)) = Adjust(a, 0b0 @ b, 0b1)
function clause execute(T178_modr_i2(a)) = Adjust(a, 0b100, 0b0)
function clause execute(T179_modr_i2_dmod(a)) = Adjust(a, 0b100, 0b1)
function clause execute(T180_modr_d2(a)) = Adjust(a, 0b101, 0b0)
function clause execute(T181_modr_d2_dmod(a)) = Adjust(a, 0b101, 0b1)
function clause execute(T182_modr_eemod(a, b, c)) = AdjustPair(a, b, c, 0b00)
function clause execute(T183_modr_edmod(a, b, c)) = AdjustPair(a, b, c, 0b01)
function clause execute(T184_modr_demod(a, b, c)) = AdjustPair(a, b, c, 0b10)
function clause execute(T185_modr_ddmod(a, b, c)) = AdjustPair(a, b, c, 0b11)
function clause execute(T186_mov(a, b)) = MovAcc(a, b)
function clause execute(T188_mov_x0(a)) = FromLow(a, 0x0)
function clause execute(T189_mov_x1(a)) = FromLow(a, 0x1)
function clause execute(T190_mov_y1(a)) = FromLow(a, 0x2)
function clause execute(T191_mov(a, b)) = ToPage(a, b, 0b0)
function clause execute(T192_mov(a, b)) = StoreLow(a, b, 0b0)
function clause execute(T193_mov(a, b)) = StoreLow(a, b, 0b1)
function clause execute(T194_mov(a, b)) = StoreLow(a, sign_extend(b, 16), 0b1)
function clause execute(T195_mov(a, b)) = LoadAx(a, b, 0b0)
function clause execute(T196_mov(a, b)) = LoadPage(a, 0b0 @ b, 0x0)
function clause execute(T197_mov(a, b)) = LoadPage(a, b, 0x1)
function clause execute(T198_mov_eu(a, b)) = LoadPage(a, 0b00 @ b, 0x2)
function clause execute(T199_mov(a, b)) = LoadPage(a, b, 0x3)
function clause execute(T202_mov_icr_to(a)) = FromSpecial(a, 0x0)
function clause execute(T203_mov(a, b)) = LoadImmediate(a, 0x0 @ b, 0x0)
function clause execute(T204_mov(a, b)) = LoadImmediate(a, b, 0x1)
function clause execute(T205_mov_icr(a)) = LoadImmediate(0b00000000000 @ a, 0b00000, 0x2)
function clause execute(T206_mov(a, b)) = LoadImmediate(sign_extend(a, 16), 0x0 @ b, 0x3)
function clause execute(T211_mov(a, b)) = LoadImmediate(sign_extend(a, 16), 0b00 @ b, 0x4)
function clause execute(T213_mov(a, b)) = LoadImmediate(0x00 @ a, 0x0 @ b, 0x5)
function clause execute(T214_mov(a, b)) = LoadAx(a, b, 0b1)
function clause execute(T215_mov(a, b)) = LoadAx(sign_extend(a, 16), b, 0b1)
function clause execute(T216_mov(a, b, c)) = StepMove(a, b, 0x0 @ c, 0x0)
function clause execute(T217_mov(a, b, c)) = StepMove(a, b, c, 0x1)
function clause execute(T218_mov_memsp_to(a)) = SpecialBus(a, 0x0)
function clause execute(T219_mov_mixp_to(a)) = SpecialBus(a, 0x1)
function clause execute(T220_mov(a, b)) = ToPage(a, b, 0b1)
function clause execute(T221_mov_icr(a)) = SpecialBus(a, 0x2)
function clause execute(T222_mov_mixp(a)) = SpecialBus(a, 0x3)
function clause execute(T223_mov(a, b, c)) = StepMove(b, c, a, 0x2)
function clause execute(T224_mov(a, b)) = RegToB(a, b)
function clause execute(T225_mov(a, b)) = RegCopy(a, b)
function clause execute(T226_mov_repc_to(a)) = FromSpecial(a, 0x1)
function clause execute(T228_mov_x0_to(a)) = FromSpecial(a, 0x2)
function clause execute(T229_mov_x1_to(a)) = FromSpecial(a, 0x3)
function clause execute(T230_mov_y1_to(a)) = FromSpecial(a, 0x4)
function clause execute(T231_mov(a, b)) = LoadImmediate(a, 0b00 @ b, 0x6)
function clause execute(T236_mov(a, b)) = LoadImmediate(a, 0b00 @ b, 0x7)
function clause execute(T243_mov_a0h_stepi0()) = FixedCopy(0x0)
function clause execute(T244_mov_a0h_stepj0()) = FixedCopy(0x1)
function clause execute(T245_mov_stepi0_a0h()) = FixedCopy(0x2)
function clause execute(T246_mov_stepj0_a0h()) = FixedCopy(0x3)
function clause execute(T247_mov_prpage(a)) = FromLow(a, 0x3)
function clause execute(T248_mov_repc(a)) = FromLow(a, 0x4)
function clause execute(T249_mov(a, b)) = LowStatus(a, b, 0b00)
function clause execute(T250_mov(a, b)) = LowStatus(a, b, 0b01)
function clause execute(T251_mov_prpage_to(a)) = FromSpecial(a, 0x5)
function clause execute(T252_mov_repc_to(a)) = FromSpecial(a, 0x6)
function clause execute(T253_mov(a, b)) = LowStatus(b, a, 0b10)
function clause execute(T254_mov(a, b)) = LowStatus(b, a, 0b11)
function clause execute(T255_mov_repc_to(a, b)) = StatusMemory(a, b, 0b000, 0x0)
function clause execute(T256_mov(a, b, c)) = StatusMemory(b, c, a, 0x1)
function clause execute(T257_mov(a, b, c)) = StatusMemory(b, c, a, 0x2)
function clause execute(T258_mov_repc(a, b)) = StatusMemory(a, b, 0b000, 0x3)
function clause execute(T259_mov(a, b, c)) = StatusMemory(a, b, c, 0x4)
function clause execute(T260_mov(a, b, c)) = StatusMemory(a, b, c, 0x5)
function clause execute(T262_mov(a, b)) = StatusOffset(a, b, 0b0)
function clause execute(T264_mov(a, b)) = StatusOffset(b, a, 0b1)
function clause execute(T267_mov_mixp_to(a)) = FromSpecial(0b0 @ a, 0x7)
function clause execute(T268_mov_mixp_r6()) = FixedCopy(0x4)
function clause execute(T269_mov_p0h_to(a)) = FromSpecial(0b0 @ a, 0x8)
function clause execute(T270_mov_p0h_r6()) = FixedCopy(0x5)
function clause execute(T271_mov_p0h_to(a)) = SpecialBus(a, 0x4)
function clause execute(T272_mov_p0(a)) = MoveProduct(a, 0b0)
function clause execute(T273_mov_p1_to(a)) = MoveProduct(a, 0b1)
function clause execute(T274_mov2(a, b, c)) = WideMove(0b0 @ a, b, c, 0x0)
function clause execute(T275_mov2s(a, b, c)) = WideMove(0b0 @ a, b, c, 0x1)
function clause execute(T276_mov2(a, b, c)) = WideMove(0b0 @ c, a, b, 0x2)
function clause execute(T277_mova(a, b, c)) = WideMove(a, b, c, 0x3)
function clause execute(T278_mova(a, b, c)) = WideMove(c, a, b, 0x4)
function clause execute(T279_mov_r6_to(a)) = FromSpecial(0b0 @ a, 0x9)
function clause execute(T280_mov_r6_mixp()) = FixedCopy(0x6)
function clause execute(T281_mov_r6_to(a)) = SpecialBus(a, 0x5)
function clause execute(T282_mov_r6(a)) = SpecialBus(a, 0x6)
function clause execute(T284_mov_r6_to(a, b)) = StepMove(a, b, 0b00000, 0x3)
function clause execute(T285_mov_r6(a, b)) = StepMove(a, b, 0b00000, 0x4)
function clause execute(T286_movs(a, b)) = MoveShift(a, b, 0b00000, 0x0)
function clause execute(T287_movs(a, b, c)) = MoveShift(0b000 @ a @ b, c, 0b00000, 0x1)
function clause execute(T288_movs(a, b)) = MoveShift(0b000 @ a, b, 0b00000, 0x2)
function clause execute(T289_movs_r6_to(a)) = MoveShift(0x00, 0b1 @ a, 0b00000, 0x3)
function clause execute(T290_movsi(a, b, c)) = MoveShift(0b00000 @ a, b, c, 0x4)
function clause execute(T291_mov2_axh_m_y0_m(a, b, c)) = HighY(a, b, c)
function clause execute(T292_mov2_ax_mij(a, b, c, d)) = PairMove(a, b, c, d, 0b00)
function clause execute(T293_mov2_ax_mji(a, b, c, d)) = PairMove(a, b, c, d, 0b01)
function clause execute(T294_mov2_mij_ax(a, b, c, d)) = PairMove(d, a, b, c, 0b10)
function clause execute(T295_mov2_mji_ax(a, b, c, d)) = PairMove(d, a, b, c, 0b11)
function clause execute(T296_mov2_abh_m(a, b, c, d)) = HighPair(a, b, c, d)
function clause execute(T297_exchange_iaj(a, b, c, d)) = Exchange(a, b, c, d, 0b00)
function clause execute(T298_exchange_riaj(a, b, c, d)) = Exchange(a, b, c, d, 0b01)
function clause execute(T299_exchange_jai(a, b, c, d)) = Exchange(a, b, c, d, 0b10)
function clause execute(T300_exchange_rjai(a, b, c, d)) = Exchange(a, b, c, d, 0b11)
function clause execute(T301_movr(a, b, c)) = Rounded(0b0 @ a @ b, c, 0x0)
function clause execute(T302_movr(a, b, c)) = Rounded(a @ b, 0b1 @ c, 0x1)
function clause execute(T303_movr(a, b)) = Rounded(a, 0b1 @ b, 0x2)
function clause execute(T304_movr(a, b)) = Rounded(0x0 @ a, 0b1 @ b, 0x3)
function clause execute(T305_movr_r6_to(a)) = Rounded(0b00000, 0b1 @ a, 0x4)
function clause execute(T306_lim(a, b)) = Limit(a, b)
function clause execute(T128_push(a)) = PushImm(a)
function clause execute(T129_push(a)) = StackBus(a, 0b0)
function clause execute(T130_push(a, b)) = StackExt(a, 0b0)
function clause execute(T131_push(a)) = StackStatus(a, 0b0)
function clause execute(T132_push_prpage(a, b)) = StackSpecial(0x0, 0b0)
function clause execute(T133_push(a, b)) = StackProduct(a, 0b0)
function clause execute(T134_push_r6(a)) = StackSpecial(0x1, 0b0)
function clause execute(T135_push_repc(a, b)) = StackSpecial(0x2, 0b0)
function clause execute(T136_push_x0(a)) = StackSpecial(0x3, 0b0)
function clause execute(T137_push_x1(a)) = StackSpecial(0x4, 0b0)
function clause execute(T138_push_y1(a)) = StackSpecial(0x5, 0b0)
function clause execute(T139_pusha(a, b, c)) = StackAcc(0b1 @ a, 0b0)
function clause execute(T140_pusha(a, b)) = StackAcc(0b0 @ a, 0b0)
function clause execute(T141_pop(a)) = StackBus(a, 0b1)
function clause execute(T142_pop(a)) = StackExt(a, 0b1)
function clause execute(T143_pop(a)) = StackStatus(a, 0b1)
function clause execute(T144_pop(a, b)) = StackSpecial(0b011 @ a, 0b1)
function clause execute(T145_pop_prpage(a, b)) = StackSpecial(0x0, 0b1)
function clause execute(T146_pop(a)) = StackProduct(a, 0b1)
function clause execute(T147_pop_r6(a)) = StackSpecial(0x1, 0b1)
function clause execute(T148_pop_repc(a, b)) = StackSpecial(0x2, 0b1)
function clause execute(T149_pop_x0()) = StackSpecial(0x3, 0b1)
function clause execute(T150_pop_x1()) = StackSpecial(0x4, 0b1)
function clause execute(T151_pop_y1(a)) = StackSpecial(0x5, 0b1)
function clause execute(T152_popa(a)) = StackAcc(a, 0b1)
function clause execute(T238_movd(a, b, c, d)) = ProgramStore(a, b, c, d)
function clause execute(T239_movp(a, b)) = ProgramLoad(a, b, 0b0)
function clause execute(T240_movp(a, b)) = ProgramLoad(a, b, 0b1)
function clause execute(T241_movp(a, b, c, d)) = ProgramCopy(a, b, c, d)
function clause execute(T242_movpdw(a)) = ProgramJump(0b1 @ a, 0b1)
function clause execute(T265_mov_pc(a)) = ProgramJump(0b1 @ a, 0b0)
function clause execute(T266_mov_pc(a)) = ProgramJump(0b0 @ a, 0b0)
function clause execute(T096_banke(a)) = Bank(a)
function clause execute(T097_bankr()) = BankAddress(0b00, 0b00, 0b00)
function clause execute(T098_bankr(a)) = BankAddress(0b01, 0b0 @ a, 0b00)
function clause execute(T099_bankr(a, b)) = BankAddress(0b10, 0b0 @ a, b)
function clause execute(T100_bankr(a)) = BankAddress(0b11, 0b00, a)
function clause execute(T107_call(a, b, c)) = CallDirect(b @ a, 0b0, c)
function clause execute(T108_calla(a)) = CallAcc(a, 0b0)
function clause execute(T109_calla(a)) = CallAcc(a, 0b1)
function clause execute(T110_callr(a, b)) = CallDirect(sign_extend(a, 18), 0b1, b)
function clause execute(T111_cntx_s()) = Context(0b0)
function clause execute(T112_cntx_r()) = Context(0b1)
function clause execute(T113_ret(a)) = ReturnPc(a, 0b00, 0x00)
function clause execute(T115_reti(a)) = ReturnPc(a, 0b01, 0x00)
function clause execute(T116_retic(a)) = ReturnPc(a, 0b10, 0x00)
function clause execute(T119_rets(a)) = ReturnPc(0x0, 0b00, a)
function clause execute(T089_bkrep(a, b)) = BlockRepeat(0b00, a, 0b00 @ b)
function clause execute(T090_bkrep(a, b, c)) = BlockRepeat(0b01, 0b000 @ a, c @ b)
function clause execute(T091_bkrep_r6(a, b)) = BlockRepeat(0b10, 0x00, b @ a)
function clause execute(T092_bkreprst(a)) = RepeatFrame(0b1, 0b0 @ a)
function clause execute(T093_bkreprst_memsp(a, b)) = RepeatFrame(0b1, 0b100)
function clause execute(T094_bkrepsto(a, b)) = RepeatFrame(0b0, 0b0 @ a)
function clause execute(T095_bkrepsto_memsp(a, b, c)) = RepeatFrame(0b0, 0b100)
function clause execute(T106_break_()) = LeaveLoop(0b0)
function clause execute(T153_rep(a)) = RepeatOne(0b00, a)
function clause execute(T154_rep(a)) = RepeatOne(0b01, 0b000 @ a)
function clause execute(T155_rep_r6(a)) = RepeatOne(0b10, 0x00)
end execute