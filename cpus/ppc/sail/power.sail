/*========================================================================*/
/*                                                                        */
/*  Copyright (c) 2015-2017 Gabriel Kerneis, Susmit Sarkar, Kathyrn Gray  */
/*  Copyright (c) 2015-2017 Peter Sewell                                  */
/*  All rights reserved.                                                  */
/*                                                                        */
/*  This software was developed by the University of Cambridge Computer   */
/*  Laboratory as part of the Rigorous Engineering of Mainstream Systems  */
/*  (REMS) project, funded by EPSRC grant EP/K008528/1.                   */
/*                                                                        */
/*  Redistribution and use in source and binary forms, with or without    */
/*  modification, are permitted provided that the following conditions    */
/*  are met:                                                              */
/*  1. Redistributions of source code must retain the above copyright     */
/*     notice, this list of conditions and the following disclaimer.      */
/*  2. Redistributions in binary form must reproduce the above copyright  */
/*     notice, this list of conditions and the following disclaimer in    */
/*     the documentation and/or other materials provided with the         */
/*     distribution.                                                      */
/*                                                                        */
/*  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS''    */
/*  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED     */
/*  TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A       */
/*  PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR   */
/*  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,          */
/*  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT      */
/*  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF      */
/*  USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND   */
/*  ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,    */
/*  OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT    */
/*  OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF    */
/*  SUCH DAMAGE.                                                          */
/*========================================================================*/

/*!
The integer, branch, condition register and load and store clauses of the
Sail IBM POWER model (rems-project/sail `power/power.sail` at commit
71db59830383b7db5316b5c99ccebe776fc837dc, BSD-2-Clause, the notice above),
ported by relift from legacy Sail 1 to the Sail that `core/sail` reads
(the clauses the model lacks are relift's own, in `ext.sail`):
`dec` bit order (see `prelude.sail` for the index rule), `rGPR`/`wGPR`,
`rCR`/`wCR` and the other cut functions for the register vectors, `BranchTo`
for writes of NIA, and the changes `prelude.sail` lists. Each clause keeps
the original's decode pattern and the order of its effects.
*/

scattered union ast

val execute : ast -> unit
scattered function execute

val decode : bits(32) -> option(ast)
scattered function decode

/* Branches */

union clause ast = B : (bits(24), bits(1), bits(1))

function clause decode (0b010010 @ LI : bits(24) @ AA : bits(1) @ LK : bits(1)) = Some(B(LI, AA, LK))

function clause execute (B(LI, AA, LK)) = {
  if AA == 0b1 then BranchTo(EA(EXTS(LI @ 0b00))) else BranchTo(EA(add_bits(CIA, EXTS(LI @ 0b00))));
  if LK == 0b1 then LR = EA(add_bits(CIA, EXTZ(0b100)))
}

union clause ast = Bc : (bits(5), bits(5), bits(14), bits(1), bits(1))

function clause decode (0b010000 @ BO : bits(5) @ BI : bits(5) @ BD : bits(14) @ AA : bits(1) @ LK : bits(1)) = Some(Bc(BO, BI, BD, AA, LK))

function clause execute (Bc(BO, BI, BD, AA, LK)) = {
  var ctr_temp : bits(64) = CTR;
  if BO[2] == bitzero then {
    ctr_temp = sub_bits(ctr_temp, EXTZ(0b1));
    CTR = ctr_temp
  };
  let ctr_zero : bool = if IsMode64() then ctr_temp == zeros(64) else ctr_temp[31 .. 0] == zeros(32);
  let ctr_ok : bool = (BO[2] == bitone) | (not_bool(ctr_zero) != (BO[1] == bitone));
  let cond_ok : bool = (BO[4] == bitone) | (rCR(BI) == BO[3 .. 3]);
  if ctr_ok & cond_ok then {
    if AA == 0b1 then BranchTo(EA(EXTS(BD @ 0b00))) else BranchTo(EA(add_bits(CIA, EXTS(BD @ 0b00))))
  };
  if LK == 0b1 then LR = EA(add_bits(CIA, EXTZ(0b100)))
}

union clause ast = Bclr : (bits(5), bits(5), bits(2), bits(1))

function clause decode (0b010011 @ BO : bits(5) @ BI : bits(5) @ _ : bits(3) @ BH : bits(2) @ 0b0000010000 @ LK : bits(1)) = Some(Bclr(BO, BI, BH, LK))

function clause execute (Bclr(BO, BI, BH, LK)) = {
  var ctr_temp : bits(64) = CTR;
  if BO[2] == bitzero then {
    ctr_temp = sub_bits(ctr_temp, EXTZ(0b1));
    CTR = ctr_temp
  };
  let ctr_zero : bool = if IsMode64() then ctr_temp == zeros(64) else ctr_temp[31 .. 0] == zeros(32);
  let ctr_ok : bool = (BO[2] == bitone) | (not_bool(ctr_zero) != (BO[1] == bitone));
  let cond_ok : bool = (BO[4] == bitone) | (rCR(BI) == BO[3 .. 3]);
  let target : bits(64) = LR[63 .. 2] @ 0b00;
  if ctr_ok & cond_ok then BranchTo(EA(target));
  if LK == 0b1 then LR = EA(add_bits(CIA, EXTZ(0b100)))
}

union clause ast = Bcctr : (bits(5), bits(5), bits(2), bits(1))

function clause decode (0b010011 @ BO : bits(5) @ BI : bits(5) @ _ : bits(3) @ BH : bits(2) @ 0b1000010000 @ LK : bits(1)) = Some(Bcctr(BO, BI, BH, LK))

function clause execute (Bcctr(BO, BI, BH, LK)) = {
  let cond_ok : bool = (BO[4] == bitone) | (rCR(BI) == BO[3 .. 3]);
  let target : bits(64) = CTR[63 .. 2] @ 0b00;
  if cond_ok then BranchTo(EA(target));
  if LK == 0b1 then LR = EA(add_bits(CIA, EXTZ(0b100)))
}

/* Condition register logical */

union clause ast = Crand : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0100000001 @ _ : bits(1)) = Some(Crand(BT, BA, BB))
function clause execute (Crand(BT, BA, BB)) = wCR(BT, and_vec(rCR(BA), rCR(BB)))

union clause ast = Crnand : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0011100001 @ _ : bits(1)) = Some(Crnand(BT, BA, BB))
function clause execute (Crnand(BT, BA, BB)) = wCR(BT, not_vec(and_vec(rCR(BA), rCR(BB))))

union clause ast = Cror : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0111000001 @ _ : bits(1)) = Some(Cror(BT, BA, BB))
function clause execute (Cror(BT, BA, BB)) = wCR(BT, or_vec(rCR(BA), rCR(BB)))

union clause ast = Crxor : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0011000001 @ _ : bits(1)) = Some(Crxor(BT, BA, BB))
function clause execute (Crxor(BT, BA, BB)) = wCR(BT, xor_vec(rCR(BA), rCR(BB)))

union clause ast = Crnor : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0000100001 @ _ : bits(1)) = Some(Crnor(BT, BA, BB))
function clause execute (Crnor(BT, BA, BB)) = wCR(BT, not_vec(or_vec(rCR(BA), rCR(BB))))

union clause ast = Creqv : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0100100001 @ _ : bits(1)) = Some(Creqv(BT, BA, BB))
function clause execute (Creqv(BT, BA, BB)) = wCR(BT, xor_vec(rCR(BA), not_vec(rCR(BB))))

union clause ast = Crandc : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0010000001 @ _ : bits(1)) = Some(Crandc(BT, BA, BB))
function clause execute (Crandc(BT, BA, BB)) = wCR(BT, and_vec(rCR(BA), not_vec(rCR(BB))))

union clause ast = Crorc : (bits(5), bits(5), bits(5))
function clause decode (0b010011 @ BT : bits(5) @ BA : bits(5) @ BB : bits(5) @ 0b0110100001 @ _ : bits(1)) = Some(Crorc(BT, BA, BB))
function clause execute (Crorc(BT, BA, BB)) = wCR(BT, or_vec(rCR(BA), not_vec(rCR(BB))))

