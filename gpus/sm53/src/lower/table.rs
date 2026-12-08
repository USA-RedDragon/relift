//! The lowering table: one row per Maxwell form ([`Op`] and [`Src`]).

use std::fmt::Write as _;

use crate::form::{ENCODINGS, Op, Src};

/// How one Maxwell form reaches the translator.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Row {
    /// Lowered to the translator's instruction of exactly this SM86 form
    /// (nvdisasm's mnemonic), equal in behavior by the evidence named.
    Exact {
        to: &'static str,
        evidence: &'static str,
    },
    /// A pseudo-instruction the translator handles from the decoded
    /// operands, because no SM86 form behaves the same; the evidence names
    /// the difference.
    Pseudo {
        name: &'static str,
        evidence: &'static str,
    },
    /// Lowered to the SM86 form `to` in the cases the evidence covers and
    /// the pseudo-instruction `pseudo` in the rest.
    Split {
        to: &'static str,
        pseudo: &'static str,
        evidence: &'static str,
    },
    /// Not translated: a program that uses the form stops with this reason.
    Stop { reason: &'static str },
}

/// The stop of every form no check has settled yet.
pub const UNCHECKED: Row = Row::Stop {
    reason: "no semantic check yet",
};

/// The row of `op` in the form `src`.
pub fn row(op: Op, src: Src) -> Row {
    match (op, src) {
        (Op::Mov, Src::Imm32) => Row::Exact {
            to: "MOV",
            evidence: "Ryujinx's Mov32i copies Imm32 to Dest and the SM86 translator's MOV \
                       copies its immediate; lane mask 0xf only (every census word), other \
                       masks stop; operands equal envydis on every census word",
        },
        (Op::Mov, Src::CBuf) => Row::Exact {
            to: "MOV",
            evidence: "Ryujinx's MovC copies `c[CbufSlot][4 * CbufOffset]` and the SM86 \
                       translator's MOV reads the same bank and byte offset; lane mask 0xf \
                       only, and offsets of 0x8000 and up stop (SM86 reads them as \
                       negative); operands equal envydis on every census word",
        },
        (Op::Ald, _) => Row::Exact {
            to: "ALD",
            evidence: "same fields (offset, vertex register, size, .P, .O); Ryujinx's Ald and \
                       the SM86 translator read the same attribute map (generic 0x80 to \
                       0x27c, position 0x70, vertex id 0x2fc as VertexIndex, instance id \
                       0x2f8 as InstanceIndex - BaseInstance); a register in the address \
                       stops; operands equal envydis on every census word",
        },
        (Op::Ipa, _) => Row::Split {
            to: "IPA",
            pseudo: "IPA.MUL, IPA.SAT",
            evidence: "Ryujinx's Ipa and the SM86 translator's IPA both give a perspective \
                       input times FragCoord.w and take the mode from the SPH input map \
                       (words 6 to 13 in both headers); .CONSTANT of a non-flat input stops \
                       in the translator. .MUL (times SrcB) and .SAT (clamp, NaN to 0) have no \
                       SM86 IPA form: pseudo, as Ryujinx (round to nearest, denormals kept, \
                       inferred). Indexed, offset, sample and .SC forms and a source \
                       predicate other than PT stop; operands equal envydis on every census \
                       word",
        },
        (Op::Iadd, _) => Row::Split {
            to: "IADD3",
            pseudo: "IADD3.CCF",
            evidence: "Ryujinx's EmitIadd adds SrcA and the second source (register, Imm20 \
                       sign-extended, Imm32 or constant), plus the carry flag for .X, and with \
                       .CC sets the carry flag from the unsigned wrap of the sum; SM86 IADD3 of \
                       the two and RZ gives the same sum and that wrap as its carry out. The \
                       carry flag is the predicate pseudo::CC_C: .CC writes it as IADD3's \
                       carry out, .X reads it as IADD3.X's carry in. A negated operand (AvgMode \
                       NegA, NegB) is IADD3's negated operand (Ryujinx negates it before the \
                       add); with a carry it stops (the carries differ at -0), as do .PO \
                       (Ryujinx does not add the one) and .SAT. In a program that reads the \
                       zero, sign or overflow flag, .CC is the pseudo-instruction IADD3.CCF, \
                       which sets all four flags as Ryujinx's SetIaddFlags does (carry d < a, \
                       with .X d < a or d == a and the carry in; overflow (d ^ a) & ~(a ^ b) \
                       negative; sign of d; zero of d, with .X and-ed with the zero flag \
                       before) and computes the program's tests again (sm86 maxwell known \
                       answers)",
        },
        (Op::Iscadd, _) => Row::Exact {
            to: "LEA",
            evidence: "Ryujinx's EmitIscadd gives (SrcA << Imm5) + the second source and with \
                       .CC the carry flag from the unsigned wrap of that add; SM86 LEA Rd, P, \
                       Ra, B, s is the same sum with the same carry out, into the carry flag's \
                       predicate as for IADD. A negated A (bit 49) or B (bit 48), which \
                       envydis's iscadd and nouveau's emitISCADD name as the neg of the first \
                       and second source and Ryujinx negates after the shift, is LEA's negated \
                       operand: -(a << s) = (-a) << s modulo 2^32 (tests/lowering.rs and the \
                       sm86 maxwell known answers). With .CC a negated operand stops (the carry \
                       of ~x + 1 at x = 0 differs), as does AvgMode 3 (Ryujinx's .PO, envydis's \
                       two negations: the sources disagree; no census word)",
        },
        (Op::Lea | Op::LeaHi, _) => Row::Exact {
            to: "LEA",
            evidence: "Ryujinx's EmitLea gives (SrcA << ImmU5) + the second source and EmitLeaHi \
                       the high word of (SrcC:SrcA) << ImmU5 plus it; SM86 LEA and LEA.HI of \
                       the same operands compute the same. Ryujinx leaves .CC, .X and the \
                       predicate destination unmodeled, so those stop, as does .NEG of A",
        },
        (Op::Xmad, _) => Row::Pseudo {
            name: "XMAD",
            evidence: "Ryujinx's EmitXmad: the selected 16-bit halves of A and B (HiloA, HiloB; \
                       XmadI's Imm16 is B's low half), zero- or sign-extended (ASigned, \
                       BSigned), multiplied, shifted left 16 with PSL, plus C by the C mode \
                       (whole, CLO, CHI, CBCC adds B << 16, CSFU subtracts the halves' sign \
                       bits << 16), with MRG the high half replaced by B's low half; XmadRc \
                       takes B from SrcC and C from the constant, without PSL and MRG. The \
                       translator's XMAD pseudo-instruction computes the same. .X and .CC \
                       stop",
        },
        (Op::Ldg, _) => Row::Exact {
            to: "LDG",
            evidence: "Ryujinx's EmitLdg loads the words of the size (U8, S8, U16, S16, 32, 64, \
                       128 bits) at the 64-bit address of the register pair (.E) plus Imm24 \
                       sign-extended and does not read the cache operation; SM86 LDG.E of the \
                       same size at [Ra.64+imm] is a weak load of the same bytes. Size 7 \
                       (envydis's u b128, Ryujinx's UB128) loads the same four words as B128 \
                       (Ryujinx's GetVectorCount); the sm86 maxwell compute known answers run \
                       every size. A 32-bit address, an RZ base and .CV stop",
        },
        (Op::Stg, _) => Row::Exact {
            to: "STG",
            evidence: "Ryujinx's EmitStg stores the data register's words of the size at the \
                       64-bit address (.E) plus Imm24 and does not read the cache operation; \
                       SM86 STG.E of the same size at [Ra.64+imm] is a weak store of the same \
                       bytes. A 32-bit address and an RZ base stop",
        },
        (Op::SustB, _) => Row::Exact {
            to: "SUST",
            evidence: "Ryujinx's EmitSust (bindless) stores the RGBA mask's components from Dest on at \
                       the coordinates from SrcA on (x, y, then the layer) through the image of the \
                       handle in SrcC, in the image's format; SM86 SUST.P of the same dimension takes \
                       the coordinates from Ra, the data from Rb and the handle from Rc, and the \
                       dimension codes are the same in both (1D, 1D_BUFFER, 1D_ARRAY, 2D, 2D_ARRAY, \
                       3D). The four-component mask only; fewer components, .TRAP and cache \
                       operations other than .WB stop. The census word's fields (Dest R4, SrcA R0, SrcC \
                       R2, 2D, IGN, WB, RGBA) lower to SUST.P.2D.IGN [R0], R4, R2",
        },
        (Op::SuredB, _) => Row::Exact {
            to: "SURED",
            evidence: "Ryujinx's EmitSured (bindless) applies the operation with Dest to the 32-bit \
                       texel at the coordinates from SrcA on of the image of the handle in SrcC and \
                       writes no register; SM86 SURED.D of the same dimension, operation and type \
                       does the same from Ra, Rb and Rc. The operation codes (ADD, MIN, MAX, AND, OR, \
                       XOR) and types (U32, S32) are the same in both. INC, DEC, other types, .BA and \
                       .TRAP stop. The census word's fields (Dest R0, SrcA R10, SrcC R1, 2D, MAX, U32, \
                       IGN) lower to SURED.D.2D.MAX.IGN [R10], R0, R1",
        },
        (Op::Nop, _) => Row::Exact {
            to: "NOP",
            evidence: "Ryujinx's Nop emits nothing and the SM86 translator's NOP emits nothing",
        },
        (Op::Depbar, _) => Row::Exact {
            to: "NOP",
            evidence: "a scoreboard wait orders nothing a SPIR-V invocation can see: Ryujinx's \
                       Depbar emits nothing, as the SM86 translator does for DEPBAR",
        },
        (Op::Bra, _) => Row::Exact {
            to: "BRA",
            evidence: "Ryujinx's Bra branches to the same instruction under the guard; the \
                       target keeps its instruction (word k is Maxwell instruction k). A \
                       condition code test (Ccc) is BRA's own predicate operand: the program's \
                       condition code is four flag predicates past PT (pseudo::CC_Z, CC_N, \
                       CC_C, CC_V) that its .CC forms write as Ryujinx's SetZnFlags and \
                       SetIaddFlags set them, and each test of several flags is a predicate of \
                       its own (pseudo::cc_test_pred) that every flag write computes again with \
                       Ryujinx's GetCondition formula; one-flag tests (EQU, NE, SFT, SFF, HS, \
                       LO, OFT, OFF) read the flag itself, F never branches. The clip state \
                       tests (CSM, FCSM: envytools names, no flag meaning) and .CA, .LMT, .U \
                       stop. Synthetic programs translate whole (tests/flow.rs)",
        },
        (Op::Exit, _) => Row::Exact {
            to: "EXIT",
            evidence: "Ryujinx's Exit returns under the guard and the SM86 translator's EXIT \
                       writes the fragment outputs of the SPH and returns (Ryujinx does the \
                       same at its return); .KEEPREFCOUNT stops. The test FCSM_TR (28) lowers to NOP: \
                       Ryujinx emits no exit for a test other than T, and every vertex program \
                       of a retail census game opens with an unguarded EXIT.FCSM_TR before its \
                       real code, which can only be a position-only pre-pass the console's \
                       GPU runs, not the draw. No known answer has run it on hardware. A flag \
                       test (see BRA) becomes the EXIT's guard; with a guard of its own, and the \
                       other clip state tests, it stops",
        },
        (Op::Kil, _) => Row::Exact {
            to: "KILL",
            evidence: "the same kill-thread instruction (envydis's kil, nvdisasm's KILL); the \
                       SM86 translator demotes, as for every KILL, and Ryujinx terminates \
                       (OpKill), which differs only in the quad's derivatives after the \
                       kill, undefined under OpKill. An unguarded KIL ends its path: the \
                       control-flow pass ends the invocation after it where nothing else \
                       reaches. A flag test (see BRA) becomes the KILL's guard; a guard and a \
                       test together and the clip state tests stop (tests/flow.rs)",
        },
        (Op::Ssy | Op::Pbk, _) => Row::Exact {
            to: "BSSY",
            evidence: "the control-flow pass resolves the reconvergence stack as Ryujinx's \
                       decoder does (pushes propagated into their pops); the push becomes a \
                       BSSY on the barrier of its stack depth with the same target, where the \
                       guest's lanes meet again. A push at two depths stops (tests/flow.rs)",
        },
        (Op::Sync | Op::Brk, _) => Row::Exact {
            to: "BRA",
            evidence: "for one thread a pop is a jump to the entry it pops (a BRK unwinds the \
                       SSY entries above its PBK, as Ryujinx's decoder does); Ryujinx emits a \
                       branch when the pop has one target, and the control-flow pass lowers \
                       only those, under the same guard; on a flag test (see BRA) the BRA takes \
                       the test's predicate as its own. A pop with more than one target or none, \
                       a test on a pop with more than one target and the clip state tests stop \
                       (tests/flow.rs)",
        },
        (Op::Fmul, _) => Row::Exact {
            to: "FMUL",
            evidence: "Ryujinx's Fmul multiplies the same operands (its .NEG negates the \
                       product) and scales by D2 to M8; the rounding mode, .FTZ, .SAT and \
                       scale become the same SM86 modifiers, whose behavior the sm86 known \
                       answers pin (fmul: every mode with and without FTZ, SAT, the scales, \
                       negation). FMUL32I has no mode bits but .FTZ and .SAT. .FMZ, the \
                       condition code and constant offsets from 0x8000 stop. Operands equal \
                       envydis on every census word; whole game programs without MUFU draw \
                       the same bits as ShaderTools' on lavapipe",
        },
        (Op::Fadd, _) => Row::Exact {
            to: "FADD",
            evidence: "Ryujinx's Fadd adds the operands with their .NEG and .ABS; the modes \
                       become SM86's modifiers (fadd known answers: every mode, FTZ, SAT, \
                       negation and absolute value); an immediate's .NEG and .ABS fold into \
                       its sign bit as the operand modifiers act. The condition code and \
                       constant offsets from 0x8000 stop. Operands equal envydis on every \
                       census word; game programs as for FMUL",
        },
        (Op::Ffma, _) => Row::Exact {
            to: "FFMA",
            evidence: "Ryujinx's Ffma is a * b + c with the product's and the addend's \
                       .NEG; FFMA32I adds its destination and the register-constant form \
                       takes the register as b (SM86 FFMA form 3, constant in c). Modes \
                       become SM86's modifiers (ffma known answers); .FMZ, the condition code and \
                       constant offsets from 0x8000 stop. Operands equal envydis on every \
                       census word; game programs as for FMUL",
        },
        (Op::Mufu, _) => Row::Split {
            to: "MUFU",
            pseudo: "MUFU.SAT",
            evidence: "same function numbers (COS, SIN, EX2, LG2, RCP, RSQ, SQRT) and \
                       operand .NEG and .ABS; the SM86 translator's MUFU reproduces the SM86 \
                       unit bit for bit (mufu known answers). Maxwell's unit precision is \
                       console-only: the SM86 model is the pick (inferred, \
                       s2-console-questions; Ryujinx uses the host's functions). .SAT has no \
                       SM86 form: pseudo, the clamp of every saturating float result, \
                       checked on the mufu known answers. RCP64H and RSQ64H stop (no program \
                       of the census uses them). Operands equal envydis on every census word",
        },
        (Op::Rro, _) => Row::Pseudo {
            name: "RRO.SINCOS, RRO.EX2",
            evidence: "SM86 has no range reduction: MUFU.SIN and MUFU.COS take turns and \
                       MUFU.EX2 converts its operand itself. RRO.SINCOS is the operand times \
                       1 / (2 pi) rounded toward zero, as NVIDIA's compiler emits for SM70 \
                       and later in its place, and RRO.EX2 the operand; with the MUFU after \
                       it this is Ryujinx's meaning (sine and cosine of radians, 2^x). The \
                       Maxwell format itself is console-only (inferred, s2-console-questions). \
                       Operands equal envydis on every census word",
        },
        (Op::Mov, Src::Reg) => Row::Exact {
            to: "MOV",
            evidence: "Ryujinx's MovR copies SrcA (bits 20 to 27) to Dest and the SM86 \
                       translator's MOV copies its register; lane mask 0xf only (every census \
                       word), other masks stop; operands equal envydis on every census word",
        },
        (Op::Fmnmx, _) => Row::Exact {
            to: "FMNMX",
            evidence: "Ryujinx's Fmnmx takes the minimum when the predicate holds and the \
                       maximum otherwise, after .NEG and .ABS of both operands; SM86 FMNMX \
                       has the same operands and predicate meaning (an immediate's .NEG and \
                       .ABS fold into its sign bit). The SM86 translator returns the other \
                       operand for one NaN and orders -0 below +0, as PTX defines min and \
                       max; Maxwell's own NaN and signed zero results are console-only \
                       (inferred, s2-console-questions). The condition code and constant \
                       offsets from 0x8000 stop. Operands equal envydis on every census word",
        },
        (Op::Fsetp, _) => Row::Exact {
            to: "FSETP",
            evidence: "Ryujinx's Fsetp compares the operands after .NEG and .ABS with the \
                       same sixteen tests (ordered and unordered), combines the result and \
                       its negation with the source predicate by AND, OR or XOR and writes \
                       both destinations, as the SM86 translator's FSETP does; bit 47 is \
                       .FTZ (envydis; Ryujinx's form also calls it the condition code bit, \
                       which FSETP never writes). An invalid boolean operation and constant \
                       offsets from 0x8000 stop. Operands equal envydis on every census word",
        },
        (Op::Fset, _) => Row::Exact {
            to: "FSET",
            evidence: "Ryujinx's Fset compares the operands after .NEG and .ABS with the same \
                       sixteen tests, combines the result with the source predicate by AND, \
                       OR or XOR and writes all ones, or 1.0 with .BF, where it holds, as the \
                       SM86 translator's FSET does (bit 55 is .FTZ). .CC writes the zero and \
                       sign flags of the 32-bit result (FSET.CCZ, see BRA): Ryujinx's \
                       SetZnFlags for the all-ones form and SetFPZnFlags for .BF, which give \
                       the same flags for 1.0 and 0. An \
                       invalid boolean operation and constant offsets from 0x8000 stop. \
                       Operands equal envydis on every census word",
        },
        (Op::Iset, _) => Row::Pseudo {
            name: "ISET",
            evidence: "Ryujinx's Iset compares the operands (signed when bit 48 is set) with the same eight \
                       tests, combines the result with the source predicate by AND, OR or XOR and writes \
                       all ones, or 1.0 with .BF, where it holds, else 0: SM86 has no ISET, so it is a \
                       pseudo-instruction of the translator that does what FSET does for the integer \
                       compare (FSET's own SM86 known answers). .CC writes the zero and sign flags of the \
                       result (see BRA); .X and an invalid boolean operation stop",
        },
        (Op::Imnmx, _) => Row::Exact {
            to: "IMNMX",
            evidence: "Ryujinx's Imnmx takes the minimum of the sources (signed when bit 48 is set) where \
                       the possibly inverted source predicate holds and the maximum elsewhere, as the \
                       SM86 translator's IMNMX (its predicate picks the minimum, mods .U32). The \
                       extended modes (XMode) and the condition code stop. Operands equal envydis on \
                       every census word",
        },
        (Op::Hadd2, _) => Row::Split {
            pseudo: "HADD2.MRG_H0, HADD2.MRG_H1",
            to: "HADD2",
            evidence: "Ryujinx's Hadd2 adds the two binary16 halves of the sources (negation, absolute value and \
                       a half swizzle on each, an immediate holding each half without its low 6 bits) with \
                       .FTZ and .SAT, as the SM86 translator's HADD2 (its known answers). The F32 output \
                       (OFmt 1) is SM86 HADD2.F32, the low lanes' sum as one float (Ryujinx's GetHalfPacked \
                       takes results[0]); the merge outputs (MRG_H0, MRG_H1) write one half and keep the \
                       destination's other half (GetHalfPacked), the pseudo-instruction HADD2.MRG_H0 or \
                       .MRG_H1. An F32 source swizzle, the 32-bit immediate and the constant forms stop",
        },
        (Op::Hsetp2, _) => Row::Exact {
            to: "HSETP2",
            evidence: "Ryujinx's Hsetp2 compares each half with the form's test, combines each result with the \
                       source predicate by AND, OR or XOR, and with .H_AND takes both halves together (the \
                       second predicate their negation), as the SM86 translator's HSETP2. The constant form and \
                       an F32 swizzle stop",
        },
        (Op::Shfl, _) => Row::Exact {
            to: "SHFL",
            evidence: "Ryujinx's Shfl takes the lane or delta from B and the clamp (bits 0 to 4) and segment \
                       mask (bits 8 to 12) from C, in the PTX encoding SM86 shares, with the in-range \
                       predicate: the SM86 translator's SHFL (its known answers) reads the same operands",
        },
        (Op::Fswzadd, _) => Row::Exact {
            to: "FSWZADD",
            evidence: "Ryujinx's Fswzadd adds the operands with a per-lane control of the quad: the SM86 \
                       translator's FSWZADD does the same with the lanes' order reversed in the control byte, \
                       which the lowering reverses. INFERRED for the order, not run on hardware; the condition \
                       code stops",
        },
        (Op::Tld4, _) => Row::Exact {
            to: "TLD4",
            evidence: "Ryujinx's Tld4 gathers the chosen component of the four texels at the coordinates in Ra \
                       (the reference and offsets in Rb) from the bound texture TidB, with the same offset \
                       modes and depth compare as TLD4S, whose lowering has its row; the dimension and write \
                       mask are TEX's. .LC, .NDV and a sparse predicate stop",
        },
        (Op::Lop3, _) => Row::Exact {
            to: "LOP3",
            evidence: "Ryujinx's Lop3 evaluates the 8-bit table over the three sources (a = 0xf0, b = 0xcc, \
                       c = 0xaa) as the SM86 translator's LOP3.LUT does; the register form's not-zero \
                       predicate result is LOP3's own. The register form's table is bits 28 to 35 and the \
                       others' bits 48 to 55. .X, the condition code and other predicate results stop",
        },
        (Op::R2p, _) => Row::Exact {
            to: "R2P",
            evidence: "Ryujinx's EmitR2p sets each predicate P0 to P6 whose mask bit n is set to bit n plus \
                       8 times ByteSel of Ra and keeps the others; the SM86 translator's R2P PR, Ra.Bk, mask \
                       does the same (Ra shifted right by 8k, mask bit n selects bit n), as the sm86 known \
                       answers that load predicates with R2P rely on. The mask is the register, the \
                       immediate sign extended from 20 bits or the constant. Ccpr (the condition code \
                       destination) stops",
        },
        (Op::Bfe, _) => Row::Pseudo {
            name: "BFE",
            evidence: "SM86 has no BFE (it has SGXT and BMSK): a translator pseudo-instruction of Ryujinx's \
                       Bfe, whose control word has the start in bits 0 to 7 and the length in bits 8 to 15, \
                       .BREV reversing the source first, .S32 sign extending, and a length of 0 giving 0. \
                       INFERRED from Ryujinx and the census programs' use, not run on hardware: the case of \
                       a field reaching past bit 31 takes the sign for a signed read. The condition code stops",
        },
        (Op::Bfi, _) => Row::Pseudo {
            name: "BFI",
            evidence: "SM86 has no BFI: a translator pseudo-instruction of Ryujinx's Bfi (the base C with the low \
                       length bits of A put at the start; start and length from the control word as BFE). \
                       The register-constant form takes the control from SrcC and the base from the \
                       constant (Ryujinx's BfiRc, envydis's operand order). INFERRED from Ryujinx, not run on \
                       hardware. The condition code stops",
        },
        (Op::Psetp, _) => Row::Pseudo {
            name: "PSETP",
            evidence: "SM86 has PLOP3, which takes a lookup table: PSETP is a pseudo-instruction of the same \
                       logic as Ryujinx's Psetp, Pd = (A opAB B) opC C and Pd2 = (!(A opAB B)) opC C (the \
                       convention of FSETP and ISETP, whose SM86 forms have known answers)",
        },
        (Op::Sel, _) => Row::Exact {
            to: "SEL",
            evidence: "Ryujinx's Sel picks the first source where the (possibly inverted) \
                       predicate holds and the second elsewhere, as the SM86 translator's \
                       SEL; the second source is a register, an immediate or a constant. \
                       Operands equal envydis on every census word",
        },
        (Op::Isetp, _) => Row::Exact {
            to: "ISETP",
            evidence: "Ryujinx's Isetp compares the operands (signed when bit 48 is set, \
                       unsigned otherwise) with the same eight tests, combines the result \
                       and its negation with the source predicate by AND, OR or XOR and \
                       writes both destinations, as the SM86 translator's ISETP. The \
                       extended compare (.X, a carry from the condition code) and an invalid \
                       boolean operation stop. Operands equal envydis on every census word",
        },
        (Op::Ldc, _) => Row::Exact {
            to: "LDC",
            evidence: "Ryujinx's Ldc reads `c[bank][Ra + offset]` of the given size (the \
                       register is the index, RZ for none) and the SM86 translator's LDC \
                       reads the same bank, signed 16-bit offset and index; the plain \
                       address mode only (the indexed and segmented modes stop). Operands \
                       equal envydis on every census word",
        },
        (Op::Shl, _) => Row::Exact {
            to: "SHF",
            evidence: "SHL is SHF.L.U32 with RZ in the high word: both take a count of 32 or \
                       more to zero without .W and the count modulo 32 with it (.W is bit 39); \
                       Ryujinx's Shl masks the count to five bits under .M and gives zero from \
                       32 up otherwise. .X and the condition code stop. Operands equal envydis \
                       on every census word",
        },
        (Op::Shr, _) => Row::Exact {
            to: "SHF",
            evidence: "SHR is SHF.R.U32.HI (S32 when signed) with RZ in the low word: the high \
                       word of the 64-bit shift is the 32-bit shift, which clamps the count at \
                       32 (zero or the sign) without .W and wraps it with it, as Ryujinx's Shr. \
                       .X, .BREV and the condition code stop. Operands equal envydis on every \
                       census word",
        },
        (Op::Lop, _) => Row::Exact {
            to: "LOP3",
            evidence: "LOP and LOP32I are LOP3.LUT over the two sources and RZ with the \
                       lookup table of AND, OR, XOR or pass-B after each source's inversion \
                       (a = 0xf0, b = 0xcc), which Ryujinx's Lop evaluates the same way. A \
                       predicate result other than not-zero (LOP3's own predicate output: the result is not zero), .X and the condition code stop. Operands equal \
                       envydis on every census word",
        },
        (Op::S2r, _) => Row::Split {
            to: "S2R, MOV",
            pseudo: "S2R.YDIR",
            evidence: "the lane id (0), thread ids (0x21 to 0x23), workgroup ids (0x25 to \
                       0x27) and lane masks (EQ, LT, LE, GT, GE: 0x38 to 0x3c) are SM86 S2R of \
                       the same register: Ryujinx's S2r reads them as ThreadId, CtaId, the \
                       subgroup id and masks, envydis names the same numbers (laneid, tid.x, \
                       ctaid.x, eqmask...), and both warps are 32 lanes (sm86 maxwell compute \
                       known answers). The W scale factors (SR_WSCALEFACTOR_XY and _Z) read \
                       1.0 unless the viewport scales W, which this runtime never sets; every \
                       census vertex program reads them in its cull pass only, to test the \
                       clip planes (inferred from the programs' code, not run on hardware): \
                       MOV of 1.0. SR_Y_DIRECTION (0x12) is the pseudo-instruction S2R.YDIR: \
                       1.0, or -1.0 where the draw negates Y (the 3D window origin's NegateY, \
                       Ryujinx's YControl; NVN sets it for the lower-left window origin mode; \
                       yuzu's EmitYDirection), a specialization constant the runtime sets from \
                       the device's origin mode (Ryujinx itself reads 1.0, a TODO). Other \
                       special registers stop",
        },
        (Op::Vote, _) => Row::Exact {
            to: "VOTE",
            evidence: "Ryujinx's Vote writes the vote (ALL, ANY, EQ) of the possibly inverted \
                       source predicate over the warp's active lanes to VpDest and their \
                       ballot to Dest (RZ for none); envydis's vote prints the same fields \
                       (mode at 48, REG_00, PRED45, pred39) and nouveau's emitVOTE writes them \
                       there; SM86 VOTE Rd, Pd, Ps of the same mode is the same vote over a \
                       32-lane warp (sm86 maxwell compute known answers)",
        },
        (Op::Flo, _) => Row::Exact {
            to: "FLO",
            evidence: "Ryujinx's EmitFlo gives the index of the most significant set bit of the \
                       source, inverted with bit 40 (envydis's inv, nouveau's emitINV(0x28)), \
                       the signed form's of the first bit that differs from the sign, \
                       0xffffffff for none, and with .SH (bit 41) 31 less it; SM86 FLO and \
                       FLO.SH compute the same (sm86 maxwell known answers). .SH of a signed \
                       source (Ryujinx drops the sign there) and .CC stop",
        },
        (Op::Popc, _) => Row::Exact {
            to: "POPC",
            evidence: "Ryujinx's EmitPopc counts the set bits of the source, inverted with bit \
                       40 (envydis's inv, nouveau's emitINV(0x28)); SM86 POPC of the same \
                       possibly inverted operand counts the same (sm86 maxwell known answers)",
        },
        (Op::Lds | Op::Sts, _) => Row::Exact {
            to: "LDS, STS",
            evidence: "Ryujinx's EmitLoad and EmitStore read and write shared memory at Ra \
                       (RZ for none) plus Imm24 sign-extended, of the size (U8, S8, U16, S16, \
                       32, 64, 128 bits); SM86 LDS and STS of the same size at the same byte \
                       address do the same (sm86 maxwell compute known answers). LDS.U (bit \
                       44, envydis's u) marks a warp-uniform address, which Ryujinx does not \
                       read and which changes no value; a negative address without a \
                       register stops",
        },
        (Op::Atoms, _) => Row::Exact {
            to: "ATOMS",
            evidence: "Ryujinx's Atoms applies the operation (ADD, MIN, MAX, INC, DEC, AND, \
                       OR, XOR, EXCH; nouveau's NV50_IR_SUBOP_ATOM numbers) of the type \
                       (U32, S32) to the shared word at Ra plus Imm22 words sign-extended \
                       (nouveau's emitADDR(0x08, 0x1e, 22, 2) keeps the byte offset shifted \
                       right 2) and returns the old value; SM86 ATOMS of the same operation, \
                       type and byte address does the same at workgroup scope, INC and DEC as \
                       PTX's atom defines them (sm86 maxwell compute known answers). The \
                       64-bit types and SAFEADD stop",
        },
        (Op::Atom, _) => Row::Exact {
            to: "ATOMG",
            evidence: "Ryujinx's Atom applies the operation to the word at the 64-bit address \
                       (.E) plus Imm20 sign-extended and returns the old value; nouveau's \
                       emitATOM numbers the types U32 0, S32 1, U64 2, F32 3, S64 5 and the \
                       operations as Ryujinx's AtomOp, and envydis's atom reads the same \
                       fields. SM86 ATOMG.E of the same operation and type at [Ra.64+imm] does \
                       the same at device scope: ADD, MIN, MAX, AND, OR, XOR, EXCH of every \
                       integer type, INC and DEC of 32-bit words and ADD.F32.FTZ.RN, as PTX's \
                       atom defines each (sm86 maxwell compute known answers). Type 4 (F16x2 \
                       to Ryujinx, B128 to nouveau), a 32-bit address, an RZ base and SAFEADD \
                       stop",
        },
        (Op::Red, _) => Row::Exact {
            to: "RED",
            evidence: "Ryujinx's Red is Atom without a result (operation at 23, type at 20, \
                       data register at 0, as nouveau's emitRED writes them); SM86 RED.E of the \
                       same operation and type at [Ra.64+imm] (sm86 maxwell compute known \
                       answers). Ryujinx adds Imm20 unsigned where Atom sign-extends it, so an \
                       offset with bit 19 set stops, as do the cases ATOM stops",
        },
        (Op::AtomCas | Op::AtomsCas, _) => Row::Stop {
            reason: "compare-and-swap: Ryujinx has no emitter for it, and nouveau's \
                     handleCasExch says the Maxwell instruction sometimes returns the new \
                     value instead of the old one, so its result is not settled",
        },
        (Op::Bar, _) => Row::Exact {
            to: "BAR",
            evidence: "Ryujinx's Bar emits a workgroup barrier for SYNC (BarOp 0); envydis's \
                       bar reads the barrier id as the immediate at 8 when bit 44 is set (else \
                       the register) and the thread count as the immediate at 20 when bit 43 \
                       is set (else the register there), and its sync has bit 39 set, which \
                       the source predicate PT gives. SM86 BAR.SYNC is the same workgroup \
                       barrier (sm86 maxwell compute known answers). A thread count, ARV, \
                       RED, SCAN, SYNCALL and a source predicate other than PT stop",
        },
        (Op::Membar, _) => Row::Exact {
            to: "MEMBAR",
            evidence: "Ryujinx's Membar is a workgroup memory barrier for CTA and a device one \
                       for GL, SYS and VC; SM86 MEMBAR of the same scope (CTA, GPU, SYS, VC) \
                       is the same acquire-release fence in the translator (SYS listed \
                       inexact as there). An invalidation (Ivall) stops",
        },
        (Op::Vmnmx, _) => Row::Pseudo {
            name: "VMNMX",
            evidence: "SM86 has no video min/max: a pseudo-instruction of Ryujinx's Vmnmx, the \
                       maximum (bit 56 set) or minimum of A and B each extended from its \
                       select (byte, half or word, signed or unsigned; B the register or \
                       Imm16, sign-extended where its select is signed), then the secondary \
                       operation with C (merge into C's high or low half, byte 0 or 2, add, \
                       minimum or maximum signed by DFormat). INFERRED from Ryujinx: envydis \
                       names the selects and secondary operations but not bit 56. Operands \
                       of different signedness, .SAT and .CC stop (sm86 maxwell known \
                       answers)",
        },
        (Op::Votevtg, _) => Row::Exact {
            to: "NOP",
            evidence: "VOTE.VTG votes the clip tests of a primitive's vertices and writes \
                       no register; its result is read only by the EXIT.FCSM_TR that follows \
                       it, which a draw never takes (see EXIT), so it has no effect on a draw \
                       (inferred from the programs' code, not run on hardware)",
        },
        (Op::I2f, _) => Row::Split {
            to: "I2F",
            pseudo: "I2F.IABS, I2F.INEG",
            evidence: "same source sizes, signedness, byte or half selection and rounding \
                       modes (i2f known answers); Ryujinx's I2F extracts the selected byte or \
                       half and converts with the mode. Maxwell's integer .ABS and .NEG of a \
                       32-bit source have no SM86 form: pseudo, wrapping absolute value then \
                       negation before the conversion, as Ryujinx. F16 and F64 results, 64-bit \
                       sources, .ABS or .NEG of smaller sources and the condition code stop. \
                       Operands equal envydis on every census word",
        },
        (Op::F2i, _) => Row::Exact {
            to: "F2I",
            evidence: "same destination sizes and signedness, rounding (nearest even, floor, \
                       ceiling, toward zero), .FTZ and operand .NEG and .ABS; out of range \
                       values saturate on both (f2i known answers). A NaN gives 0: the SM86 \
                       word sets .NTZ, which ptxas adds for PTX's cvt (NaN to 0) on SM70 and \
                       later, while Maxwell's F2I has no such bit (envydis, Mesa NAK's SM50 \
                       encoder) and is taken to give 0 itself (inferred, \
                       s2-console-questions). F16 and F64 sources and the condition code \
                       stop. Operands equal envydis on every census word",
        },
        (Op::F2f, _) => Row::Split {
            to: "FRND",
            pseudo: "FRND.SAT",
            evidence: "F2F.F32.F32 with an integer rounding (nearest even, floor, ceiling, \
                       toward zero) is SM86 FRND with the same rounding, .FTZ and operand \
                       .NEG and .ABS (frnd known answers); Ryujinx's F2f rounds the same way. \
                       .SAT is the pseudo-instruction FRND.SAT: Ryujinx saturates the rounded \
                       result (FPSaturate after the round), the clamp of every saturating float \
                       result (NaN to 0). Conversions between formats, F32 to F32 without an \
                       integer rounding and the condition code stop. Operands equal envydis on \
                       every census word",
        },
        (Op::Ast, _) => Row::Exact {
            to: "AST",
            evidence: "same fields (offset, data register, vertex register, size, .P); \
                       Ryujinx's Ast and the SM86 translator write the same attribute map as \
                       for ALD; a register in the address stops. Operands equal envydis on \
                       every census word",
        },
        (Op::Texs, _) => Row::Exact {
            to: "TEX",
            evidence: "TEX.SCR on the bound handle `c[2][TidB * 4]` (every NVN1 driver writes 2 to the \
                       texture constant buffer index, 3D method 0x982; census TidB values are the \
                       even words from 0x20, the low words of NVN's 64-bit handles). Ryujinx's \
                       TEXS reads each target's sources from Ra, Ra + 1, Rb, Rb + 1 in the order \
                       the SM86 translator's .SCR split takes them (array index, coordinates, LOD, \
                       depth reference) and writes the components of its write-mask table to Rd, \
                       Rd + 1, Rd2, Rd2 + 1 as SM86 TEX does. Target and components equal envydis \
                       on every census word. An explicit LOD with a depth compare and the array \
                       depth compare (Ryujinx reads the reference before the LOD; no census word) \
                       and an empty write mask stop",
        },
        (Op::Tex | Op::TexB, _) => Row::Exact {
            to: "TEX",
            evidence: "SM86 TEX on the bound handle `c[2][TidB * 4]` (TEX) or a register handle \
                       (TEX.B), same dimension, LOD mode (none, LZ, LB, LL), offsets, depth \
                       compare and component mask. Ryujinx's TEX takes the array index and \
                       coordinates from Ra on and the handle, LOD or bias, offsets and depth \
                       reference from Rb on, the order the SM86 translator reads; Maxwell \
                       writes the components to Rd on, SM86 to Rd, Rd + 1, Rd2 = Rd + 2, \
                       Rd + 3. Operands equal envydis on every census word. .LC, the array LOD \
                       modes, .NDV, a sparse predicate and the 3D array stop",
        },
        (Op::Tld4s, _) => Row::Exact {
            to: "TLD4",
            evidence: "TLD4.SCR of a 2D texture on `c[2][TidB * 4]` with the same component, \
                       offsets (six bits per coordinate in both) and depth compare; Ryujinx's \
                       TLD4S reads coordinates, offsets and reference from Ra, Ra + 1, Rb, \
                       Rb + 1 in the order .SCR splits them and writes four components (two \
                       with Rd2 RZ). Operands equal envydis on every census word",
        },
        (Op::Tlds, _) => Row::Exact {
            to: "TLD",
            evidence: "TLD.SCR on `c[2][TidB * 4]` with each target's dimension, LOD mode, \
                       offsets and sample; Ryujinx's TLDS reads each target's sources from Ra, \
                       Ra + 1, Rb, Rb + 1 in the order .SCR splits them. The 2D array target \
                       (8, LZ) reads the layer from Ra and the coordinates from Rb and Rb + 1 \
                       (Ryujinx's Texture2DArrayLodZero; nouveau's constraints for TXF.A2D keep \
                       the layer alone and condense the coordinates), the split \
                       Tex::scr_first_alone. Operands equal envydis on every census word",
        },
        (Op::TldB, _) => Row::Exact {
            to: "TLD",
            evidence: "TLD.B with the same dimension, LOD mode (LZ, LL), offsets and sample; \
                       Ryujinx's TLD reads the layer and coordinates from Ra on and the \
                       handle, LOD, offsets and sample from Rb on, as the SM86 translator. \
                       Operands equal envydis on every census word. .CL, a sparse predicate \
                       and the 3D array stop",
        },
        (Op::Tmml | Op::TmmlB, _) => Row::Exact {
            to: "TMML",
            evidence: "SM86 TMML.LOD on the bound handle `c[2][TidB * 4]` (TMML) or a register handle (TMML.B) \
                       with the same dimension and component mask. Ryujinx's EmitTmml (Maxwell) and ATmml \
                       (Ampere) read the array index and coordinates from Ra on and the handle from Rb, and give \
                       both the same result: component 0 the LOD relative to the base level, component 1 the \
                       level accessed (GLSL's y and x), each times 256 converted to an integer, z and w 0. \
                       Maxwell writes the components to Rd on, SM86 to Rd, Rd + 1, Rd2 = Rd + 2, Rd + 3. \
                       Operands equal envydis on every census word. .NDV and the 3D array stop",
        },
        (Op::Txq | Op::TxqB, _) => Row::Exact {
            to: "TXQ",
            evidence: "TXQ TEX_HEADER_DIMENSION on `c[2][TidB * 4]` or a register handle with \
                       the same component mask; Ryujinx's TXQ reads the handle (bindless) and \
                       the level from Ra on, as the SM86 translator. Operands equal envydis on \
                       every census word. Other queries stop",
        },
        (Op::Fcmp, _) => Row::Pseudo {
            name: "FCMP",
            evidence: "SM86 has no FCMP: Rd = A where C cmp 0.0 holds, else B (Ryujinx's EmitFcmp; nouveau's \
                       emitFCMP compares its third source and reverses the test to negate it), the comparison \
                       FSETP's (its known answers) with .FTZ flushing a denormal C, the chosen bits moved \
                       unchanged. B is the register, the Imm20 float or the constant, and in the \
                       register-constant form B is SrcC and C the constant (Ryujinx's FcmpRc)",
        },
        (Op::Icmp, _) => Row::Pseudo {
            name: "ICMP",
            evidence: "SM86 has no ICMP: Rd = A where C cmp 0 holds, else B (Ryujinx's EmitIcmp, the compared \
                       source the third, signed unless the Signed bit is clear), the comparison ISETP's (its \
                       known answers), the chosen word moved unchanged. B is the register, the Imm20 sign \
                       extended or the constant, and in the register-constant form B is SrcC and C the \
                       constant (Ryujinx's IcmpRc)",
        },
        (Op::I2i, _) => Row::Pseudo {
            name: "I2I.MAXWELL",
            evidence: "SM86 I2I narrows with saturation only: a pseudo-instruction of Ryujinx's EmitI2I, the \
                       selected byte or half (ByteSel, nouveau's emitI2I field 41) zero- or sign-extended, its \
                       wrapping absolute value and negation, with .SAT a clamp to the destination type, and \
                       with .CC the zero and sign flags (SetZnFlags; see BRA). An 8 or 16-bit destination \
                       without .SAT (Ryujinx writes the whole word), .SAT between signed and unsigned types \
                       (Ryujinx clamps a negative source as unsigned), odd selections of a 16-bit source and \
                       64-bit types stop",
        },
        (Op::Iadd3, _) => Row::Split {
            to: "IADD3",
            pseudo: "IADD3.RS, .LS, .AH0 to .CH1",
            evidence: "Ryujinx's EmitIadd3: each source's half (whole, low, high, zero-extended) negated, A + B, \
                       shifted right or left 16 (Lrs), plus C, every step wrapping; a plain sum is SM86 IADD3 \
                       of the same negated sources, the shift and halves the pseudo-instruction. envydis \
                       (gm107.c iadd3) names the same rs/ls and h0/h1 bits. .X and the condition code stop",
        },
        (Op::Csetp, _) => Row::Pseudo {
            name: "PSETP",
            evidence: "Ryujinx's Csetp: Pd = test bop Ps and Pd2 = !test bop Ps for the condition code test \
                       (GetCondition, see BRA), the PSETP pseudo-instruction's A AND PT then combined with \
                       Ps. .CC and the clip state tests stop",
        },
        (Op::Ldl | Op::Stl, _) => Row::Exact {
            to: "LDL, STL",
            evidence: "Ryujinx's EmitLdl and EmitStl read and write the thread's local memory at Ra (RZ for \
                       none) plus Imm24, of the size (U8, S8, U16, S16, 32, 64, 128 bits), as SM86 LDL and \
                       STL at the same byte address; the cache operation is not read",
        },
        (Op::Pcnt | Op::Cont, _) => Row::Stop {
            reason: "PCNT and CONT: no program of the census uses them",
        },
        (Op::Cal | Op::Ret | Op::Pret | Op::Jcal, _) => Row::Stop {
            reason: "subroutine call or return: the SM86 translator inlines CALL.REL through a \
                     return address register Maxwell does not have",
        },
        (Op::Brx, _) => Row::Exact {
            to: "BRX",
            evidence: "Ryujinx's Brx jumps to the address after the instruction plus the offset plus the \
                       register, which comes from the table of constant bank 1; the SM86 translator's BRX \
                       is the same jump with the cases at Maxwell's addresses (BRX.MAXWELL; a jump to a \
                       bundle's start runs its first instruction). The cases are exact: the words of the \
                       bank window the program's key covers (the table of the clamp, scale, load form, \
                       else every nonzero window word that is a code address), so a bank that differs \
                       is another program, and a table entry that is no instruction, a table past the \
                       window, a guard, a condition code test, .CA, .LMT and a program without its bank \
                       stop. The bank window is the first 0x100 bytes of the bank, after the code at \
                       the next 0x100 (the scan's layout rule, which the key checks at run time)",
        },
        (Op::Jmx | Op::Jmp, _) => Row::Stop {
            reason: "indirect jump: its targets are in the program's constant bank 1, which the \
                     scan does not carry",
        },
        _ => UNCHECKED,
    }
}

