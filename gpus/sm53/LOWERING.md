# Maxwell lowering table

Written by `RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering`
from `src/lower/table.rs`; do not edit by hand. Each Maxwell form is
lowered to exactly one SM86 form, handled as a pseudo-instruction,
split between the two by case, or a stop. A form is lowered only
with evidence that both behave the same in every case it lowers;
the cases the evidence does not cover stop with their own reason.

The lowering builds the translator's instruction of the SM86 form
directly, as the SM86 decoder gives it (no SM86 word is encoded), so
an exact row rests on three things: what the Maxwell form does
(Ryujinx's emitter, and envydis's operands on every census word);
that the built instruction has the same operands and modifiers,
which `tests/lowering.rs` pins as text in nvdisasm's spelling of the
SM86 form (each text was checked against nvdisasm when the lowering
still encoded SM86 words); and what the translator does with that
instruction, which the SM86 known answers (`gpus/sm86/kat`, an RTX
3090) pin. A pseudo row rests on the first and on the translator's
handling in `relift_gpu_nv::translate::pseudo`.

| form | row | to | evidence or reason |
|---|---|---|---|
| AL2P | stop | | no semantic check yet |
| ALD | exact | ALD | same fields (offset, vertex register, size, .P, .O); Ryujinx's Ald and the SM86 translator read the same attribute map (generic 0x80 to 0x27c, position 0x70, vertex id 0x2fc as VertexIndex, instance id 0x2f8 as InstanceIndex - BaseInstance); a register in the address stops; operands equal envydis on every census word |
| AST | exact | AST | same fields (offset, data register, vertex register, size, .P); Ryujinx's Ast and the SM86 translator write the same attribute map as for ALD; a register in the address stops. Operands equal envydis on every census word |
| ATOM | stop | | no semantic check yet |
| ATOM_CAS | stop | | no semantic check yet |
| ATOMS | stop | | no semantic check yet |
| ATOMS_CAS | stop | | no semantic check yet |
| B2R | stop | | no semantic check yet |
| BAR | stop | | no semantic check yet |
| BFE R | pseudo | BFE | SM86 has no BFE (it has SGXT and BMSK): a translator pseudo-instruction of Ryujinx's Bfe, whose control word has the start in bits 0 to 7 and the length in bits 8 to 15, .BREV reversing the source first, .S32 sign extending, and a length of 0 giving 0. INFERRED from Ryujinx and the census programs' use, not run on hardware: the case of a field reaching past bit 31 takes the sign for a signed read. The condition code stops |
| BFE I | pseudo | BFE | SM86 has no BFE (it has SGXT and BMSK): a translator pseudo-instruction of Ryujinx's Bfe, whose control word has the start in bits 0 to 7 and the length in bits 8 to 15, .BREV reversing the source first, .S32 sign extending, and a length of 0 giving 0. INFERRED from Ryujinx and the census programs' use, not run on hardware: the case of a field reaching past bit 31 takes the sign for a signed read. The condition code stops |
| BFE C | pseudo | BFE | SM86 has no BFE (it has SGXT and BMSK): a translator pseudo-instruction of Ryujinx's Bfe, whose control word has the start in bits 0 to 7 and the length in bits 8 to 15, .BREV reversing the source first, .S32 sign extending, and a length of 0 giving 0. INFERRED from Ryujinx and the census programs' use, not run on hardware: the case of a field reaching past bit 31 takes the sign for a signed read. The condition code stops |
| BFI R | pseudo | BFI | SM86 has no BFI: a translator pseudo-instruction of Ryujinx's Bfi (the base C with the low length bits of A put at the start; start and length from the control word as BFE). INFERRED from Ryujinx, not run on hardware. The condition code stops |
| BFI I | pseudo | BFI | SM86 has no BFI: a translator pseudo-instruction of Ryujinx's Bfi (the base C with the low length bits of A put at the start; start and length from the control word as BFE). INFERRED from Ryujinx, not run on hardware. The condition code stops |
| BFI C | pseudo | BFI | SM86 has no BFI: a translator pseudo-instruction of Ryujinx's Bfi (the base C with the low length bits of A put at the start; start and length from the control word as BFE). INFERRED from Ryujinx, not run on hardware. The condition code stops |
| BFI RC | pseudo | BFI | SM86 has no BFI: a translator pseudo-instruction of Ryujinx's Bfi (the base C with the low length bits of A put at the start; start and length from the control word as BFE). INFERRED from Ryujinx, not run on hardware. The condition code stops |
| BPT | stop | | no semantic check yet |
| BRA | exact | BRA | Ryujinx's Bra branches to the same instruction under the guard; the target keeps its instruction (word k is Maxwell instruction k); a condition code test other than NEU and .CA, .LMT, .U stop. The NEU case is INFERRED, NOT EXACT: it branches where the last ISET or FSET that wrote the code gave a result that is not zero (the zero flag, negated; the census programs use no other test, always after such a write, which the control-flow pass checks); the lowering keeps that flag in a free predicate, as the carry. No known answer has run it on a Maxwell part. Synthetic programs translate whole (tests/flow.rs) |
| BRK | exact | BRA | for one thread a pop is a jump to the entry it pops (a BRK unwinds the SSY entries above its PBK, as Ryujinx's decoder does); Ryujinx emits a branch when the pop has one target, and the control-flow pass lowers only those, under the same guard. A pop with more than one target or none and a condition code test stop (tests/flow.rs) |
| BRX | exact | BRX | Ryujinx's Brx jumps to the address after the instruction plus the offset plus the register, which comes from the table of constant bank 1; the SM86 translator's BRX is the same jump with the cases at Maxwell's addresses (BRX.MAXWELL; a jump to a bundle's start runs its first instruction). The cases are exact: the words of the bank window the program's key covers (the table of the clamp, scale, load form, else every nonzero window word that is a code address), so a bank that differs is another program, and a table entry that is no instruction, a table past the window, a guard, a condition code test, .CA, .LMT and a program without its bank stop. The bank window is the first 0x100 bytes of the bank, after the code at the next 0x100 (the scan's layout rule, which the key checks at run time) |
| CAL | stop | | subroutine call or return: the SM86 translator inlines CALL.REL through a return address register Maxwell does not have |
| CCTL | stop | | no semantic check yet |
| CCTLL | stop | | no semantic check yet |
| CCTLT | stop | | no semantic check yet |
| CONT | stop | | PCNT and CONT: no program of the census uses them |
| CSET | stop | | no semantic check yet |
| CSETP | stop | | no semantic check yet |
| CS2R | stop | | no semantic check yet |
| DADD R | stop | | no semantic check yet |
| DADD I | stop | | no semantic check yet |
| DADD C | stop | | no semantic check yet |
| DEPBAR | exact | NOP | a scoreboard wait orders nothing a SPIR-V invocation can see: Ryujinx's Depbar emits nothing, as the SM86 translator does for DEPBAR |
| DFMA R | stop | | no semantic check yet |
| DFMA I | stop | | no semantic check yet |
| DFMA C | stop | | no semantic check yet |
| DFMA RC | stop | | no semantic check yet |
| DMNMX R | stop | | no semantic check yet |
| DMNMX I | stop | | no semantic check yet |
| DMNMX C | stop | | no semantic check yet |
| DMUL R | stop | | no semantic check yet |
| DMUL I | stop | | no semantic check yet |
| DMUL C | stop | | no semantic check yet |
| DSET R | stop | | no semantic check yet |
| DSET I | stop | | no semantic check yet |
| DSET C | stop | | no semantic check yet |
| DSETP R | stop | | no semantic check yet |
| DSETP I | stop | | no semantic check yet |
| DSETP C | stop | | no semantic check yet |
| EXIT | exact | EXIT | Ryujinx's Exit returns under the guard and the SM86 translator's EXIT writes the fragment outputs of the SPH and returns (Ryujinx does the same at its return); .KEEPREFCOUNT stops. The test FCSM_TR (28) lowers to NOP: Ryujinx emits no exit for a test other than T, and every vertex program of a retail census game opens with an unguarded EXIT.FCSM_TR before its real code, which can only be a position-only pre-pass the console's GPU runs, not the draw. No known answer has run it on hardware; every other test stops |
| F2F R | exact | FRND | F2F.F32.F32 with an integer rounding (nearest even, floor, ceiling, toward zero) is SM86 FRND with the same rounding, .FTZ and operand .NEG and .ABS (frnd known answers); Ryujinx's F2f rounds the same way. Conversions between formats, F32 to F32 without an integer rounding, .SAT and the condition code stop. Operands equal envydis on every census word |
| F2F I | exact | FRND | F2F.F32.F32 with an integer rounding (nearest even, floor, ceiling, toward zero) is SM86 FRND with the same rounding, .FTZ and operand .NEG and .ABS (frnd known answers); Ryujinx's F2f rounds the same way. Conversions between formats, F32 to F32 without an integer rounding, .SAT and the condition code stop. Operands equal envydis on every census word |
| F2F C | exact | FRND | F2F.F32.F32 with an integer rounding (nearest even, floor, ceiling, toward zero) is SM86 FRND with the same rounding, .FTZ and operand .NEG and .ABS (frnd known answers); Ryujinx's F2f rounds the same way. Conversions between formats, F32 to F32 without an integer rounding, .SAT and the condition code stop. Operands equal envydis on every census word |
| F2I R | exact | F2I | same destination sizes and signedness, rounding (nearest even, floor, ceiling, toward zero), .FTZ and operand .NEG and .ABS; out of range values saturate on both (f2i known answers). A NaN gives 0: the SM86 word sets .NTZ, which ptxas adds for PTX's cvt (NaN to 0) on SM70 and later, while Maxwell's F2I has no such bit (envydis, Mesa NAK's SM50 encoder) and is taken to give 0 itself (inferred, s2-console-questions). F16 and F64 sources and the condition code stop. Operands equal envydis on every census word |
| F2I I | exact | F2I | same destination sizes and signedness, rounding (nearest even, floor, ceiling, toward zero), .FTZ and operand .NEG and .ABS; out of range values saturate on both (f2i known answers). A NaN gives 0: the SM86 word sets .NTZ, which ptxas adds for PTX's cvt (NaN to 0) on SM70 and later, while Maxwell's F2I has no such bit (envydis, Mesa NAK's SM50 encoder) and is taken to give 0 itself (inferred, s2-console-questions). F16 and F64 sources and the condition code stop. Operands equal envydis on every census word |
| F2I C | exact | F2I | same destination sizes and signedness, rounding (nearest even, floor, ceiling, toward zero), .FTZ and operand .NEG and .ABS; out of range values saturate on both (f2i known answers). A NaN gives 0: the SM86 word sets .NTZ, which ptxas adds for PTX's cvt (NaN to 0) on SM70 and later, while Maxwell's F2I has no such bit (envydis, Mesa NAK's SM50 encoder) and is taken to give 0 itself (inferred, s2-console-questions). F16 and F64 sources and the condition code stop. Operands equal envydis on every census word |
| FADD R | exact | FADD | Ryujinx's Fadd adds the operands with their .NEG and .ABS; the modes become SM86's modifiers (fadd known answers: every mode, FTZ, SAT, negation and absolute value); an immediate's .NEG and .ABS fold into its sign bit as the operand modifiers act. The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FADD I | exact | FADD | Ryujinx's Fadd adds the operands with their .NEG and .ABS; the modes become SM86's modifiers (fadd known answers: every mode, FTZ, SAT, negation and absolute value); an immediate's .NEG and .ABS fold into its sign bit as the operand modifiers act. The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FADD C | exact | FADD | Ryujinx's Fadd adds the operands with their .NEG and .ABS; the modes become SM86's modifiers (fadd known answers: every mode, FTZ, SAT, negation and absolute value); an immediate's .NEG and .ABS fold into its sign bit as the operand modifiers act. The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FADD 32I | exact | FADD | Ryujinx's Fadd adds the operands with their .NEG and .ABS; the modes become SM86's modifiers (fadd known answers: every mode, FTZ, SAT, negation and absolute value); an immediate's .NEG and .ABS fold into its sign bit as the operand modifiers act. The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FCHK R | stop | | no semantic check yet |
| FCHK I | stop | | no semantic check yet |
| FCHK C | stop | | no semantic check yet |
| FCMP R | stop | | no semantic check yet |
| FCMP I | stop | | no semantic check yet |
| FCMP C | stop | | no semantic check yet |
| FCMP RC | stop | | no semantic check yet |
| FFMA R | exact | FFMA | Ryujinx's Ffma is a * b + c with the product's and the addend's .NEG; FFMA32I adds its destination and the register-constant form takes the register as b (SM86 FFMA form 3, constant in c). Modes become SM86's modifiers (ffma known answers); .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FFMA I | exact | FFMA | Ryujinx's Ffma is a * b + c with the product's and the addend's .NEG; FFMA32I adds its destination and the register-constant form takes the register as b (SM86 FFMA form 3, constant in c). Modes become SM86's modifiers (ffma known answers); .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FFMA C | exact | FFMA | Ryujinx's Ffma is a * b + c with the product's and the addend's .NEG; FFMA32I adds its destination and the register-constant form takes the register as b (SM86 FFMA form 3, constant in c). Modes become SM86's modifiers (ffma known answers); .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FFMA RC | exact | FFMA | Ryujinx's Ffma is a * b + c with the product's and the addend's .NEG; FFMA32I adds its destination and the register-constant form takes the register as b (SM86 FFMA form 3, constant in c). Modes become SM86's modifiers (ffma known answers); .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FFMA 32I | exact | FFMA | Ryujinx's Ffma is a * b + c with the product's and the addend's .NEG; FFMA32I adds its destination and the register-constant form takes the register as b (SM86 FFMA form 3, constant in c). Modes become SM86's modifiers (ffma known answers); .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; game programs as for FMUL |
| FLO R | stop | | no semantic check yet |
| FLO I | stop | | no semantic check yet |
| FLO C | stop | | no semantic check yet |
| FMNMX R | exact | FMNMX | Ryujinx's Fmnmx takes the minimum when the predicate holds and the maximum otherwise, after .NEG and .ABS of both operands; SM86 FMNMX has the same operands and predicate meaning (an immediate's .NEG and .ABS fold into its sign bit). The SM86 translator returns the other operand for one NaN and orders -0 below +0, as PTX defines min and max; Maxwell's own NaN and signed zero results are console-only (inferred, s2-console-questions). The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FMNMX I | exact | FMNMX | Ryujinx's Fmnmx takes the minimum when the predicate holds and the maximum otherwise, after .NEG and .ABS of both operands; SM86 FMNMX has the same operands and predicate meaning (an immediate's .NEG and .ABS fold into its sign bit). The SM86 translator returns the other operand for one NaN and orders -0 below +0, as PTX defines min and max; Maxwell's own NaN and signed zero results are console-only (inferred, s2-console-questions). The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FMNMX C | exact | FMNMX | Ryujinx's Fmnmx takes the minimum when the predicate holds and the maximum otherwise, after .NEG and .ABS of both operands; SM86 FMNMX has the same operands and predicate meaning (an immediate's .NEG and .ABS fold into its sign bit). The SM86 translator returns the other operand for one NaN and orders -0 below +0, as PTX defines min and max; Maxwell's own NaN and signed zero results are console-only (inferred, s2-console-questions). The condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FMUL R | exact | FMUL | Ryujinx's Fmul multiplies the same operands (its .NEG negates the product) and scales by D2 to M8; the rounding mode, .FTZ, .SAT and scale become the same SM86 modifiers, whose behavior the sm86 known answers pin (fmul: every mode with and without FTZ, SAT, the scales, negation). FMUL32I has no mode bits but .FTZ and .SAT. .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; whole game programs without MUFU draw the same bits as ShaderTools' on lavapipe |
| FMUL I | exact | FMUL | Ryujinx's Fmul multiplies the same operands (its .NEG negates the product) and scales by D2 to M8; the rounding mode, .FTZ, .SAT and scale become the same SM86 modifiers, whose behavior the sm86 known answers pin (fmul: every mode with and without FTZ, SAT, the scales, negation). FMUL32I has no mode bits but .FTZ and .SAT. .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; whole game programs without MUFU draw the same bits as ShaderTools' on lavapipe |
| FMUL C | exact | FMUL | Ryujinx's Fmul multiplies the same operands (its .NEG negates the product) and scales by D2 to M8; the rounding mode, .FTZ, .SAT and scale become the same SM86 modifiers, whose behavior the sm86 known answers pin (fmul: every mode with and without FTZ, SAT, the scales, negation). FMUL32I has no mode bits but .FTZ and .SAT. .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; whole game programs without MUFU draw the same bits as ShaderTools' on lavapipe |
| FMUL 32I | exact | FMUL | Ryujinx's Fmul multiplies the same operands (its .NEG negates the product) and scales by D2 to M8; the rounding mode, .FTZ, .SAT and scale become the same SM86 modifiers, whose behavior the sm86 known answers pin (fmul: every mode with and without FTZ, SAT, the scales, negation). FMUL32I has no mode bits but .FTZ and .SAT. .FMZ, the condition code and constant offsets from 0x8000 stop. Operands equal envydis on every census word; whole game programs without MUFU draw the same bits as ShaderTools' on lavapipe |
| FSET R | exact | FSET | Ryujinx's Fset compares the operands after .NEG and .ABS with the same sixteen tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, as the SM86 translator's FSET does (bit 55 is .FTZ). .CC writes the zero flag as a predicate of the result not being zero (FSET.CCZ, see BRA). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSET I | exact | FSET | Ryujinx's Fset compares the operands after .NEG and .ABS with the same sixteen tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, as the SM86 translator's FSET does (bit 55 is .FTZ). .CC writes the zero flag as a predicate of the result not being zero (FSET.CCZ, see BRA). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSET C | exact | FSET | Ryujinx's Fset compares the operands after .NEG and .ABS with the same sixteen tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, as the SM86 translator's FSET does (bit 55 is .FTZ). .CC writes the zero flag as a predicate of the result not being zero (FSET.CCZ, see BRA). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSETP R | exact | FSETP | Ryujinx's Fsetp compares the operands after .NEG and .ABS with the same sixteen tests (ordered and unordered), combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's FSETP does; bit 47 is .FTZ (envydis; Ryujinx's form also calls it the condition code bit, which FSETP never writes). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSETP I | exact | FSETP | Ryujinx's Fsetp compares the operands after .NEG and .ABS with the same sixteen tests (ordered and unordered), combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's FSETP does; bit 47 is .FTZ (envydis; Ryujinx's form also calls it the condition code bit, which FSETP never writes). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSETP C | exact | FSETP | Ryujinx's Fsetp compares the operands after .NEG and .ABS with the same sixteen tests (ordered and unordered), combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's FSETP does; bit 47 is .FTZ (envydis; Ryujinx's form also calls it the condition code bit, which FSETP never writes). An invalid boolean operation and constant offsets from 0x8000 stop. Operands equal envydis on every census word |
| FSWZADD | exact | FSWZADD | Ryujinx's Fswzadd adds the operands with a per-lane control of the quad: the SM86 translator's FSWZADD does the same with the lanes' order reversed in the control byte, which the lowering reverses. INFERRED for the order, not run on hardware; the condition code stops |
| GETCRSPTR | stop | | no semantic check yet |
| GETLMEMBASE | stop | | no semantic check yet |
| HADD2 R | exact | HADD2 | Ryujinx's Hadd2 adds the two binary16 halves of the sources (negation, absolute value and a half swizzle on each, an immediate holding each half without its low 6 bits) with .FTZ and .SAT, as the SM86 translator's HADD2 (its known answers). The merge and F32 output formats, an F32 source swizzle, the 32-bit immediate and the constant forms stop |
| HADD2 I | exact | HADD2 | Ryujinx's Hadd2 adds the two binary16 halves of the sources (negation, absolute value and a half swizzle on each, an immediate holding each half without its low 6 bits) with .FTZ and .SAT, as the SM86 translator's HADD2 (its known answers). The merge and F32 output formats, an F32 source swizzle, the 32-bit immediate and the constant forms stop |
| HADD2 C | exact | HADD2 | Ryujinx's Hadd2 adds the two binary16 halves of the sources (negation, absolute value and a half swizzle on each, an immediate holding each half without its low 6 bits) with .FTZ and .SAT, as the SM86 translator's HADD2 (its known answers). The merge and F32 output formats, an F32 source swizzle, the 32-bit immediate and the constant forms stop |
| HADD2 32I | exact | HADD2 | Ryujinx's Hadd2 adds the two binary16 halves of the sources (negation, absolute value and a half swizzle on each, an immediate holding each half without its low 6 bits) with .FTZ and .SAT, as the SM86 translator's HADD2 (its known answers). The merge and F32 output formats, an F32 source swizzle, the 32-bit immediate and the constant forms stop |
| HFMA2 R | stop | | no semantic check yet |
| HFMA2 I | stop | | no semantic check yet |
| HFMA2 C | stop | | no semantic check yet |
| HFMA2 RC | stop | | no semantic check yet |
| HFMA2 32I | stop | | no semantic check yet |
| HMUL2 R | stop | | no semantic check yet |
| HMUL2 I | stop | | no semantic check yet |
| HMUL2 C | stop | | no semantic check yet |
| HMUL2 32I | stop | | no semantic check yet |
| HSET2 R | stop | | no semantic check yet |
| HSET2 I | stop | | no semantic check yet |
| HSET2 C | stop | | no semantic check yet |
| HSETP2 R | exact | HSETP2 | Ryujinx's Hsetp2 compares each half with the form's test, combines each result with the source predicate by AND, OR or XOR, and with .H_AND takes both halves together (the second predicate their negation), as the SM86 translator's HSETP2. The constant form and an F32 swizzle stop |
| HSETP2 I | exact | HSETP2 | Ryujinx's Hsetp2 compares each half with the form's test, combines each result with the source predicate by AND, OR or XOR, and with .H_AND takes both halves together (the second predicate their negation), as the SM86 translator's HSETP2. The constant form and an F32 swizzle stop |
| HSETP2 C | exact | HSETP2 | Ryujinx's Hsetp2 compares each half with the form's test, combines each result with the source predicate by AND, OR or XOR, and with .H_AND takes both halves together (the second predicate their negation), as the SM86 translator's HSETP2. The constant form and an F32 swizzle stop |
| I2F R | exact and pseudo | I2F; I2F.IABS, I2F.INEG | same source sizes, signedness, byte or half selection and rounding modes (i2f known answers); Ryujinx's I2F extracts the selected byte or half and converts with the mode. Maxwell's integer .ABS and .NEG of a 32-bit source have no SM86 form: pseudo, wrapping absolute value then negation before the conversion, as Ryujinx. F16 and F64 results, 64-bit sources, .ABS or .NEG of smaller sources and the condition code stop. Operands equal envydis on every census word |
| I2F I | exact and pseudo | I2F; I2F.IABS, I2F.INEG | same source sizes, signedness, byte or half selection and rounding modes (i2f known answers); Ryujinx's I2F extracts the selected byte or half and converts with the mode. Maxwell's integer .ABS and .NEG of a 32-bit source have no SM86 form: pseudo, wrapping absolute value then negation before the conversion, as Ryujinx. F16 and F64 results, 64-bit sources, .ABS or .NEG of smaller sources and the condition code stop. Operands equal envydis on every census word |
| I2F C | exact and pseudo | I2F; I2F.IABS, I2F.INEG | same source sizes, signedness, byte or half selection and rounding modes (i2f known answers); Ryujinx's I2F extracts the selected byte or half and converts with the mode. Maxwell's integer .ABS and .NEG of a 32-bit source have no SM86 form: pseudo, wrapping absolute value then negation before the conversion, as Ryujinx. F16 and F64 results, 64-bit sources, .ABS or .NEG of smaller sources and the condition code stop. Operands equal envydis on every census word |
| I2I R | stop | | no semantic check yet |
| I2I I | stop | | no semantic check yet |
| I2I C | stop | | no semantic check yet |
| IADD R | exact | IADD3 | Ryujinx's EmitIadd adds SrcA and the second source (register, Imm20 sign-extended, Imm32 or constant), plus the carry flag for .X, and with .CC sets the carry flag from the unsigned wrap of the sum; SM86 IADD3 of the two and RZ gives the same sum and that wrap as its carry out. The carry flag is a predicate the program does not name (flow's free_predicate): .CC writes it as IADD3's carry out, .X reads it as IADD3.X's carry in. A negated operand (AvgMode NegA, NegB) is IADD3's negated operand (Ryujinx negates it before the add); with a carry it stops (the carries differ at -0), as do .PO (Ryujinx does not add the one), .SAT and programs that name all seven predicates |
| IADD I | exact | IADD3 | Ryujinx's EmitIadd adds SrcA and the second source (register, Imm20 sign-extended, Imm32 or constant), plus the carry flag for .X, and with .CC sets the carry flag from the unsigned wrap of the sum; SM86 IADD3 of the two and RZ gives the same sum and that wrap as its carry out. The carry flag is a predicate the program does not name (flow's free_predicate): .CC writes it as IADD3's carry out, .X reads it as IADD3.X's carry in. A negated operand (AvgMode NegA, NegB) is IADD3's negated operand (Ryujinx negates it before the add); with a carry it stops (the carries differ at -0), as do .PO (Ryujinx does not add the one), .SAT and programs that name all seven predicates |
| IADD C | exact | IADD3 | Ryujinx's EmitIadd adds SrcA and the second source (register, Imm20 sign-extended, Imm32 or constant), plus the carry flag for .X, and with .CC sets the carry flag from the unsigned wrap of the sum; SM86 IADD3 of the two and RZ gives the same sum and that wrap as its carry out. The carry flag is a predicate the program does not name (flow's free_predicate): .CC writes it as IADD3's carry out, .X reads it as IADD3.X's carry in. A negated operand (AvgMode NegA, NegB) is IADD3's negated operand (Ryujinx negates it before the add); with a carry it stops (the carries differ at -0), as do .PO (Ryujinx does not add the one), .SAT and programs that name all seven predicates |
| IADD 32I | exact | IADD3 | Ryujinx's EmitIadd adds SrcA and the second source (register, Imm20 sign-extended, Imm32 or constant), plus the carry flag for .X, and with .CC sets the carry flag from the unsigned wrap of the sum; SM86 IADD3 of the two and RZ gives the same sum and that wrap as its carry out. The carry flag is a predicate the program does not name (flow's free_predicate): .CC writes it as IADD3's carry out, .X reads it as IADD3.X's carry in. A negated operand (AvgMode NegA, NegB) is IADD3's negated operand (Ryujinx negates it before the add); with a carry it stops (the carries differ at -0), as do .PO (Ryujinx does not add the one), .SAT and programs that name all seven predicates |
| IADD3 R | stop | | no semantic check yet |
| IADD3 I | stop | | no semantic check yet |
| IADD3 C | stop | | no semantic check yet |
| ICMP R | stop | | no semantic check yet |
| ICMP I | stop | | no semantic check yet |
| ICMP C | stop | | no semantic check yet |
| ICMP RC | stop | | no semantic check yet |
| IDE | stop | | no semantic check yet |
| IDP R | stop | | no semantic check yet |
| IDP C | stop | | no semantic check yet |
| IMAD R | stop | | no semantic check yet |
| IMAD I | stop | | no semantic check yet |
| IMAD C | stop | | no semantic check yet |
| IMAD RC | stop | | no semantic check yet |
| IMAD 32I | stop | | no semantic check yet |
| IMADSP R | stop | | no semantic check yet |
| IMADSP I | stop | | no semantic check yet |
| IMADSP C | stop | | no semantic check yet |
| IMADSP RC | stop | | no semantic check yet |
| IMNMX R | exact | IMNMX | Ryujinx's Imnmx takes the minimum of the sources (signed when bit 48 is set) where the possibly inverted source predicate holds and the maximum elsewhere, as the SM86 translator's IMNMX (its predicate picks the minimum, mods .U32). The extended modes (XMode) and the condition code stop. Operands equal envydis on every census word |
| IMNMX I | exact | IMNMX | Ryujinx's Imnmx takes the minimum of the sources (signed when bit 48 is set) where the possibly inverted source predicate holds and the maximum elsewhere, as the SM86 translator's IMNMX (its predicate picks the minimum, mods .U32). The extended modes (XMode) and the condition code stop. Operands equal envydis on every census word |
| IMNMX C | exact | IMNMX | Ryujinx's Imnmx takes the minimum of the sources (signed when bit 48 is set) where the possibly inverted source predicate holds and the maximum elsewhere, as the SM86 translator's IMNMX (its predicate picks the minimum, mods .U32). The extended modes (XMode) and the condition code stop. Operands equal envydis on every census word |
| IMUL R | stop | | no semantic check yet |
| IMUL I | stop | | no semantic check yet |
| IMUL C | stop | | no semantic check yet |
| IMUL 32I | stop | | no semantic check yet |
| IPA | exact and pseudo | IPA; IPA.MUL, IPA.SAT | Ryujinx's Ipa and the SM86 translator's IPA both give a perspective input times FragCoord.w and take the mode from the SPH input map (words 6 to 13 in both headers); .CONSTANT of a non-flat input stops in the translator. .MUL (times SrcB) and .SAT (clamp, NaN to 0) have no SM86 IPA form: pseudo, as Ryujinx (round to nearest, denormals kept, inferred). Indexed, offset, sample and .SC forms and a source predicate other than PT stop; operands equal envydis on every census word |
| ISBERD | stop | | no semantic check yet |
| ISCADD R | exact | LEA | Ryujinx's EmitIscadd gives (SrcA << Imm5) + the second source and with .CC the carry flag from the unsigned wrap of that add; SM86 LEA Rd, P, Ra, B, s is the same sum with the same carry out, into the carry flag's predicate as for IADD. Negated operands stop |
| ISCADD I | exact | LEA | Ryujinx's EmitIscadd gives (SrcA << Imm5) + the second source and with .CC the carry flag from the unsigned wrap of that add; SM86 LEA Rd, P, Ra, B, s is the same sum with the same carry out, into the carry flag's predicate as for IADD. Negated operands stop |
| ISCADD C | exact | LEA | Ryujinx's EmitIscadd gives (SrcA << Imm5) + the second source and with .CC the carry flag from the unsigned wrap of that add; SM86 LEA Rd, P, Ra, B, s is the same sum with the same carry out, into the carry flag's predicate as for IADD. Negated operands stop |
| ISCADD 32I | exact | LEA | Ryujinx's EmitIscadd gives (SrcA << Imm5) + the second source and with .CC the carry flag from the unsigned wrap of that add; SM86 LEA Rd, P, Ra, B, s is the same sum with the same carry out, into the carry flag's predicate as for IADD. Negated operands stop |
| ISET R | pseudo | ISET | Ryujinx's Iset compares the operands (signed when bit 48 is set) with the same eight tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, else 0: SM86 has no ISET, so it is a pseudo-instruction of the translator that does what FSET does for the integer compare (FSET's own SM86 known answers). .CC writes the zero flag as a predicate of the result not being zero (see BRA); .X and an invalid boolean operation stop |
| ISET I | pseudo | ISET | Ryujinx's Iset compares the operands (signed when bit 48 is set) with the same eight tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, else 0: SM86 has no ISET, so it is a pseudo-instruction of the translator that does what FSET does for the integer compare (FSET's own SM86 known answers). .CC writes the zero flag as a predicate of the result not being zero (see BRA); .X and an invalid boolean operation stop |
| ISET C | pseudo | ISET | Ryujinx's Iset compares the operands (signed when bit 48 is set) with the same eight tests, combines the result with the source predicate by AND, OR or XOR and writes all ones, or 1.0 with .BF, where it holds, else 0: SM86 has no ISET, so it is a pseudo-instruction of the translator that does what FSET does for the integer compare (FSET's own SM86 known answers). .CC writes the zero flag as a predicate of the result not being zero (see BRA); .X and an invalid boolean operation stop |
| ISETP R | exact | ISETP | Ryujinx's Isetp compares the operands (signed when bit 48 is set, unsigned otherwise) with the same eight tests, combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's ISETP. The extended compare (.X, a carry from the condition code) and an invalid boolean operation stop. Operands equal envydis on every census word |
| ISETP I | exact | ISETP | Ryujinx's Isetp compares the operands (signed when bit 48 is set, unsigned otherwise) with the same eight tests, combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's ISETP. The extended compare (.X, a carry from the condition code) and an invalid boolean operation stop. Operands equal envydis on every census word |
| ISETP C | exact | ISETP | Ryujinx's Isetp compares the operands (signed when bit 48 is set, unsigned otherwise) with the same eight tests, combines the result and its negation with the source predicate by AND, OR or XOR and writes both destinations, as the SM86 translator's ISETP. The extended compare (.X, a carry from the condition code) and an invalid boolean operation stop. Operands equal envydis on every census word |
| JCAL | stop | | subroutine call or return: the SM86 translator inlines CALL.REL through a return address register Maxwell does not have |
| JMP | stop | | indirect jump: its targets are in the program's constant bank 1, which the scan does not carry |
| JMX | stop | | indirect jump: its targets are in the program's constant bank 1, which the scan does not carry |
| KIL | exact | KILL | the same kill-thread instruction (envydis's kil, nvdisasm's KILL); the SM86 translator demotes, as for every KILL, and Ryujinx terminates (OpKill), which differs only in the quad's derivatives after the kill, undefined under OpKill. An unguarded KIL ends its path: the control-flow pass ends the invocation after it where nothing else reaches. A condition code test stops (tests/flow.rs) |
| LD | stop | | no semantic check yet |
| LDC | exact | LDC | Ryujinx's Ldc reads `c[bank][Ra + offset]` of the given size (the register is the index, RZ for none) and the SM86 translator's LDC reads the same bank, signed 16-bit offset and index; the plain address mode only (the indexed and segmented modes stop). Operands equal envydis on every census word |
| LDG | exact | LDG | Ryujinx's EmitLdg loads the words of the size (U8, S8, U16, S16, 32, 64, 128 bits) at the 64-bit address of the register pair (.E) plus Imm24 sign-extended and does not read the cache operation; SM86 LDG.E of the same size at [Ra.64+imm] is a weak load of the same bytes. A 32-bit address, an RZ base, UB128 and .CV stop |
| LDL | stop | | no semantic check yet |
| LDS | stop | | no semantic check yet |
| LEA R | exact | LEA | Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of the same operands compute the same. Ryujinx leaves .CC, .X and the predicate destination unmodeled, so those stop, as does .NEG of A |
| LEA I | exact | LEA | Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of the same operands compute the same. Ryujinx leaves .CC, .X and the predicate destination unmodeled, so those stop, as does .NEG of A |
| LEA C | exact | LEA | Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of the same operands compute the same. Ryujinx leaves .CC, .X and the predicate destination unmodeled, so those stop, as does .NEG of A |
| LEA_HI R | exact | LEA | Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of the same operands compute the same. Ryujinx leaves .CC, .X and the predicate destination unmodeled, so those stop, as does .NEG of A |
| LEA_HI C | exact | LEA | Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of the same operands compute the same. Ryujinx leaves .CC, .X and the predicate destination unmodeled, so those stop, as does .NEG of A |
| LEPC | stop | | no semantic check yet |
| LONGJMP | stop | | no semantic check yet |
| LOP R | exact | LOP3 | LOP and LOP32I are LOP3.LUT over the two sources and RZ with the lookup table of AND, OR, XOR or pass-B after each source's inversion (a = 0xf0, b = 0xcc), which Ryujinx's Lop evaluates the same way. A predicate result other than not-zero (LOP3's own predicate output: the result is not zero), .X and the condition code stop. Operands equal envydis on every census word |
| LOP I | exact | LOP3 | LOP and LOP32I are LOP3.LUT over the two sources and RZ with the lookup table of AND, OR, XOR or pass-B after each source's inversion (a = 0xf0, b = 0xcc), which Ryujinx's Lop evaluates the same way. A predicate result other than not-zero (LOP3's own predicate output: the result is not zero), .X and the condition code stop. Operands equal envydis on every census word |
| LOP C | exact | LOP3 | LOP and LOP32I are LOP3.LUT over the two sources and RZ with the lookup table of AND, OR, XOR or pass-B after each source's inversion (a = 0xf0, b = 0xcc), which Ryujinx's Lop evaluates the same way. A predicate result other than not-zero (LOP3's own predicate output: the result is not zero), .X and the condition code stop. Operands equal envydis on every census word |
| LOP3 R | exact | LOP3 | Ryujinx's Lop3 evaluates the 8-bit table over the three sources (a = 0xf0, b = 0xcc, c = 0xaa) as the SM86 translator's LOP3.LUT does; the register form's not-zero predicate result is LOP3's own. The register form's table is bits 28 to 35 and the others' bits 48 to 55. .X, the condition code and other predicate results stop |
| LOP3 I | exact | LOP3 | Ryujinx's Lop3 evaluates the 8-bit table over the three sources (a = 0xf0, b = 0xcc, c = 0xaa) as the SM86 translator's LOP3.LUT does; the register form's not-zero predicate result is LOP3's own. The register form's table is bits 28 to 35 and the others' bits 48 to 55. .X, the condition code and other predicate results stop |
| LOP3 C | exact | LOP3 | Ryujinx's Lop3 evaluates the 8-bit table over the three sources (a = 0xf0, b = 0xcc, c = 0xaa) as the SM86 translator's LOP3.LUT does; the register form's not-zero predicate result is LOP3's own. The register form's table is bits 28 to 35 and the others' bits 48 to 55. .X, the condition code and other predicate results stop |
| LOP 32I | exact | LOP3 | LOP and LOP32I are LOP3.LUT over the two sources and RZ with the lookup table of AND, OR, XOR or pass-B after each source's inversion (a = 0xf0, b = 0xcc), which Ryujinx's Lop evaluates the same way. A predicate result other than not-zero (LOP3's own predicate output: the result is not zero), .X and the condition code stop. Operands equal envydis on every census word |
| MEMBAR | stop | | no semantic check yet |
| MOV R | exact | MOV | Ryujinx's MovR copies SrcA (bits 20 to 27) to Dest and the SM86 translator's MOV copies its register; lane mask 0xf only (every census word), other masks stop; operands equal envydis on every census word |
| MOV I | stop | | no semantic check yet |
| MOV C | exact | MOV | Ryujinx's MovC copies `c[CbufSlot][4 * CbufOffset]` and the SM86 translator's MOV reads the same bank and byte offset; lane mask 0xf only, and offsets of 0x8000 and up stop (SM86 reads them as negative); operands equal envydis on every census word |
| MOV 32I | exact | MOV | Ryujinx's Mov32i copies Imm32 to Dest and the SM86 translator's MOV copies its immediate; lane mask 0xf only (every census word), other masks stop; operands equal envydis on every census word |
| MUFU | exact and pseudo | MUFU; MUFU.SAT | same function numbers (COS, SIN, EX2, LG2, RCP, RSQ, SQRT) and operand .NEG and .ABS; the SM86 translator's MUFU reproduces the SM86 unit bit for bit (mufu known answers). Maxwell's unit precision is console-only: the SM86 model is the pick (inferred, s2-console-questions; Ryujinx uses the host's functions). .SAT has no SM86 form: pseudo, the clamp of every saturating float result, checked on the mufu known answers. RCP64H and RSQ64H stop (no program of the census uses them). Operands equal envydis on every census word |
| NOP | exact | NOP | Ryujinx's Nop emits nothing and the SM86 translator's NOP emits nothing |
| OUT R | stop | | no semantic check yet |
| OUT I | stop | | no semantic check yet |
| OUT C | stop | | no semantic check yet |
| P2R R | stop | | no semantic check yet |
| P2R I | stop | | no semantic check yet |
| P2R C | stop | | no semantic check yet |
| PBK | exact | BSSY | the control-flow pass resolves the reconvergence stack as Ryujinx's decoder does (pushes propagated into their pops); the push becomes a BSSY on the barrier of its stack depth with the same target, where the guest's lanes meet again. A push at two depths stops (tests/flow.rs) |
| PCNT | stop | | PCNT and CONT: no program of the census uses them |
| PEXIT | stop | | no semantic check yet |
| PIXLD | stop | | no semantic check yet |
| PLONGJMP | stop | | no semantic check yet |
| POPC R | stop | | no semantic check yet |
| POPC I | stop | | no semantic check yet |
| POPC C | stop | | no semantic check yet |
| PRET | stop | | subroutine call or return: the SM86 translator inlines CALL.REL through a return address register Maxwell does not have |
| PRMT R | stop | | no semantic check yet |
| PRMT I | stop | | no semantic check yet |
| PRMT C | stop | | no semantic check yet |
| PRMT RC | stop | | no semantic check yet |
| PSET | stop | | no semantic check yet |
| PSETP | pseudo | PSETP | SM86 has PLOP3, which takes a lookup table: PSETP is a pseudo-instruction of the same logic as Ryujinx's Psetp, Pd = (A opAB B) opC C and Pd2 = (!(A opAB B)) opC C (the convention of FSETP and ISETP, whose SM86 forms have known answers) |
| R2B | stop | | no semantic check yet |
| R2P R | stop | | no semantic check yet |
| R2P I | stop | | no semantic check yet |
| R2P C | stop | | no semantic check yet |
| RAM | stop | | no semantic check yet |
| RED | stop | | no semantic check yet |
| RET | stop | | subroutine call or return: the SM86 translator inlines CALL.REL through a return address register Maxwell does not have |
| RRO R | pseudo | RRO.SINCOS, RRO.EX2 | SM86 has no range reduction: MUFU.SIN and MUFU.COS take turns and MUFU.EX2 converts its operand itself. RRO.SINCOS is the operand times 1 / (2 pi) rounded toward zero, as NVIDIA's compiler emits for SM70 and later in its place, and RRO.EX2 the operand; with the MUFU after it this is Ryujinx's meaning (sine and cosine of radians, 2^x). The Maxwell format itself is console-only (inferred, s2-console-questions). Operands equal envydis on every census word |
| RRO I | pseudo | RRO.SINCOS, RRO.EX2 | SM86 has no range reduction: MUFU.SIN and MUFU.COS take turns and MUFU.EX2 converts its operand itself. RRO.SINCOS is the operand times 1 / (2 pi) rounded toward zero, as NVIDIA's compiler emits for SM70 and later in its place, and RRO.EX2 the operand; with the MUFU after it this is Ryujinx's meaning (sine and cosine of radians, 2^x). The Maxwell format itself is console-only (inferred, s2-console-questions). Operands equal envydis on every census word |
| RRO C | pseudo | RRO.SINCOS, RRO.EX2 | SM86 has no range reduction: MUFU.SIN and MUFU.COS take turns and MUFU.EX2 converts its operand itself. RRO.SINCOS is the operand times 1 / (2 pi) rounded toward zero, as NVIDIA's compiler emits for SM70 and later in its place, and RRO.EX2 the operand; with the MUFU after it this is Ryujinx's meaning (sine and cosine of radians, 2^x). The Maxwell format itself is console-only (inferred, s2-console-questions). Operands equal envydis on every census word |
| RTT | stop | | no semantic check yet |
| S2R | exact | MOV | the W scale factors (SR_WSCALEFACTOR_XY and _Z) read 1.0 unless the viewport scales W, which this runtime never sets; every census vertex program reads them in its cull pass only, to test the clip planes (inferred from the programs' code, not run on hardware). Other special registers stop |
| SAM | stop | | no semantic check yet |
| SEL R | exact | SEL | Ryujinx's Sel picks the first source where the (possibly inverted) predicate holds and the second elsewhere, as the SM86 translator's SEL; the second source is a register, an immediate or a constant. Operands equal envydis on every census word |
| SEL I | exact | SEL | Ryujinx's Sel picks the first source where the (possibly inverted) predicate holds and the second elsewhere, as the SM86 translator's SEL; the second source is a register, an immediate or a constant. Operands equal envydis on every census word |
| SEL C | exact | SEL | Ryujinx's Sel picks the first source where the (possibly inverted) predicate holds and the second elsewhere, as the SM86 translator's SEL; the second source is a register, an immediate or a constant. Operands equal envydis on every census word |
| SETCRSPTR | stop | | no semantic check yet |
| SETLMEMBASE | stop | | no semantic check yet |
| SHF_L R | stop | | no semantic check yet |
| SHF_R R | stop | | no semantic check yet |
| SHF_L I | stop | | no semantic check yet |
| SHF_R I | stop | | no semantic check yet |
| SHFL | exact | SHFL | Ryujinx's Shfl takes the lane or delta from B and the clamp (bits 0 to 4) and segment mask (bits 8 to 12) from C, in the PTX encoding SM86 shares, with the in-range predicate: the SM86 translator's SHFL (its known answers) reads the same operands |
| SHL R | exact | SHF | SHL is SHF.L.U32 with RZ in the high word: both take a count of 32 or more to zero without .W and the count modulo 32 with it (.W is bit 39); Ryujinx's Shl masks the count to five bits under .M and gives zero from 32 up otherwise. .X and the condition code stop. Operands equal envydis on every census word |
| SHL I | exact | SHF | SHL is SHF.L.U32 with RZ in the high word: both take a count of 32 or more to zero without .W and the count modulo 32 with it (.W is bit 39); Ryujinx's Shl masks the count to five bits under .M and gives zero from 32 up otherwise. .X and the condition code stop. Operands equal envydis on every census word |
| SHL C | exact | SHF | SHL is SHF.L.U32 with RZ in the high word: both take a count of 32 or more to zero without .W and the count modulo 32 with it (.W is bit 39); Ryujinx's Shl masks the count to five bits under .M and gives zero from 32 up otherwise. .X and the condition code stop. Operands equal envydis on every census word |
| SHR R | exact | SHF | SHR is SHF.R.U32.HI (S32 when signed) with RZ in the low word: the high word of the 64-bit shift is the 32-bit shift, which clamps the count at 32 (zero or the sign) without .W and wraps it with it, as Ryujinx's Shr. .X, .BREV and the condition code stop. Operands equal envydis on every census word |
| SHR I | exact | SHF | SHR is SHF.R.U32.HI (S32 when signed) with RZ in the low word: the high word of the 64-bit shift is the 32-bit shift, which clamps the count at 32 (zero or the sign) without .W and wraps it with it, as Ryujinx's Shr. .X, .BREV and the condition code stop. Operands equal envydis on every census word |
| SHR C | exact | SHF | SHR is SHF.R.U32.HI (S32 when signed) with RZ in the low word: the high word of the 64-bit shift is the 32-bit shift, which clamps the count at 32 (zero or the sign) without .W and wraps it with it, as Ryujinx's Shr. .X, .BREV and the condition code stop. Operands equal envydis on every census word |
| SSY | exact | BSSY | the control-flow pass resolves the reconvergence stack as Ryujinx's decoder does (pushes propagated into their pops); the push becomes a BSSY on the barrier of its stack depth with the same target, where the guest's lanes meet again. A push at two depths stops (tests/flow.rs) |
| ST | stop | | no semantic check yet |
| STG | exact | STG | Ryujinx's EmitStg stores the data register's words of the size at the 64-bit address (.E) plus Imm24 and does not read the cache operation; SM86 STG.E of the same size at [Ra.64+imm] is a weak store of the same bytes. A 32-bit address and an RZ base stop |
| STL | stop | | no semantic check yet |
| STP | stop | | no semantic check yet |
| STS | stop | | no semantic check yet |
| SUATOM_B | stop | | no semantic check yet |
| SUATOM | stop | | no semantic check yet |
| SUATOM_B2 | stop | | no semantic check yet |
| SUATOM_CAS_B | stop | | no semantic check yet |
| SUATOM_CAS | stop | | no semantic check yet |
| SULD_DB | stop | | no semantic check yet |
| SULD_D | stop | | no semantic check yet |
| SULD_B | stop | | no semantic check yet |
| SULD | stop | | no semantic check yet |
| SURED_B | stop | | no semantic check yet |
| SURED | stop | | no semantic check yet |
| SUST_DB | stop | | no semantic check yet |
| SUST_D | stop | | no semantic check yet |
| SUST_B | stop | | no semantic check yet |
| SUST | stop | | no semantic check yet |
| SYNC | exact | BRA | for one thread a pop is a jump to the entry it pops (a BRK unwinds the SSY entries above its PBK, as Ryujinx's decoder does); Ryujinx emits a branch when the pop has one target, and the control-flow pass lowers only those, under the same guard. A pop with more than one target or none and a condition code test stop (tests/flow.rs) |
| TEX | exact | TEX | SM86 TEX on the bound handle `c[2][TidB * 4]` (TEX) or a register handle (TEX.B), same dimension, LOD mode (none, LZ, LB, LL), offsets, depth compare and component mask. Ryujinx's TEX takes the array index and coordinates from Ra on and the handle, LOD or bias, offsets and depth reference from Rb on, the order the SM86 translator reads; Maxwell writes the components to Rd on, SM86 to Rd, Rd + 1, Rd2 = Rd + 2, Rd + 3. Operands equal envydis on every census word. .LC, the array LOD modes, .NDV, a sparse predicate and the 3D array stop |
| TEX_B | exact | TEX | SM86 TEX on the bound handle `c[2][TidB * 4]` (TEX) or a register handle (TEX.B), same dimension, LOD mode (none, LZ, LB, LL), offsets, depth compare and component mask. Ryujinx's TEX takes the array index and coordinates from Ra on and the handle, LOD or bias, offsets and depth reference from Rb on, the order the SM86 translator reads; Maxwell writes the components to Rd on, SM86 to Rd, Rd + 1, Rd2 = Rd + 2, Rd + 3. Operands equal envydis on every census word. .LC, the array LOD modes, .NDV, a sparse predicate and the 3D array stop |
| TEXS | exact | TEX | TEX.SCR on the bound handle `c[2][TidB * 4]` (every NVN1 driver writes 2 to the texture constant buffer index, 3D method 0x982; census TidB values are the even words from 0x20, the low words of NVN's 64-bit handles). Ryujinx's TEXS reads each target's sources from Ra, Ra + 1, Rb, Rb + 1 in the order the SM86 translator's .SCR split takes them (array index, coordinates, LOD, depth reference) and writes the components of its write-mask table to Rd, Rd + 1, Rd2, Rd2 + 1 as SM86 TEX does. Target and components equal envydis on every census word. An explicit LOD with a depth compare and the array depth compare (Ryujinx reads the reference before the LOD; no census word) and an empty write mask stop |
| TEXS_F16 | stop | | no semantic check yet |
| TLD | stop | | no semantic check yet |
| TLD_B | exact | TLD | TLD.B with the same dimension, LOD mode (LZ, LL), offsets and sample; Ryujinx's TLD reads the layer and coordinates from Ra on and the handle, LOD, offsets and sample from Rb on, as the SM86 translator. Operands equal envydis on every census word. .CL, a sparse predicate and the 3D array stop |
| TLDS | exact | TLD | TLD.SCR on `c[2][TidB * 4]` with each target's dimension, LOD mode, offsets and sample; Ryujinx's TLDS reads each target's sources from Ra, Ra + 1, Rb, Rb + 1 in the order .SCR splits them, except the 2D array target (layer in Ra after the coordinates in Rb), which stops. Operands equal envydis on every census word |
| TLDS_F16 | stop | | no semantic check yet |
| TLD4 | exact | TLD4 | Ryujinx's Tld4 gathers the chosen component of the four texels at the coordinates in Ra (the reference and offsets in Rb) from the bound texture TidB, with the same offset modes and depth compare as TLD4S, whose lowering has its row; the dimension and write mask are TEX's. .LC, .NDV and a sparse predicate stop |
| TLD4_B | stop | | no semantic check yet |
| TLD4S | exact | TLD4 | TLD4.SCR of a 2D texture on `c[2][TidB * 4]` with the same component, offsets (six bits per coordinate in both) and depth compare; Ryujinx's TLD4S reads coordinates, offsets and reference from Ra, Ra + 1, Rb, Rb + 1 in the order .SCR splits them and writes four components (two with Rd2 RZ). Operands equal envydis on every census word |
| TLD4S_F16 | stop | | no semantic check yet |
| TMML | stop | | no semantic check yet |
| TMML_B | stop | | no semantic check yet |
| TXA | stop | | no semantic check yet |
| TXD | stop | | no semantic check yet |
| TXD_B | stop | | no semantic check yet |
| TXQ | exact | TXQ | TXQ TEX_HEADER_DIMENSION on `c[2][TidB * 4]` or a register handle with the same component mask; Ryujinx's TXQ reads the handle (bindless) and the level from Ra on, as the SM86 translator. Operands equal envydis on every census word. Other queries stop |
| TXQ_B | exact | TXQ | TXQ TEX_HEADER_DIMENSION on `c[2][TidB * 4]` or a register handle with the same component mask; Ryujinx's TXQ reads the handle (bindless) and the level from Ra on, as the SM86 translator. Operands equal envydis on every census word. Other queries stop |
| VABSDIFF | stop | | no semantic check yet |
| VABSDIFF4 | stop | | no semantic check yet |
| VADD | stop | | no semantic check yet |
| VMAD | stop | | no semantic check yet |
| VMNMX | stop | | no semantic check yet |
| VOTE | stop | | no semantic check yet |
| VOTEVTG | exact | NOP | VOTE.VTG votes the clip tests of a primitive's vertices and writes no register; its result is read only by the EXIT.FCSM_TR that follows it, which a draw never takes (see EXIT), so it has no effect on a draw (inferred from the programs' code, not run on hardware) |
| VSET | stop | | no semantic check yet |
| VSETP | stop | | no semantic check yet |
| VSHL | stop | | no semantic check yet |
| VSHR | stop | | no semantic check yet |
| XMAD R | pseudo | XMAD | Ryujinx's EmitXmad: the selected 16-bit halves of A and B (HiloA, HiloB; XmadI's Imm16 is B's low half), zero- or sign-extended (ASigned, BSigned), multiplied, shifted left 16 with PSL, plus C by the C mode (whole, CLO, CHI, CBCC adds B << 16, CSFU subtracts the halves' sign bits << 16), with MRG the high half replaced by B's low half; XmadRc takes B from SrcC and C from the constant, without PSL and MRG. The translator's XMAD pseudo-instruction computes the same. .X and .CC stop |
| XMAD I | pseudo | XMAD | Ryujinx's EmitXmad: the selected 16-bit halves of A and B (HiloA, HiloB; XmadI's Imm16 is B's low half), zero- or sign-extended (ASigned, BSigned), multiplied, shifted left 16 with PSL, plus C by the C mode (whole, CLO, CHI, CBCC adds B << 16, CSFU subtracts the halves' sign bits << 16), with MRG the high half replaced by B's low half; XmadRc takes B from SrcC and C from the constant, without PSL and MRG. The translator's XMAD pseudo-instruction computes the same. .X and .CC stop |
| XMAD C | pseudo | XMAD | Ryujinx's EmitXmad: the selected 16-bit halves of A and B (HiloA, HiloB; XmadI's Imm16 is B's low half), zero- or sign-extended (ASigned, BSigned), multiplied, shifted left 16 with PSL, plus C by the C mode (whole, CLO, CHI, CBCC adds B << 16, CSFU subtracts the halves' sign bits << 16), with MRG the high half replaced by B's low half; XmadRc takes B from SrcC and C from the constant, without PSL and MRG. The translator's XMAD pseudo-instruction computes the same. .X and .CC stop |
| XMAD RC | pseudo | XMAD | Ryujinx's EmitXmad: the selected 16-bit halves of A and B (HiloA, HiloB; XmadI's Imm16 is B's low half), zero- or sign-extended (ASigned, BSigned), multiplied, shifted left 16 with PSL, plus C by the C mode (whole, CLO, CHI, CBCC adds B << 16, CSFU subtracts the halves' sign bits << 16), with MRG the high half replaced by B's low half; XmadRc takes B from SrcC and C from the constant, without PSL and MRG. The translator's XMAD pseudo-instruction computes the same. .X and .CC stop |

293 forms: 101 exact, 5 exact and pseudo, 18 pseudo, 169 stop.