union clause ast = Mcrf : (bits(3), bits(3))
function clause decode (0b010011 @ BF : bits(3) @ _ : bits(2) @ BFA : bits(3) @ _ : bits(2) @ _ : bits(5) @ 0b0000000000 @ _ : bits(1)) = Some(Mcrf(BF, BFA))
function clause execute (Mcrf(BF, BFA)) = wCRField(BF, rCRField(BFA))

/* System call */

union clause ast = Sc : bits(7)
function clause decode (0b010001 @ _ : bits(5) @ _ : bits(5) @ _ : bits(4) @ LEV : bits(7) @ _ : bits(3) @ 0b1 @ _ : bits(1)) = Some(Sc(LEV))
function clause execute (Sc(LEV)) = SystemCall()

/* Fixed-point loads */

union clause ast = Lbz : (bits(5), bits(5), bits(16))
function clause decode (0b100010 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lbz(RT, RA, D))
function clause execute (Lbz(RT, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  wGPR(RT, EXTZ(MEMr(ea, 1)))
}

union clause ast = Lbzu : (bits(5), bits(5), bits(16))
function clause decode (0b100011 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lbzu(RT, RA, D))
function clause execute (Lbzu(RT, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  let v = MEMr(ea, 1);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lbzx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001010111 @ _ : bits(1)) = Some(Lbzx(RT, RA, RB))
function clause execute (Lbzx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTZ(MEMr(ea, 1)))
}

union clause ast = Lbzux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001110111 @ _ : bits(1)) = Some(Lbzux(RT, RA, RB))
function clause execute (Lbzux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 1);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lhz : (bits(5), bits(5), bits(16))
function clause decode (0b101000 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lhz(RT, RA, D))
function clause execute (Lhz(RT, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  wGPR(RT, EXTZ(MEMr(ea, 2)))
}

union clause ast = Lhzu : (bits(5), bits(5), bits(16))
function clause decode (0b101001 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lhzu(RT, RA, D))
function clause execute (Lhzu(RT, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  let v = MEMr(ea, 2);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lhzx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0100010111 @ _ : bits(1)) = Some(Lhzx(RT, RA, RB))
function clause execute (Lhzx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTZ(MEMr(ea, 2)))
}

union clause ast = Lha : (bits(5), bits(5), bits(16))
function clause decode (0b101010 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lha(RT, RA, D))
function clause execute (Lha(RT, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  wGPR(RT, EXTS(MEMr(ea, 2)))
}

union clause ast = Lhau : (bits(5), bits(5), bits(16))
function clause decode (0b101011 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lhau(RT, RA, D))
function clause execute (Lhau(RT, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  let v = MEMr(ea, 2);
  wGPR(RA, ea);
  wGPR(RT, EXTS(v))
}

union clause ast = Lhax : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101010111 @ _ : bits(1)) = Some(Lhax(RT, RA, RB))
function clause execute (Lhax(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTS(MEMr(ea, 2)))
}

union clause ast = Lwz : (bits(5), bits(5), bits(16))
function clause decode (0b100000 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lwz(RT, RA, D))
function clause execute (Lwz(RT, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  wGPR(RT, EXTZ(MEMr(ea, 4)))
}

union clause ast = Lwzu : (bits(5), bits(5), bits(16))
function clause decode (0b100001 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lwzu(RT, RA, D))
function clause execute (Lwzu(RT, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  let v = MEMr(ea, 4);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lwzx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000010111 @ _ : bits(1)) = Some(Lwzx(RT, RA, RB))
function clause execute (Lwzx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTZ(MEMr(ea, 4)))
}

union clause ast = Lwzux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000110111 @ _ : bits(1)) = Some(Lwzux(RT, RA, RB))
function clause execute (Lwzux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 4);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lwa : (bits(5), bits(5), bits(14))
function clause decode (0b111010 @ RT : bits(5) @ RA : bits(5) @ DS : bits(14) @ 0b10) = Some(Lwa(RT, RA, DS))
function clause execute (Lwa(RT, RA, DS)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(DS @ 0b00)));
  wGPR(RT, EXTS(MEMr(ea, 4)))
}

union clause ast = Lwax : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101010101 @ _ : bits(1)) = Some(Lwax(RT, RA, RB))
function clause execute (Lwax(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTS(MEMr(ea, 4)))
}

union clause ast = Ld : (bits(5), bits(5), bits(14))
function clause decode (0b111010 @ RT : bits(5) @ RA : bits(5) @ DS : bits(14) @ 0b00) = Some(Ld(RT, RA, DS))
function clause execute (Ld(RT, RA, DS)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(DS @ 0b00)));
  wGPR(RT, MEMr(ea, 8))
}

union clause ast = Ldu : (bits(5), bits(5), bits(14))
function clause decode (0b111010 @ RT : bits(5) @ RA : bits(5) @ DS : bits(14) @ 0b01) = Some(Ldu(RT, RA, DS))
function clause execute (Ldu(RT, RA, DS)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(DS @ 0b00)));
  let v = MEMr(ea, 8);
  wGPR(RA, ea);
  wGPR(RT, v)
}

union clause ast = Ldx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000010101 @ _ : bits(1)) = Some(Ldx(RT, RA, RB))
function clause execute (Ldx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, MEMr(ea, 8))
}

/* Fixed-point stores */

union clause ast = Stb : (bits(5), bits(5), bits(16))
function clause decode (0b100110 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stb(RS, RA, D))
function clause execute (Stb(RS, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  MEMw(ea, 1, rGPR(RS)[7 .. 0])
}

union clause ast = Stbu : (bits(5), bits(5), bits(16))
function clause decode (0b100111 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stbu(RS, RA, D))
function clause execute (Stbu(RS, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  MEMw(ea, 1, rGPR(RS)[7 .. 0]);
  wGPR(RA, ea)
}

union clause ast = Stbx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011010111 @ _ : bits(1)) = Some(Stbx(RS, RA, RB))
function clause execute (Stbx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  MEMw(ea, 1, rGPR(RS)[7 .. 0])
}

union clause ast = Stbux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011110111 @ _ : bits(1)) = Some(Stbux(RS, RA, RB))
function clause execute (Stbux(RS, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  MEMw(ea, 1, rGPR(RS)[7 .. 0]);
  wGPR(RA, ea)
}

union clause ast = Sth : (bits(5), bits(5), bits(16))
function clause decode (0b101100 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Sth(RS, RA, D))
function clause execute (Sth(RS, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  MEMw(ea, 2, rGPR(RS)[15 .. 0])
}

union clause ast = Sthu : (bits(5), bits(5), bits(16))
function clause decode (0b101101 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Sthu(RS, RA, D))
function clause execute (Sthu(RS, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  MEMw(ea, 2, rGPR(RS)[15 .. 0]);
  wGPR(RA, ea)
}

union clause ast = Sthx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0110010111 @ _ : bits(1)) = Some(Sthx(RS, RA, RB))
function clause execute (Sthx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  MEMw(ea, 2, rGPR(RS)[15 .. 0])
}

union clause ast = Stw : (bits(5), bits(5), bits(16))
function clause decode (0b100100 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stw(RS, RA, D))
function clause execute (Stw(RS, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(D)));
  MEMw(ea, 4, rGPR(RS)[31 .. 0])
}

union clause ast = Stwu : (bits(5), bits(5), bits(16))
function clause decode (0b100101 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stwu(RS, RA, D))
function clause execute (Stwu(RS, RA, D)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(D)));
  MEMw(ea, 4, rGPR(RS)[31 .. 0]);
  wGPR(RA, ea)
}

union clause ast = Stwx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010010111 @ _ : bits(1)) = Some(Stwx(RS, RA, RB))
function clause execute (Stwx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  MEMw(ea, 4, rGPR(RS)[31 .. 0])
}

