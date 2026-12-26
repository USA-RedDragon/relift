/*!
The Nintendo NVC of the Virtual Boy: a V810 with six more instructions,
CLI and SEI (format II opcodes 0x16 and 0x1E) and the format VII sub-opcodes
XB (0x08), XH (0x09), REV (0x0A) and MPYHW (0x0C). An overlay on v810.sail;
part of relift, MIT licensed.

The semantics follow the Virtual Boy development manual's facts as MAME's
V810 core (BSD-3-Clause, see cpus/v810/NOTICE-mame) reads them, and the
clock counts the Sacred Tech Scroll's (CLI and SEI 12, XB 6, XH 1, REV 22,
MPYHW 9): none of
the six changes a flag but CLI and SEI, which clear and set PSW.ID. XB
swaps the low two bytes of reg2, XH its halfwords, REV writes reg1's bits
reversed to reg2, MPYHW writes the product of the signed low halfwords of
reg1 and reg2 to reg2.
*/

function execute_CLI () -> unit = {
    Fetch();
    LastOp = 0b101;
    ID = 0b0;
    Cycles(12)
}

function execute_SEI () -> unit = {
    Fetch();
    LastOp = 0b101;
    ID = 0b1;
    Cycles(12)
}

function execute_XB (r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    let v = rGPR(r2);
    wGPR(r2, v[31 .. 16] @ v[7 .. 0] @ v[15 .. 8]);
    Cycles(6)
}

function execute_XH (r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b000;
    let v = rGPR(r2);
    wGPR(r2, v[15 .. 0] @ v[31 .. 16]);
    Cycles(1)
}

val Rev32 : bits(32) -> bits(32)

function Rev32 (v) = {
    var r : bits(32) = 0x00000000;
    foreach (i from 0 to 31) {
        r[31 - i] = v[i]
    };
    r
}

function execute_REV (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    wGPR(r2, Rev32(rGPR(r1)));
    Cycles(22)
}

function execute_MPYHW (r1 : bits(5), r2 : bits(5)) -> unit = {
    Fetch();
    LastOp = 0b101;
    wGPR(r2, mult_bits(SignExtend(rGPR(r1)[15 .. 0], 32), SignExtend(rGPR(r2)[15 .. 0], 32)));
    Cycles(9)
}

function clause __DecodeV810 (0b010110 @ _ : bits(26)) = execute_CLI()
function clause __DecodeV810 (0b011110 @ _ : bits(26)) = execute_SEI()
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ _ : bits(5) @ 0b001000 @ _ : bits(10)) = execute_XB(r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ _ : bits(5) @ 0b001001 @ _ : bits(10)) = execute_XH(r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b001010 @ _ : bits(10)) = execute_REV(r1, r2)
function clause __DecodeV810 (0b111110 @ r2 : bits(5) @ r1 : bits(5) @ 0b001100 @ _ : bits(10)) = execute_MPYHW(r1, r2)
