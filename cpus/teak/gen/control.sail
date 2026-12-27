register PS0 : bits(2)
register PS1 : bits(2)
register STEPI : bits(7)
register STEPJ : bits(7)
register PAGE : bits(8)
register MODI : bits(9)
register MODJ : bits(9)
register PCMHI : bits(2)
register IE : bits(1)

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
end execute