union clause ast = Stwux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010110111 @ _ : bits(1)) = Some(Stwux(RS, RA, RB))
function clause execute (Stwux(RS, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  MEMw(ea, 4, rGPR(RS)[31 .. 0]);
  wGPR(RA, ea)
}

union clause ast = Std : (bits(5), bits(5), bits(14))
function clause decode (0b111110 @ RS : bits(5) @ RA : bits(5) @ DS : bits(14) @ 0b00) = Some(Std(RS, RA, DS))
function clause execute (Std(RS, RA, DS)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, EXTS(DS @ 0b00)));
  MEMw(ea, 8, rGPR(RS))
}

union clause ast = Stdu : (bits(5), bits(5), bits(14))
function clause decode (0b111110 @ RS : bits(5) @ RA : bits(5) @ DS : bits(14) @ 0b01) = Some(Stdu(RS, RA, DS))
function clause execute (Stdu(RS, RA, DS)) = {
  let ea = EA(add_bits(rGPR(RA), EXTS(DS @ 0b00)));
  MEMw(ea, 8, rGPR(RS));
  wGPR(RA, ea)
}

union clause ast = Stdx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010010101 @ _ : bits(1)) = Some(Stdx(RS, RA, RB))
function clause execute (Stdx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  MEMw(ea, 8, rGPR(RS))
}

