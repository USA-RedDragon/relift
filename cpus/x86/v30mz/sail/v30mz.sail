/*!
The NEC V30MZ (the WonderSwan CPU), variant V30MZ, as an overlay of the
16-bit x86 base x86-16.sail: its cycle table and the places where it departs from the
base, as ares' V30MZ core does them (component/processor/v30mz, ISC
licence, Copyright (c) 2004-2025 ares team, Near et al; see the notice at
the end of this file), from which they are ported. Part of relift, MIT
licensed.

The V30MZ has no invalid-opcode trap: 0F, 63 to 67 and F1 do nothing (F1
takes no clock), D8 to DF take one byte after the opcode and wait, and FE
runs FF's word forms for its fields 2 to 6; field 7 of FE and FF and field
1 of F6 and F7 wait. Field 6 of the shift group writes 0. LEA, LES and LDS
with a register form use the address pair ares gives. MUL and IMUL set P,
AC and S to 0 and Z to 1; DAA and DAS compute V; AAA and AAS give S, Z, V
and P fixed values. An interrupt also sets MD, the PSW's bit 15, which
reads back; bits 12 to 14 read as 1.
*/

register MD : bits(1)

/** The cycle table. */

let Cost_AAA : int = 9
let Cost_AAD : int = 6
let Cost_AAM : int = 16
let Cost_ALU_AI : int = 1
let Cost_ALU_RM : int = 1
let Cost_BOUND : int = 12
let Cost_CALL : int = 2
let Cost_CALLF : int = 6
let Cost_CBW : int = 1
let Cost_CMC : int = 4
let Cost_CMPS : int = 4
let Cost_CWD : int = 1
let Cost_DAA : int = 10
let Cost_DAS : int = 11
let Cost_DEC_R : int = 1
let Cost_DIVI16 : int = 24
let Cost_DIVI8 : int = 17
let Cost_DIVU16 : int = 23
let Cost_DIVU8 : int = 15
let Cost_EA_PAIR : int = 1
let Cost_EA_REG : int = 1
let Cost_ENTER : int = 7
let Cost_ENTER_1 : int = 2
let Cost_ENTER_NEST : int = 7
let Cost_ENTER_ONE : int = 6
let Cost_ESC : int = 1
let Cost_FLAG : int = 4
let Cost_GRP1 : int = 1
let Cost_GRP3 : int = 1
let Cost_GRP3_1 : int = 1
let Cost_GRP3_2 : int = 1
let Cost_GRP3_3 : int = 1
let Cost_GRP3_4 : int = 3
let Cost_GRP3_5 : int = 3
let Cost_GRP4 : int = 1
let Cost_GRP4_1 : int = 1
let Cost_GRP4_2 : int = 3
let Cost_GRP4_3 : int = 7
let Cost_GRP4_4 : int = 4
let Cost_GRP4_5 : int = 9
let Cost_GRP4_6 : int = 1
let Cost_HLT : int = 9
let Cost_IMUL_I : int = 3
let Cost_IN : int = 5
let Cost_IN_DONE : int = 1
let Cost_INC_R : int = 1
let Cost_INT : int = 10
let Cost_INT3 : int = 9
let Cost_INTO : int = 6
let Cost_INTO_1 : int = 7
let Cost_IN_DX : int = 4
let Cost_IRET : int = 6
let Cost_IRQ : int = 32
let Cost_JCC : int = 1
let Cost_JCC_1 : int = 2
let Cost_JCXZ : int = 1
let Cost_JCXZ_1 : int = 2
let Cost_JMP : int = 3
let Cost_JMPF : int = 6
let Cost_LAHF : int = 2
let Cost_LEA : int = 1
let Cost_LEAVE : int = 2
let Cost_LOOP : int = 1
let Cost_LOOP_TAKEN : int = 3
let Cost_LOOPCC : int = 2
let Cost_LSEG : int = 4
let Cost_MOV_MS : int = 1
let Cost_MOV_RI16 : int = 1
let Cost_MOV_RI8 : int = 1
let Cost_MOV_RM : int = 1
let Cost_MOV_SM : int = 2
let Cost_NOP1 : int = 1
let Cost_OUT : int = 6
let Cost_OUT_DX : int = 5
let Cost_POPA : int = 1
let Cost_POPF : int = 2
let Cost_POP_M : int = 1
let Cost_POP_SEG : int = 2
let Cost_PUSHA : int = 1
let Cost_PUSHF : int = 1
let Cost_PUSH_SEG : int = 1
let Cost_REP_PREFIX : int = 4
let Cost_RET : int = 4
let Cost_RETF : int = 5
let Cost_RETF_IMM : int = 6
let Cost_SAHF : int = 4
let Cost_SALC : int = 8
let Cost_SHIFT : int = 3
let Cost_SHIFT1 : int = 1
let Cost_STOS : int = 2
let Cost_STRING : int = 3
let Cost_TEST_AI : int = 1
let Cost_TEST_RM : int = 1
let Cost_TRAP : int = 25
let Cost_WAIT : int = 10
let Cost_XCHG_A : int = 1
let Cost_XCHG_A_1 : int = 3
let Cost_XCHG_RM : int = 3
let Cost_XLAT : int = 4