/// Every form once, in the order of [`ENCODINGS`].
pub fn forms() -> Vec<(Op, Src)> {
    let mut out: Vec<(Op, Src)> = Vec::new();
    for e in &ENCODINGS {
        if !out.contains(&(e.op, e.src)) {
            out.push((e.op, e.src));
        }
    }
    out
}

fn src_name(src: Src) -> &'static str {
    match src {
        Src::None => "",
        Src::Reg => "R",
        Src::Imm => "I",
        Src::CBuf => "C",
        Src::RegCBuf => "RC",
        Src::Imm32 => "32I",
    }
}

/// The table as Markdown: per form its row kind, target and evidence.
pub fn markdown() -> String {
    let mut s = String::from(
        "# Maxwell lowering table\n\n\
         Written by `RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering`\n\
         from `src/lower/table.rs`; do not edit by hand. Each Maxwell form is\n\
         lowered to exactly one SM86 form, handled as a pseudo-instruction,\n\
         split between the two by case, or a stop. A form is lowered only\n\
         with evidence that both behave the same in every case it lowers;\n\
         the cases the evidence does not cover stop with their own reason.\n\n\
         The lowering builds the translator's instruction of the SM86 form\n\
         directly, as the SM86 decoder gives it (no SM86 word is encoded), so\n\
         an exact row rests on three things: what the Maxwell form does\n\
         (Ryujinx's emitter, and envydis's operands on every census word);\n\
         that the built instruction has the same operands and modifiers,\n\
         which `tests/lowering.rs` pins as text in nvdisasm's spelling of the\n\
         SM86 form (each text was checked against nvdisasm when the lowering\n\
         still encoded SM86 words); and what the translator does with that\n\
         instruction, which the SM86 known answers (`gpus/sm86/kat`, an RTX\n\
         3090) pin. A pseudo row rests on the first and on the translator's\n\
         handling in `relift_gpu_nv::translate::pseudo`.\n\n\
         | form | row | to | evidence or reason |\n|---|---|---|---|\n",
    );
    let (mut exact, mut split, mut pseudo, mut stop) = (0, 0, 0, 0);
    for (op, src) in forms() {
        let name = match src_name(src) {
            "" => op.name().to_string(),
            k => format!("{} {k}", op.name()),
        };
        let line = match row(op, src) {
            Row::Exact { to, evidence } => {
                exact += 1;
                format!("| {name} | exact | {to} | {evidence} |")
            }
            Row::Split {
                to,
                pseudo: p,
                evidence,
            } => {
                split += 1;
                format!("| {name} | exact and pseudo | {to}; {p} | {evidence} |")
            }
            Row::Pseudo { name: p, evidence } => {
                pseudo += 1;
                format!("| {name} | pseudo | {p} | {evidence} |")
            }
            Row::Stop { reason } => {
                stop += 1;
                format!("| {name} | stop | | {reason} |")
            }
        };
        let _ = writeln!(s, "{line}");
    }
    let _ = write!(
        s,
        "\n{} forms: {exact} exact, {split} exact and pseudo, {pseudo} pseudo, {stop} stop.\n",
        exact + split + pseudo + stop
    );
    s
}