union clause ast = Stdux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010110101 @ _ : bits(1)) = Some(Stdux(RS, RA, RB))
function clause execute (Stdux(RS, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  MEMw(ea, 8, rGPR(RS));
  wGPR(RA, ea)
}

/* Fixed-point arithmetic */

union clause ast = Addi : (bits(5), bits(5), bits(16))
function clause decode (0b001110 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Addi(RT, RA, SI))
function clause execute (Addi(RT, RA, SI)) =
  if RA == 0b00000 then wGPR(RT, EXTS(SI)) else wGPR(RT, add_bits(rGPR(RA), EXTS(SI)))

union clause ast = Addis : (bits(5), bits(5), bits(16))
function clause decode (0b001111 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Addis(RT, RA, SI))
function clause execute (Addis(RT, RA, SI)) =
  if RA == 0b00000 then wGPR(RT, EXTS(SI @ 0x0000)) else wGPR(RT, add_bits(rGPR(RA), EXTS(SI @ 0x0000)))

union clause ast = Add : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b100001010 @ Rc : bits(1)) = Some(Add(RT, RA, RB, OE, Rc))
function clause execute (Add(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, _) = AddFlags(rGPR(RA), rGPR(RB), 0b0);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Addc : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b000001010 @ Rc : bits(1)) = Some(Addc(RT, RA, RB, OE, Rc))
function clause execute (Addc(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(rGPR(RA), rGPR(RB), 0b0);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Adde : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b010001010 @ Rc : bits(1)) = Some(Adde(RT, RA, RB, OE, Rc))
function clause execute (Adde(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(rGPR(RA), rGPR(RB), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Addic : (bits(5), bits(5), bits(16))
function clause decode (0b001100 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Addic(RT, RA, SI))
function clause execute (Addic(RT, RA, SI)) = {
  let (temp, _, carry) = AddFlags(rGPR(RA), EXTS(SI), 0b0);
  wGPR(RT, temp);
  CA = carry
}

union clause ast = AddicDot : (bits(5), bits(5), bits(16))
function clause decode (0b001101 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(AddicDot(RT, RA, SI))
function clause execute (AddicDot(RT, RA, SI)) = {
  let (temp, _, carry) = AddFlags(rGPR(RA), EXTS(SI), 0b0);
  wGPR(RT, temp);
  CA = carry;
  set_overflow_cr0(temp, SO)
}

union clause ast = Subf : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b000101000 @ Rc : bits(1)) = Some(Subf(RT, RA, RB, OE, Rc))
function clause execute (Subf(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, _) = AddFlags(not_vec(rGPR(RA)), rGPR(RB), 0b1);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Subfc : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b000001000 @ Rc : bits(1)) = Some(Subfc(RT, RA, RB, OE, Rc))
function clause execute (Subfc(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(not_vec(rGPR(RA)), rGPR(RB), 0b1);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Subfe : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b010001000 @ Rc : bits(1)) = Some(Subfe(RT, RA, RB, OE, Rc))
function clause execute (Subfe(RT, RA, RB, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(not_vec(rGPR(RA)), rGPR(RB), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Subfic : (bits(5), bits(5), bits(16))
function clause decode (0b001000 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Subfic(RT, RA, SI))
function clause execute (Subfic(RT, RA, SI)) = {
  let (temp, _, carry) = AddFlags(not_vec(rGPR(RA)), EXTS(SI), 0b1);
  wGPR(RT, temp);
  CA = carry
}

union clause ast = Neg : (bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ _ : bits(5) @ OE : bits(1) @ 0b001101000 @ Rc : bits(1)) = Some(Neg(RT, RA, OE, Rc))
function clause execute (Neg(RT, RA, OE, Rc)) = {
  let (temp, overflow, _) = AddFlags(not_vec(rGPR(RA)), zeros(64), 0b1);
  wGPR(RT, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO);
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Mulli : (bits(5), bits(5), bits(16))
function clause decode (0b000111 @ RT : bits(5) @ RA : bits(5) @ SI : bits(16)) = Some(Mulli(RT, RA, SI))
function clause execute (Mulli(RT, RA, SI)) = {
  let prod : bits(128) = rGPR(RA) *_s sail_sign_extend(SI, 64);
  wGPR(RT, prod[63 .. 0])
}

union clause ast = Mullw : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b011101011 @ Rc : bits(1)) = Some(Mullw(RT, RA, RB, OE, Rc))
function clause execute (Mullw(RT, RA, RB, OE, Rc)) = {
  let prod : bits(64) = rGPR(RA)[31 .. 0] *_s rGPR(RB)[31 .. 0];
  let overflow : bits(1) = Bit(prod != EXTS(prod[31 .. 0]));
  wGPR(RT, prod);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(prod, xer_so)
  };
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Mulhw : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ _ : bits(1) @ 0b001001011 @ Rc : bits(1)) = Some(Mulhw(RT, RA, RB, Rc))
function clause execute (Mulhw(RT, RA, RB, Rc)) = {
  let prod : bits(64) = rGPR(RA)[31 .. 0] *_s rGPR(RB)[31 .. 0];
  let hi : bits(32) = prod[63 .. 32];
  let temp : bits(64) = UndefHigh(hi, 0) @ hi;
  wGPR(RT, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Mulhwu : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ _ : bits(1) @ 0b000001011 @ Rc : bits(1)) = Some(Mulhwu(RT, RA, RB, Rc))
function clause execute (Mulhwu(RT, RA, RB, Rc)) = {
  let prod : bits(64) = rGPR(RA)[31 .. 0] *_u rGPR(RB)[31 .. 0];
  let hi : bits(32) = prod[63 .. 32];
  let temp : bits(64) = UndefHigh(hi, 1) @ hi;
  wGPR(RT, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Mulld : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b011101001 @ Rc : bits(1)) = Some(Mulld(RT, RA, RB, OE, Rc))
function clause execute (Mulld(RT, RA, RB, OE, Rc)) = {
  let prod : bits(128) = rGPR(RA) *_s rGPR(RB);
  let overflow : bits(1) = Bit(prod != EXTS(prod[63 .. 0]));
  wGPR(RT, prod[63 .. 0]);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(prod[63 .. 0], xer_so)
  };
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Mulhd : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ _ : bits(1) @ 0b001001001 @ Rc : bits(1)) = Some(Mulhd(RT, RA, RB, Rc))
function clause execute (Mulhd(RT, RA, RB, Rc)) = {
  let prod : bits(128) = rGPR(RA) *_s rGPR(RB);
  wGPR(RT, prod[127 .. 64]);
  if Rc == 0b1 then set_overflow_cr0(prod[127 .. 64], SO)
}

union clause ast = Mulhdu : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ _ : bits(1) @ 0b000001001 @ Rc : bits(1)) = Some(Mulhdu(RT, RA, RB, Rc))
function clause execute (Mulhdu(RT, RA, RB, Rc)) = {
  let prod : bits(128) = rGPR(RA) *_u rGPR(RB);
  wGPR(RT, prod[127 .. 64]);
  if Rc == 0b1 then set_overflow_cr0(prod[127 .. 64], SO)
}

union clause ast = Divw : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b111101011 @ Rc : bits(1)) = Some(Divw(RT, RA, RB, OE, Rc))
function clause execute (Divw(RT, RA, RB, OE, Rc)) = {
  let dividend : bits(32) = rGPR(RA)[31 .. 0];
  let divisor : bits(32) = rGPR(RB)[31 .. 0];
  let overflow : bool = divisor == zeros(32) | (dividend == 0x80000000 & divisor == 0xFFFFFFFF);
  let q : bits(32) = if overflow then UndefDiv(dividend, divisor, true) else PPC_Div(dividend, divisor, true);
  let divided : bits(64) = UndefHigh(q, 2) @ q;
  wGPR(RT, divided);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow then xer_so = 0b1;
    set_overflow_cr0(divided, xer_so)
  };
  if OE == 0b1 then set_SO_OV(Bit(overflow))
}

union clause ast = Divwu : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b111001011 @ Rc : bits(1)) = Some(Divwu(RT, RA, RB, OE, Rc))
function clause execute (Divwu(RT, RA, RB, OE, Rc)) = {
  let dividend : bits(32) = rGPR(RA)[31 .. 0];
  let divisor : bits(32) = rGPR(RB)[31 .. 0];
  let overflow : bool = divisor == zeros(32);
  let q : bits(32) = if overflow then UndefDiv(dividend, divisor, false) else PPC_Div(dividend, divisor, false);
  let divided : bits(64) = UndefHigh(q, 3) @ q;
  wGPR(RT, divided);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow then xer_so = 0b1;
    set_overflow_cr0(divided, xer_so)
  };
  if OE == 0b1 then set_SO_OV(Bit(overflow))
}

union clause ast = Divd : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b111101001 @ Rc : bits(1)) = Some(Divd(RT, RA, RB, OE, Rc))
function clause execute (Divd(RT, RA, RB, OE, Rc)) = {
  let dividend : bits(64) = rGPR(RA);
  let divisor : bits(64) = rGPR(RB);
  let overflow : bool = divisor == zeros(64) | (dividend == 0x8000000000000000 & divisor == 0xFFFFFFFFFFFFFFFF);
  let divided : bits(64) = if overflow then UndefDiv(dividend, divisor, true) else PPC_Div(dividend, divisor, true);
  wGPR(RT, divided);
  if OE == 0b1 then set_SO_OV(Bit(overflow));
  if Rc == 0b1 then set_overflow_cr0(divided, SO)
}

union clause ast = Divdu : (bits(5), bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ OE : bits(1) @ 0b111001001 @ Rc : bits(1)) = Some(Divdu(RT, RA, RB, OE, Rc))
function clause execute (Divdu(RT, RA, RB, OE, Rc)) = {
  let dividend : bits(64) = rGPR(RA);
  let divisor : bits(64) = rGPR(RB);
  let overflow : bool = divisor == zeros(64);
  let divided : bits(64) = if overflow then UndefDiv(dividend, divisor, false) else PPC_Div(dividend, divisor, false);
  wGPR(RT, divided);
  if OE == 0b1 then set_SO_OV(Bit(overflow));
  if Rc == 0b1 then set_overflow_cr0(divided, SO)
}

/* Fixed-point compare */

union clause ast = Cmp : (bits(3), bits(1), bits(5), bits(5))
function clause decode (0b011111 @ BF : bits(3) @ _ : bits(1) @ L : bits(1) @ RA : bits(5) @ RB : bits(5) @ 0b0000000000 @ _ : bits(1)) = Some(Cmp(BF, L, RA, RB))
function clause execute (Cmp(BF, L, RA, RB)) = {
  let a : bits(64) = if L == 0b0 then EXTS(rGPR(RA)[31 .. 0]) else rGPR(RA);
  let b : bits(64) = if L == 0b0 then EXTS(rGPR(RB)[31 .. 0]) else rGPR(RB);
  let c : bits(3) = if a <_s b then 0b100 else if a >_s b then 0b010 else 0b001;
  wCRField(BF, c @ SO)
}

union clause ast = Cmpi : (bits(3), bits(1), bits(5), bits(16))
function clause decode (0b001011 @ BF : bits(3) @ _ : bits(1) @ L : bits(1) @ RA : bits(5) @ SI : bits(16)) = Some(Cmpi(BF, L, RA, SI))
function clause execute (Cmpi(BF, L, RA, SI)) = {
  let a : bits(64) = if L == 0b0 then EXTS(rGPR(RA)[31 .. 0]) else rGPR(RA);
  let b : bits(64) = EXTS(SI);
  let c : bits(3) = if a <_s b then 0b100 else if a >_s b then 0b010 else 0b001;
  wCRField(BF, c @ SO)
}

union clause ast = Cmpl : (bits(3), bits(1), bits(5), bits(5))
function clause decode (0b011111 @ BF : bits(3) @ _ : bits(1) @ L : bits(1) @ RA : bits(5) @ RB : bits(5) @ 0b0000100000 @ _ : bits(1)) = Some(Cmpl(BF, L, RA, RB))
function clause execute (Cmpl(BF, L, RA, RB)) = {
  let a : bits(64) = if L == 0b0 then EXTZ(rGPR(RA)[31 .. 0]) else rGPR(RA);
  let b : bits(64) = if L == 0b0 then EXTZ(rGPR(RB)[31 .. 0]) else rGPR(RB);
  let c : bits(3) = if a <_u b then 0b100 else if a >_u b then 0b010 else 0b001;
  wCRField(BF, c @ SO)
}

union clause ast = Cmpli : (bits(3), bits(1), bits(5), bits(16))
function clause decode (0b001010 @ BF : bits(3) @ _ : bits(1) @ L : bits(1) @ RA : bits(5) @ UI : bits(16)) = Some(Cmpli(BF, L, RA, UI))
function clause execute (Cmpli(BF, L, RA, UI)) = {
  let a : bits(64) = if L == 0b0 then EXTZ(rGPR(RA)[31 .. 0]) else rGPR(RA);
  let b : bits(64) = EXTZ(UI);
  let c : bits(3) = if a <_u b then 0b100 else if a >_u b then 0b010 else 0b001;
  wCRField(BF, c @ SO)
}

/* Fixed-point logical */

union clause ast = Andi : (bits(5), bits(5), bits(16))
function clause decode (0b011100 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Andi(RS, RA, UI))
function clause execute (Andi(RS, RA, UI)) = {
  let temp : bits(64) = and_vec(rGPR(RS), EXTZ(UI));
  wGPR(RA, temp);
  set_overflow_cr0(temp, SO)
}

union clause ast = Andis : (bits(5), bits(5), bits(16))
function clause decode (0b011101 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Andis(RS, RA, UI))
function clause execute (Andis(RS, RA, UI)) = {
  let temp : bits(64) = and_vec(rGPR(RS), EXTZ(UI @ 0x0000));
  wGPR(RA, temp);
  set_overflow_cr0(temp, SO)
}

union clause ast = Ori : (bits(5), bits(5), bits(16))
function clause decode (0b011000 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Ori(RS, RA, UI))
function clause execute (Ori(RS, RA, UI)) = wGPR(RA, or_vec(rGPR(RS), EXTZ(UI)))

union clause ast = Oris : (bits(5), bits(5), bits(16))
function clause decode (0b011001 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Oris(RS, RA, UI))
function clause execute (Oris(RS, RA, UI)) = wGPR(RA, or_vec(rGPR(RS), EXTZ(UI @ 0x0000)))

union clause ast = Xori : (bits(5), bits(5), bits(16))
function clause decode (0b011010 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Xori(RS, RA, UI))
function clause execute (Xori(RS, RA, UI)) = wGPR(RA, xor_vec(rGPR(RS), EXTZ(UI)))

union clause ast = Xoris : (bits(5), bits(5), bits(16))
function clause decode (0b011011 @ RS : bits(5) @ RA : bits(5) @ UI : bits(16)) = Some(Xoris(RS, RA, UI))
function clause execute (Xoris(RS, RA, UI)) = wGPR(RA, xor_vec(rGPR(RS), EXTZ(UI @ 0x0000)))

union clause ast = And : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000011100 @ Rc : bits(1)) = Some(And(RS, RA, RB, Rc))
function clause execute (And(RS, RA, RB, Rc)) = {
  let temp : bits(64) = and_vec(rGPR(RS), rGPR(RB));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Andc : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000111100 @ Rc : bits(1)) = Some(Andc(RS, RA, RB, Rc))
function clause execute (Andc(RS, RA, RB, Rc)) = {
  let temp : bits(64) = and_vec(rGPR(RS), not_vec(rGPR(RB)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Or : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0110111100 @ Rc : bits(1)) = Some(Or(RS, RA, RB, Rc))
function clause execute (Or(RS, RA, RB, Rc)) = {
  let temp : bits(64) = or_vec(rGPR(RS), rGPR(RB));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Orc : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0110011100 @ Rc : bits(1)) = Some(Orc(RS, RA, RB, Rc))
function clause execute (Orc(RS, RA, RB, Rc)) = {
  let temp : bits(64) = or_vec(rGPR(RS), not_vec(rGPR(RB)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Xor : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0100111100 @ Rc : bits(1)) = Some(Xor(RS, RA, RB, Rc))
function clause execute (Xor(RS, RA, RB, Rc)) = {
  let temp : bits(64) = xor_vec(rGPR(RS), rGPR(RB));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Nor : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001111100 @ Rc : bits(1)) = Some(Nor(RS, RA, RB, Rc))
function clause execute (Nor(RS, RA, RB, Rc)) = {
  let temp : bits(64) = not_vec(or_vec(rGPR(RS), rGPR(RB)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Nand : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0111011100 @ Rc : bits(1)) = Some(Nand(RS, RA, RB, Rc))
function clause execute (Nand(RS, RA, RB, Rc)) = {
  let temp : bits(64) = not_vec(and_vec(rGPR(RS), rGPR(RB)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Eqv : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0100011100 @ Rc : bits(1)) = Some(Eqv(RS, RA, RB, Rc))
function clause execute (Eqv(RS, RA, RB, Rc)) = {
  let temp : bits(64) = not_vec(xor_vec(rGPR(RS), rGPR(RB)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Extsb : (bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ _ : bits(5) @ 0b1110111010 @ Rc : bits(1)) = Some(Extsb(RS, RA, Rc))
function clause execute (Extsb(RS, RA, Rc)) = {
  let temp : bits(64) = EXTS(rGPR(RS)[7 .. 0]);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Extsh : (bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ _ : bits(5) @ 0b1110011010 @ Rc : bits(1)) = Some(Extsh(RS, RA, Rc))
function clause execute (Extsh(RS, RA, Rc)) = {
  let temp : bits(64) = EXTS(rGPR(RS)[15 .. 0]);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Extsw : (bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ _ : bits(5) @ 0b1111011010 @ Rc : bits(1)) = Some(Extsw(RS, RA, Rc))
function clause execute (Extsw(RS, RA, Rc)) = {
  let temp : bits(64) = EXTS(rGPR(RS)[31 .. 0]);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Cntlzw : (bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ _ : bits(5) @ 0b0000011010 @ Rc : bits(1)) = Some(Cntlzw(RS, RA, Rc))
function clause execute (Cntlzw(RS, RA, Rc)) = {
  let temp : bits(64) = get_slice_int(64, count_leading_zeros(rGPR(RS)[31 .. 0]), 0);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Cntlzd : (bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ _ : bits(5) @ 0b0000111010 @ Rc : bits(1)) = Some(Cntlzd(RS, RA, Rc))
function clause execute (Cntlzd(RS, RA, Rc)) = {
  let temp : bits(64) = get_slice_int(64, count_leading_zeros(rGPR(RS)), 0);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

/* Fixed-point rotate and shift */

union clause ast = Rlwinm : (bits(5), bits(5), bits(5), bits(5), bits(5), bits(1))
function clause decode (0b010101 @ RS : bits(5) @ RA : bits(5) @ SH : bits(5) @ MB : bits(5) @ ME : bits(5) @ Rc : bits(1)) = Some(Rlwinm(RS, RA, SH, MB, ME, Rc))
function clause execute (Rlwinm(RS, RA, SH, MB, ME, Rc)) = {
  let r : bits(64) = ROTL32(rGPR(RS)[31 .. 0], unsigned(SH));
  let m : bits(64) = MASK(unsigned(MB) + 32, unsigned(ME) + 32);
  let temp : bits(64) = and_vec(r, m);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rlwimi : (bits(5), bits(5), bits(5), bits(5), bits(5), bits(1))
function clause decode (0b010100 @ RS : bits(5) @ RA : bits(5) @ SH : bits(5) @ MB : bits(5) @ ME : bits(5) @ Rc : bits(1)) = Some(Rlwimi(RS, RA, SH, MB, ME, Rc))
function clause execute (Rlwimi(RS, RA, SH, MB, ME, Rc)) = {
  let r : bits(64) = ROTL32(rGPR(RS)[31 .. 0], unsigned(SH));
  let m : bits(64) = MASK(unsigned(MB) + 32, unsigned(ME) + 32);
  let temp : bits(64) = or_vec(and_vec(r, m), and_vec(rGPR(RA), not_vec(m)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rlwnm : (bits(5), bits(5), bits(5), bits(5), bits(5), bits(1))
function clause decode (0b010111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ MB : bits(5) @ ME : bits(5) @ Rc : bits(1)) = Some(Rlwnm(RS, RA, RB, MB, ME, Rc))
function clause execute (Rlwnm(RS, RA, RB, MB, ME, Rc)) = {
  let r : bits(64) = ROTL32R(rGPR(RS)[31 .. 0], rGPR(RB)[4 .. 0]);
  let m : bits(64) = MASK(unsigned(MB) + 32, unsigned(ME) + 32);
  let temp : bits(64) = and_vec(r, m);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rldicl : (bits(5), bits(5), bits(6), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ shlo : bits(5) @ mb : bits(6) @ 0b000 @ shhi : bits(1) @ Rc : bits(1)) = Some(Rldicl(RS, RA, shhi @ shlo, mb, Rc))
function clause execute (Rldicl(RS, RA, sh, mb, Rc)) = {
  let r : bits(64) = ROTL(rGPR(RS), unsigned(sh));
  let b : bits(6) = mb[0 .. 0] @ mb[5 .. 1];
  let m : bits(64) = MASK(unsigned(b), 63);
  let temp : bits(64) = and_vec(r, m);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rldicr : (bits(5), bits(5), bits(6), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ shlo : bits(5) @ me : bits(6) @ 0b001 @ shhi : bits(1) @ Rc : bits(1)) = Some(Rldicr(RS, RA, shhi @ shlo, me, Rc))
function clause execute (Rldicr(RS, RA, sh, me, Rc)) = {
  let r : bits(64) = ROTL(rGPR(RS), unsigned(sh));
  let e : bits(6) = me[0 .. 0] @ me[5 .. 1];
  let m : bits(64) = MASK(0, unsigned(e));
  let temp : bits(64) = and_vec(r, m);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rldic : (bits(5), bits(5), bits(6), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ shlo : bits(5) @ mb : bits(6) @ 0b010 @ shhi : bits(1) @ Rc : bits(1)) = Some(Rldic(RS, RA, shhi @ shlo, mb, Rc))
function clause execute (Rldic(RS, RA, sh, mb, Rc)) = {
  let r : bits(64) = ROTL(rGPR(RS), unsigned(sh));
  let b : bits(6) = mb[0 .. 0] @ mb[5 .. 1];
  let m : bits(64) = MASK(unsigned(b), 63 - unsigned(sh));
  let temp : bits(64) = and_vec(r, m);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rldimi : (bits(5), bits(5), bits(6), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ shlo : bits(5) @ mb : bits(6) @ 0b011 @ shhi : bits(1) @ Rc : bits(1)) = Some(Rldimi(RS, RA, shhi @ shlo, mb, Rc))
function clause execute (Rldimi(RS, RA, sh, mb, Rc)) = {
  let r : bits(64) = ROTL(rGPR(RS), unsigned(sh));
  let b : bits(6) = mb[0 .. 0] @ mb[5 .. 1];
  let m : bits(64) = MASK(unsigned(b), 63 - unsigned(sh));
  let temp : bits(64) = or_vec(and_vec(r, m), and_vec(rGPR(RA), not_vec(m)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Slw : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000011000 @ Rc : bits(1)) = Some(Slw(RS, RA, RB, Rc))
function clause execute (Slw(RS, RA, RB, Rc)) = {
  let n : bits(6) = rGPR(RB)[5 .. 0];
  let temp : bits(64) = if n[5] == bitzero then EXTZ(shift_bits_left(rGPR(RS)[31 .. 0], n[4 .. 0])) else zeros(64);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Srw : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000011000 @ Rc : bits(1)) = Some(Srw(RS, RA, RB, Rc))
function clause execute (Srw(RS, RA, RB, Rc)) = {
  let n : bits(6) = rGPR(RB)[5 .. 0];
  let temp : bits(64) = if n[5] == bitzero then EXTZ(shift_bits_right(rGPR(RS)[31 .. 0], n[4 .. 0])) else zeros(64);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Srawi : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ SH : bits(5) @ 0b1100111000 @ Rc : bits(1)) = Some(Srawi(RS, RA, SH, Rc))
function clause execute (Srawi(RS, RA, SH, Rc)) = {
  let n = unsigned(SH);
  let r : bits(64) = ROTL32(rGPR(RS)[31 .. 0], 64 - n);
  let m : bits(64) = MASK(n + 32, 63);
  let s : bits(1) = rGPR(RS)[31 .. 31];
  let temp : bits(64) = or_vec(and_vec(r, m), and_vec(replicate_bits(s, 64), not_vec(m)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO);
  CA = if n > 0 then and_vec(s, Bit(and_vec(r, not_vec(m)) != zeros(64))) else 0b0
}

union clause ast = Sraw : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100011000 @ Rc : bits(1)) = Some(Sraw(RS, RA, RB, Rc))
function clause execute (Sraw(RS, RA, RB, Rc)) = {
  let n : bits(6) = rGPR(RB)[5 .. 0];
  let x : bits(32) = rGPR(RS)[31 .. 0];
  let s : bits(1) = x[31 .. 31];
  let sh : bits(32) = if n[5] == bitzero then shift_bits_right_arith(x, n[4 .. 0]) else replicate_bits(s, 32);
  let lost : bits(32) = if n[5] == bitzero then and_vec(x, not_vec(shift_bits_left(sail_ones(32), n[4 .. 0]))) else x;
  let temp : bits(64) = EXTS(sh);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO);
  CA = and_vec(s, Bit(lost != zeros(32)))
}

union clause ast = Sld : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000011011 @ Rc : bits(1)) = Some(Sld(RS, RA, RB, Rc))
function clause execute (Sld(RS, RA, RB, Rc)) = {
  let n : bits(7) = rGPR(RB)[6 .. 0];
  let temp : bits(64) = if n[6] == bitzero then shift_bits_left(rGPR(RS), n[5 .. 0]) else zeros(64);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Srd : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000011011 @ Rc : bits(1)) = Some(Srd(RS, RA, RB, Rc))
function clause execute (Srd(RS, RA, RB, Rc)) = {
  let n : bits(7) = rGPR(RB)[6 .. 0];
  let temp : bits(64) = if n[6] == bitzero then shift_bits_right(rGPR(RS), n[5 .. 0]) else zeros(64);
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Srad : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100011010 @ Rc : bits(1)) = Some(Srad(RS, RA, RB, Rc))
function clause execute (Srad(RS, RA, RB, Rc)) = {
  let n : bits(7) = rGPR(RB)[6 .. 0];
  let x : bits(64) = rGPR(RS);
  let s : bits(1) = x[63 .. 63];
  let temp : bits(64) = if n[6] == bitzero then shift_bits_right_arith(x, n[5 .. 0]) else replicate_bits(s, 64);
  let lost : bits(64) = if n[6] == bitzero then and_vec(x, not_vec(shift_bits_left(sail_ones(64), n[5 .. 0]))) else x;
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO);
  CA = and_vec(s, Bit(lost != zeros(64)))
}

union clause ast = Sradi : (bits(5), bits(5), bits(6), bits(1))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ shlo : bits(5) @ 0b110011101 @ shhi : bits(1) @ Rc : bits(1)) = Some(Sradi(RS, RA, shhi @ shlo, Rc))
function clause execute (Sradi(RS, RA, sh, Rc)) = {
  let n = unsigned(sh);
  let r : bits(64) = ROTL(rGPR(RS), 64 - n);
  let m : bits(64) = MASK(n, 63);
  let s : bits(1) = rGPR(RS)[63 .. 63];
  let temp : bits(64) = or_vec(and_vec(r, m), and_vec(replicate_bits(s, 64), not_vec(m)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO);
  CA = if n > 0 then and_vec(s, Bit(and_vec(r, not_vec(m)) != zeros(64))) else 0b0
}

/* Moves to and from special registers */

union clause ast = Mfspr : (bits(5), bits(10))
function clause decode (0b011111 @ RT : bits(5) @ spr : bits(10) @ 0b0101010011 @ _ : bits(1)) = Some(Mfspr(RT, spr))
function clause execute (Mfspr(RT, spr)) = {
  let n : bits(10) = spr[4 .. 0] @ spr[9 .. 5];
  if n == 0b0000000001 then wGPR(RT, rXER())
  else if n == 0b0000001000 then wGPR(RT, LR)
  else if n == 0b0000001001 then wGPR(RT, CTR)
  else if Impl64 == 0b0 & n[9 .. 3] == 0b1110010 then wGPR(RT, EXTZ(rGQR(n[2 .. 0])))
  else if Impl64 == 0b0 & n == 0b1110011000 then wGPR(RT, EXTZ(HID2))
  else if HasVMX == 0b1 & n == 0b0100000000 then wGPR(RT, EXTZ(VRSAVE))
  else if n == 0b0100001100 then wGPR(RT, if Impl64 == 0b1 then TimeBase() else EXTZ(TimeBase()[31 .. 0]))
  else if n == 0b0100001101 then wGPR(RT, EXTZ(TimeBase()[63 .. 32]))
  else if Impl64 == 0b0 then SupMfspr(RT, spr[4 .. 0] @ spr[9 .. 5])
  else throw(Error_Undefined())
}

union clause ast = Mtspr : (bits(5), bits(10))
function clause decode (0b011111 @ RS : bits(5) @ spr : bits(10) @ 0b0111010011 @ _ : bits(1)) = Some(Mtspr(RS, spr))
function clause execute (Mtspr(RS, spr)) = {
  let n : bits(10) = spr[4 .. 0] @ spr[9 .. 5];
  if n == 0b0000000001 then wXER(rGPR(RS))
  else if n == 0b0000001000 then LR = rGPR(RS)
  else if n == 0b0000001001 then CTR = rGPR(RS)
  else if Impl64 == 0b0 & n[9 .. 3] == 0b1110010 then wGQR(n[2 .. 0], rGPR(RS)[31 .. 0])
  else if Impl64 == 0b0 & n == 0b1110011000 then
    HID2 = or_vec(and_vec(rGPR(RS)[31 .. 0], 0xF0FF0000), and_vec(HID2, 0x0F000000))
  else if HasVMX == 0b1 & n == 0b0100000000 then VRSAVE = rGPR(RS)[31 .. 0]
  else if Impl64 == 0b0 then SupMtspr(RS, spr[4 .. 0] @ spr[9 .. 5])
  else throw(Error_Undefined())
}

union clause ast = Mfcr : bits(5)
function clause decode (0b011111 @ RT : bits(5) @ 0b0 @ _ : bits(9) @ 0b0000010011 @ _ : bits(1)) = Some(Mfcr(RT))
function clause execute (Mfcr(RT)) = MfcrAll(RT)

union clause ast = Mtcrf : (bits(5), bits(8))
function clause decode (0b011111 @ RS : bits(5) @ 0b0 @ FXM : bits(8) @ _ : bits(1) @ 0b0010010000 @ _ : bits(1)) = Some(Mtcrf(RS, FXM))
function clause execute (Mtcrf(RS, FXM)) = MtcrfAll(RS, FXM)

/* Extended add and subtract */

union clause ast = Addme : (bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ _ : bits(5) @ OE : bits(1) @ 0b011101010 @ Rc : bits(1)) = Some(Addme(RT, RA, OE, Rc))
function clause execute (Addme(RT, RA, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(rGPR(RA), sail_ones(64), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Subfme : (bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ _ : bits(5) @ OE : bits(1) @ 0b011101000 @ Rc : bits(1)) = Some(Subfme(RT, RA, OE, Rc))
function clause execute (Subfme(RT, RA, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(not_vec(rGPR(RA)), sail_ones(64), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Addze : (bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ _ : bits(5) @ OE : bits(1) @ 0b011001010 @ Rc : bits(1)) = Some(Addze(RT, RA, OE, Rc))
function clause execute (Addze(RT, RA, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(rGPR(RA), zeros(64), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

union clause ast = Subfze : (bits(5), bits(5), bits(1), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ _ : bits(5) @ OE : bits(1) @ 0b011001000 @ Rc : bits(1)) = Some(Subfze(RT, RA, OE, Rc))
function clause execute (Subfze(RT, RA, OE, Rc)) = {
  let (temp, overflow, carry) = AddFlags(not_vec(rGPR(RA)), zeros(64), CA);
  wGPR(RT, temp);
  if Rc == 0b1 then {
    var xer_so : bits(1) = SO;
    if OE == 0b1 & overflow == 0b1 then xer_so = overflow;
    set_overflow_cr0(temp, xer_so)
  };
  CA = carry;
  if OE == 0b1 then set_SO_OV(overflow)
}

/* Update-indexed loads and stores */

union clause ast = Lhzux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0100110111 @ _ : bits(1)) = Some(Lhzux(RT, RA, RB))
function clause execute (Lhzux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 2);
  wGPR(RA, ea);
  wGPR(RT, EXTZ(v))
}

union clause ast = Lhaux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101110111 @ _ : bits(1)) = Some(Lhaux(RT, RA, RB))
function clause execute (Lhaux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 2);
  wGPR(RA, ea);
  wGPR(RT, EXTS(v))
}

union clause ast = Lwaux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0101110101 @ _ : bits(1)) = Some(Lwaux(RT, RA, RB))
function clause execute (Lwaux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 4);
  wGPR(RA, ea);
  wGPR(RT, EXTS(v))
}

union clause ast = Ldux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000110101 @ _ : bits(1)) = Some(Ldux(RT, RA, RB))
function clause execute (Ldux(RT, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  let v = MEMr(ea, 8);
  wGPR(RA, ea);
  wGPR(RT, v)
}

union clause ast = Sthux : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0110110111 @ _ : bits(1)) = Some(Sthux(RS, RA, RB))
function clause execute (Sthux(RS, RA, RB)) = {
  let ea = EA(add_bits(rGPR(RA), rGPR(RB)));
  MEMw(ea, 2, rGPR(RS)[15 .. 0]);
  wGPR(RA, ea)
}

/* Byte-reversed loads and stores */

union clause ast = Lhbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1100010110 @ _ : bits(1)) = Some(Lhbrx(RT, RA, RB))
function clause execute (Lhbrx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let d : bits(16) = MEMr(ea, 2);
  wGPR(RT, EXTZ(d[7 .. 0] @ d[15 .. 8]))
}

union clause ast = Lwbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000010110 @ _ : bits(1)) = Some(Lwbrx(RT, RA, RB))
function clause execute (Lwbrx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let d : bits(32) = MEMr(ea, 4);
  wGPR(RT, EXTZ(d[7 .. 0] @ d[15 .. 8] @ d[23 .. 16] @ d[31 .. 24]))
}

union clause ast = Ldbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1000010100 @ _ : bits(1)) = Some(Ldbrx(RT, RA, RB))
function clause execute (Ldbrx(RT, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let d : bits(64) = MEMr(ea, 8);
  wGPR(RT, d[7 .. 0] @ d[15 .. 8] @ d[23 .. 16] @ d[31 .. 24] @ d[39 .. 32] @ d[47 .. 40] @ d[55 .. 48] @ d[63 .. 56])
}

union clause ast = Sthbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1110010110 @ _ : bits(1)) = Some(Sthbrx(RS, RA, RB))
function clause execute (Sthbrx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let s : bits(64) = rGPR(RS);
  MEMw(ea, 2, s[7 .. 0] @ s[15 .. 8])
}

union clause ast = Stwbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010010110 @ _ : bits(1)) = Some(Stwbrx(RS, RA, RB))
function clause execute (Stwbrx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let s : bits(64) = rGPR(RS);
  MEMw(ea, 4, s[7 .. 0] @ s[15 .. 8] @ s[23 .. 16] @ s[31 .. 24])
}

union clause ast = Stdbrx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1010010100 @ _ : bits(1)) = Some(Stdbrx(RS, RA, RB))
function clause execute (Stdbrx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let s : bits(64) = rGPR(RS);
  MEMw(ea, 8, s[7 .. 0] @ s[15 .. 8] @ s[23 .. 16] @ s[31 .. 24] @ s[39 .. 32] @ s[47 .. 40] @ s[55 .. 48] @ s[63 .. 56])
}

/* Load and store multiple, string immediate */

union clause ast = Lmw : (bits(5), bits(5), bits(16))
function clause decode (0b101110 @ RT : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Lmw(RT, RA, D))
function clause execute (Lmw(RT, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = add_bits(b, EXTS(D));
  foreach (r from unsigned(RT) to 31) {
    let v = MEMr(EA(add_bits(ea, get_slice_int(64, 4 * (r - unsigned(RT)), 0))), 4);
    wGPR(get_slice_int(5, r, 0), EXTZ(v))
  }
}

union clause ast = Stmw : (bits(5), bits(5), bits(16))
function clause decode (0b101111 @ RS : bits(5) @ RA : bits(5) @ D : bits(16)) = Some(Stmw(RS, RA, D))
function clause execute (Stmw(RS, RA, D)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = add_bits(b, EXTS(D));
  foreach (r from unsigned(RS) to 31) {
    MEMw(EA(add_bits(ea, get_slice_int(64, 4 * (r - unsigned(RS)), 0))), 4, rGPR(get_slice_int(5, r, 0))[31 .. 0])
  }
}

union clause ast = Lswi : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ NB : bits(5) @ 0b1001010101 @ _ : bits(1)) = Some(Lswi(RT, RA, NB))
function clause execute (Lswi(RT, RA, NB)) = {
  let ea : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let n : int = if NB == 0b00000 then 32 else unsigned(NB);
  foreach (k from 0 to (n - 1) by 4) {
    let b0 : bits(8) = MEMr(EA(add_bits(ea, get_slice_int(64, k, 0))), 1);
    let b1 : bits(8) = if k + 1 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 1, 0))), 1) else 0x00;
    let b2 : bits(8) = if k + 2 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 2, 0))), 1) else 0x00;
    let b3 : bits(8) = if k + 3 < n then MEMr(EA(add_bits(ea, get_slice_int(64, k + 3, 0))), 1) else 0x00;
    wGPR(get_slice_int(5, unsigned(RT) + tdiv_int(k, 4), 0), EXTZ(b0 @ b1 @ b2 @ b3))
  }
}

union clause ast = Stswi : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ NB : bits(5) @ 0b1011010101 @ _ : bits(1)) = Some(Stswi(RS, RA, NB))
function clause execute (Stswi(RS, RA, NB)) = {
  let ea : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let n : int = if NB == 0b00000 then 32 else unsigned(NB);
  foreach (k from 0 to (n - 1)) {
    let w : bits(64) = rGPR(get_slice_int(5, unsigned(RS) + tdiv_int(k, 4), 0));
    let sh : int = 24 - 8 * tmod_int(k, 4);
    MEMw(EA(add_bits(ea, get_slice_int(64, k, 0))), 1, slice(w, sh, 8))
  }
}

/* Load and reserve, store conditional */

union clause ast = Lwarx : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000010100 @ EH : bits(1)) = Some(Lwarx(RT, RA, RB, EH))
function clause execute (Lwarx(RT, RA, RB, EH)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, EXTZ(MEMr_reserve(ea, 4)))
}

union clause ast = Stwcx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0010010110 @ 0b1) = Some(Stwcx(RS, RA, RB))
function clause execute (Stwcx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let status : bits(1) = MEMw_conditional(ea, 4, rGPR(RS)[31 .. 0]);
  wCRField(0b000, 0b00 @ status @ SO)
}

union clause ast = Ldarx : (bits(5), bits(5), bits(5), bits(1))
function clause decode (0b011111 @ RT : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001010100 @ EH : bits(1)) = Some(Ldarx(RT, RA, RB, EH))
function clause execute (Ldarx(RT, RA, RB, EH)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  wGPR(RT, MEMr_reserve(ea, 8))
}

union clause ast = Stdcx : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011010110 @ 0b1) = Some(Stdcx(RS, RA, RB))
function clause execute (Stdcx(RS, RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let ea = EA(add_bits(b, rGPR(RB)));
  let status : bits(1) = MEMw_conditional(ea, 8, rGPR(RS));
  wCRField(0b000, 0b00 @ status @ SO)
}

/* Condition register and XER moves */

union clause ast = Mcrxr : bits(3)
function clause decode (0b011111 @ BF : bits(3) @ _ : bits(2) @ _ : bits(5) @ _ : bits(5) @ 0b1000000000 @ _ : bits(1)) = Some(Mcrxr(BF))
function clause execute (Mcrxr(BF)) = {
  wCRField(BF, SO @ OV @ CA @ 0b0);
  SO = 0b0;
  OV = 0b0;
  CA = 0b0
}

union clause ast = Mtocrf : (bits(5), bits(8))
function clause decode (0b011111 @ RS : bits(5) @ 0b1 @ FXM : bits(8) @ _ : bits(1) @ 0b0010010000 @ _ : bits(1)) = Some(Mtocrf(RS, FXM))
function clause execute (Mtocrf(RS, FXM)) = {
  let v : bits(32) = rGPR(RS)[31 .. 0];
  if Impl64 == 0b0 then MtcrfAll(RS, FXM)
  else if FXM == 0x80 then wCRField(0b000, v[31 .. 28])
  else if FXM == 0x40 then wCRField(0b001, v[27 .. 24])
  else if FXM == 0x20 then wCRField(0b010, v[23 .. 20])
  else if FXM == 0x10 then wCRField(0b011, v[19 .. 16])
  else if FXM == 0x08 then wCRField(0b100, v[15 .. 12])
  else if FXM == 0x04 then wCRField(0b101, v[11 .. 8])
  else if FXM == 0x02 then wCRField(0b110, v[7 .. 4])
  else if FXM == 0x01 then wCRField(0b111, v[3 .. 0])
  else throw(Error_Undefined())
}

union clause ast = Mfocrf : (bits(5), bits(8))
function clause decode (0b011111 @ RT : bits(5) @ 0b1 @ FXM : bits(8) @ _ : bits(1) @ 0b0000010011 @ _ : bits(1)) = Some(Mfocrf(RT, FXM))
function clause execute (Mfocrf(RT, FXM)) = {
  let c : bits(32) = rCRAll();
  if Impl64 == 0b0 then MfcrAll(RT)
  else if FXM == 0x80 then wGPR(RT, EXTZ(c[31 .. 28] @ zeros(28)))
  else if FXM == 0x40 then wGPR(RT, EXTZ(c[27 .. 24] @ zeros(24)))
  else if FXM == 0x20 then wGPR(RT, EXTZ(c[23 .. 20] @ zeros(20)))
  else if FXM == 0x10 then wGPR(RT, EXTZ(c[19 .. 16] @ zeros(16)))
  else if FXM == 0x08 then wGPR(RT, EXTZ(c[15 .. 12] @ zeros(12)))
  else if FXM == 0x04 then wGPR(RT, EXTZ(c[11 .. 8] @ zeros(8)))
  else if FXM == 0x02 then wGPR(RT, EXTZ(c[7 .. 4] @ zeros(4)))
  else if FXM == 0x01 then wGPR(RT, EXTZ(c[3 .. 0]))
  else throw(Error_Undefined())
}

/* Rotate doubleword by register */

union clause ast = Rldcl : (bits(5), bits(5), bits(5), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ mb : bits(6) @ 0b1000 @ Rc : bits(1)) = Some(Rldcl(RS, RA, RB, mb, Rc))
function clause execute (Rldcl(RS, RA, RB, mb, Rc)) = {
  let r : bits(64) = ROTLR(rGPR(RS), rGPR(RB)[5 .. 0]);
  let b : bits(6) = mb[0 .. 0] @ mb[5 .. 1];
  let temp : bits(64) = and_vec(r, MASK(unsigned(b), 63));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

union clause ast = Rldcr : (bits(5), bits(5), bits(5), bits(6), bits(1))
function clause decode (0b011110 @ RS : bits(5) @ RA : bits(5) @ RB : bits(5) @ me : bits(6) @ 0b1001 @ Rc : bits(1)) = Some(Rldcr(RS, RA, RB, me, Rc))
function clause execute (Rldcr(RS, RA, RB, me, Rc)) = {
  let r : bits(64) = ROTLR(rGPR(RS), rGPR(RB)[5 .. 0]);
  let e : bits(6) = me[0 .. 0] @ me[5 .. 1];
  let temp : bits(64) = and_vec(r, MASK(0, unsigned(e)));
  wGPR(RA, temp);
  if Rc == 0b1 then set_overflow_cr0(temp, SO)
}

/* Storage control */

union clause ast = Sync : bits(2)
function clause decode (0b011111 @ _ : bits(3) @ L : bits(2) @ _ : bits(5) @ _ : bits(5) @ 0b1001010110 @ _ : bits(1)) = Some(Sync(L))
function clause execute (Sync(L)) = if L == 0b01 then LW_Sync() else H_Sync()

union clause ast = Dcbf : (bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0001010110 @ _ : bits(1)) = Some(Dcbf(RA, RB))
function clause execute (Dcbf(RA, RB)) = ()

union clause ast = Dcbst : (bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0000110110 @ _ : bits(1)) = Some(Dcbst(RA, RB))
function clause execute (Dcbst(RA, RB)) = ()

union clause ast = Dcbt : (bits(5), bits(5), bits(5))
function clause decode (0b011111 @ TH : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0100010110 @ _ : bits(1)) = Some(Dcbt(TH, RA, RB))
function clause execute (Dcbt(TH, RA, RB)) = ()

union clause ast = Dcbtst : (bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b0011110110 @ _ : bits(1)) = Some(Dcbtst(RA, RB))
function clause execute (Dcbtst(RA, RB)) = ()

union clause ast = Icbi : (bits(5), bits(5))
function clause decode (0b011111 @ _ : bits(5) @ RA : bits(5) @ RB : bits(5) @ 0b1111010110 @ _ : bits(1)) = Some(Icbi(RA, RB))
/* icbi tells the guest layer the block's code may have changed; a user
   program has no guest layer to tell (the cut's SupOp is then a no-op). */
function clause execute (Icbi(RA, RB)) = {
  let b : bits(64) = if RA == 0b00000 then zeros(64) else rGPR(RA);
  let _ = SupOp(7, EA(add_bits(b, rGPR(RB))));
  ()
}

/* Decode and execute one word (relift's driver, not part of the model). */

val ppc_run : option(ast) -> unit
function ppc_run(x) = match x {
  Some(a) => execute(a),
  None() => throw(Error_Undefined())
}