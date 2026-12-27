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
end execute