function PSW_read () = MD @ 0b111 @ V @ DIR @ IE @ BRK @ S @ Z @ 0b0 @ AC @ 0b0 @ P @ 0b1 @ CY

function PSW_write (v) = {
    CY = [v[0]];
    P = [v[2]];
    AC = [v[4]];
    Z = [v[6]];
    S = [v[7]];
    BRK = [v[8]];
    IE = [v[9]];
    DIR = [v[10]];
    V = [v[11]];
    MD = [v[15]]
}

function IntFlags () = {
    MD = 0b1;
    IE = 0b0;
    BRK = 0b0
}

function RegAddr (r) = {
    Tick(Cost_EA_REG);
    match r {
        0b000 => { EASeg = Seg(SR_DS); EAOff = BX + AX },
        0b001 => { EASeg = Seg(SR_DS); EAOff = BX + CX },
        0b010 => { EASeg = Seg(SR_SS); EAOff = BP + DX },
        0b011 => { EASeg = Seg(SR_SS); EAOff = BP + BX },
        0b100 => { EASeg = Seg(SR_DS); EAOff = SI + SP },
        0b101 => { EASeg = Seg(SR_DS); EAOff = DI + BP },
        0b110 => { EASeg = Seg(SR_SS); EAOff = BP + SI },
        0b111 => { EASeg = Seg(SR_DS); EAOff = BX + DI }
    }
}

function ShiftSix (x, n, sz) = sail_zeros(length(x))

function Grp3One (m, sz) = Done()

function Grp4Byte () = true

function Grp4Seven () = {
    Tick(Cost_GRP4_6);
    Done()
}

function MulFlags () = {
    P = 0b0;
    AC = 0b0;
    Z = 0b1;
    S = 0b0
}

function DaaV (v) = {
    V = v
}

function AaaFlags (adj) = {
    S = Bit(not_bool(adj));
    Z = Bit(adj);
    V = 0b0;
    P = 0b1
}

function execute_NOP0 () -> unit = {
    Prefixes(false);
    Done()
}

function execute_NOP2 () -> unit = {
    Prefixes(false);
    Tick(Cost_ESC);
    let b = Imm8();
    Done()
}

function clause __DecodeBase (0x0F) = execute_NOP1()

function clause __DecodeBase (0x63) = execute_NOP1()

function clause __DecodeBase (0x64) = execute_NOP1()

function clause __DecodeBase (0x65) = execute_NOP1()

function clause __DecodeBase (0x66) = execute_NOP1()

function clause __DecodeBase (0x67) = execute_NOP1()

function clause __DecodeBase (0xF1) = execute_NOP0()

function clause __DecodeBase (0b11011 @ x : bits(3)) = execute_NOP2()

/*!
Notice for the parts ported from ares (component/processor/v30mz):

Copyright (c) 2004-2025 ares team, Near et al

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR
IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
*/
