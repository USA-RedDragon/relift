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
register PRPAGE : bits(4)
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
function clause execute(T237_mov_prpage(x)) = PRPAGE = x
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
end execute
