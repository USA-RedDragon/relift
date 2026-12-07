use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::lower::table::{Row, forms, markdown, row};
use relift_gpu_sm53::lower::{Lowered, lower};
use relift_gpu_sm53::{Inst, Op, Src};

const PATH: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/LOWERING.md");

#[test]
fn lowering_md_is_current() {
    let want = markdown();
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(PATH), want.as_bytes())
            .expect("LOWERING.md is writable");
    }
    let have = std::fs::read_to_string(PATH).unwrap_or_default();
    assert!(
        have == want,
        "gpus/sm53/LOWERING.md is stale; run RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering"
    );
}

#[test]
fn every_encoding_has_a_row_with_its_reason() {
    for e in &ENCODINGS {
        assert!(forms().contains(&(e.op, e.src)));
        match row(e.op, e.src) {
            Row::Exact { to, evidence } => assert!(!to.is_empty() && !evidence.is_empty()),
            Row::Pseudo { name, evidence } => assert!(!name.is_empty() && !evidence.is_empty()),
            Row::Split {
                to,
                pseudo,
                evidence,
            } => assert!(!to.is_empty() && !pseudo.is_empty() && !evidence.is_empty()),
            Row::Stop { reason } => assert!(!reason.is_empty()),
        }
    }
}

#[test]
fn a_program_names_each_form_that_stops_once() {
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30, 0);
    let masked = 0x0100_0000_0007_0000u64;
    let mov = masked | 0xf000;
    let exit = 0xe300_0000_0007_000fu64;
    let unchecked = maxwell(Op::Al2p, Src::None, &[]).word;
    for w in [0u64, masked, mov, masked, unchecked, unchecked, exit, exit] {
        b.extend(w.to_le_bytes());
    }
    let p = relift_gpu_sm53::Program::parse(&b).expect("parses");
    let s = relift_gpu_sm53::lower::stops(&p);
    let names: Vec<(&str, u64, &str)> = s.iter().map(|x| (x.op.name(), x.at, x.reason)).collect();
    assert_eq!(
        names,
        [
            ("MOV", 8, "MOV32I with a lane mask other than 0xf"),
            ("AL2P", 40, "no semantic check yet")
        ]
    );
}

/// A Maxwell word of the encoding `op`/`src` with `fields` set (by
/// Ryujinx's field names) and the guard predicate PT.
fn maxwell(op: Op, src: Src, fields: &[(&str, u64)]) -> Inst {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (op, src))
        .expect("an encoding");
    let mut w = e.bits;
    for &(name, v) in fields.iter().chain(&[("Pred", 7)]) {
        let f = e.form.field(name).expect("a field");
        for &(shift, mask) in f.parts {
            let v = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                v & mask
            };
            w = (w & !(mask << shift)) | (v << shift);
        }
    }
    Inst::decode(w, 8).expect("decodes")
}

/// The text of a lowering: an exact row's instruction in nvdisasm's
/// spelling of its SM86 form.
fn sm86_text(l: &Lowered) -> String {
    match l {
        Lowered::Exact(i) => i.to_string(),
        Lowered::Pseudo(i) => format!("pseudo {i}"),
        Lowered::Stop(r) => format!("stop: {r}"),
    }
}

#[test]
fn checked_forms_lower_to_these_sm86_instructions() {
    let rz = ("SrcA", 255);
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Lop3,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("SrcC", 4),
                    ("Imm", 0xe8),
                ],
            ),
            "LOP3.LUT R1, R2, R3, R4, 0xe8, !PT",
        ),
        (
            maxwell(
                Op::Lop3,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("PredicateOp", 3),
                    ("DestPred", 2),
                    ("Imm", 0x80),
                ],
            ),
            "LOP3.LUT P2, R1, R0, R0, R0, 0x80, !PT",
        ),
        // Scarlet's four vertex programs (1c64ff71, 2253a56c, cdc54c06, e6f488e8) load P0 and P1 this way.
        (
            maxwell(Op::R2p, Src::Imm, &[("SrcA", 7), ("Imm20", 3)]),
            "R2P PR, R7, 0x3",
        ),
        (
            maxwell(
                Op::R2p,
                Src::Reg,
                &[("SrcA", 2), ("SrcB", 5), ("ByteSel", 2)],
            ),
            "R2P PR, R2.B2, R5",
        ),
        (
            maxwell(Op::R2p, Src::Imm, &[("SrcA", 7), ("Imm20", 0xf_ffff)]),
            "R2P PR, R7, 0xffffffff",
        ),
        (
            maxwell(Op::R2p, Src::Imm, &[("SrcA", 7), ("Imm20", 3), ("Ccpr", 1)]),
            "stop: R2P into the condition code",
        ),
        (
            maxwell(
                Op::Tld4,
                Src::None,
                &[("Dest", 4), ("Ndv", 1), ("DestPred", 7)],
            ),
            "stop: TLD4 with .LC, .NDV or a sparse predicate",
        ),
        (
            maxwell(
                Op::Tld4,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("TexComp", 1),
                    ("WMask", 0xf),
                    ("Dim", 1),
                    ("DestPred", 7),
                    ("Toff", 1),
                ],
            ),
            "TLD4.G.AOFFI R6, R4, R2, R3, 0x2, 0x0, ARRAY_1D",
        ),
        (
            maxwell(
                Op::Mov,
                Src::Imm32,
                &[("Dest", 3), ("Imm32", 0x3f80_0000), ("QuadMask", 0xf)],
            ),
            "MOV R3, 0x3f800000",
        ),
        (
            maxwell(Op::Mov, Src::Imm32, &[("Dest", 3), ("QuadMask", 0x3)]),
            "stop: MOV32I with a lane mask other than 0xf",
        ),
        (
            maxwell(
                Op::Mov,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("CbufSlot", 3),
                    ("CbufOffset", 0x44),
                    ("QuadMask", 0xf),
                ],
            ),
            "MOV R1, c[0x3][0x110]",
        ),
        (
            maxwell(
                Op::Mov,
                Src::CBuf,
                &[("Dest", 1), ("CbufOffset", 0x2000), ("QuadMask", 0xf)],
            ),
            "stop: constant offset at or above 0x8000 (SM86 reads it as negative)",
        ),
        (
            maxwell(
                Op::Ald,
                Src::None,
                &[("Dest", 4), rz, ("SrcB", 255), ("Imm11", 0x84)],
            ),
            "ALD R4, a[0x84]",
        ),
        (
            maxwell(
                Op::Ald,
                Src::None,
                &[
                    ("Dest", 4),
                    rz,
                    ("SrcB", 9),
                    ("Imm11", 0x90),
                    ("AlSize", 3),
                    ("O", 1),
                ],
            ),
            "ALD.O.128 R4, a[0x90], R9",
        ),
        (
            maxwell(
                Op::Ald,
                Src::None,
                &[("Dest", 4), ("SrcA", 2), ("SrcB", 255), ("Imm11", 0x84)],
            ),
            "stop: ALD with a register in the attribute address",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

fn ipa(op: u64, msi: u64, sat: u64, b: u64, attr: u64) -> Inst {
    maxwell(
        Op::Ipa,
        Src::None,
        &[
            ("Dest", 2),
            ("SrcA", 255),
            ("SrcB", b),
            ("SrcC", 255),
            ("IpaOp", op),
            ("Msi", msi),
            ("Sat", sat),
            ("Imm10", attr),
            ("SrcPred", 7),
        ],
    )
}

#[test]
fn ipa_lowers_by_case() {
    let cases: &[(Inst, &str)] = &[
        (ipa(0, 0, 0, 255, 0x7c), "IPA.PASS R2, a[0x7c]"),
        (ipa(0, 1, 0, 255, 0x80), "IPA.PASS.CENTROID R2, a[0x80]"),
        (ipa(2, 0, 0, 255, 0x3fc), "IPA.CONSTANT R2, a[0x3fc]"),
        (ipa(1, 0, 0, 0, 0x84), "pseudo IPA.PASS.MUL R2, a[0x84], R0"),
        (
            ipa(1, 1, 1, 0, 0x84),
            "pseudo IPA.PASS.CENTROID.MUL.SAT R2, a[0x84], R0",
        ),
        (
            ipa(2, 0, 1, 255, 0x90),
            "pseudo IPA.CONSTANT.SAT R2, a[0x90]",
        ),
        (ipa(3, 0, 0, 255, 0x80), "stop: IPA.SC"),
        (
            ipa(0, 2, 0, 255, 0x80),
            "stop: IPA at an offset or a sample",
        ),
        (
            ipa(0, 0, 0, 1, 0x80),
            "stop: IPA with a multiplier register but no .MUL",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

#[test]
fn every_checked_row_lowers_its_encodings() {
    for e in &ENCODINGS {
        if matches!(row(e.op, e.src), Row::Stop { .. }) {
            continue;
        }
        let i = Inst::decode(e.bits, 8).expect("decodes");
        assert_ne!(
            lower(&i),
            Lowered::Stop("no lowering for a checked row"),
            "{}",
            e.op.name()
        );
    }
}

#[test]
fn float_forms_lower_by_their_fields() {
    let r = |d, a, b| [("Dest", d), ("SrcA", a), ("SrcB", b)];
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Fmul,
                Src::Reg,
                &[r(1, 2, 3).as_slice(), &[("Fmz", 1)]].concat(),
            ),
            "FMUL.FTZ R1, R2, R3",
        ),
        (
            maxwell(
                Op::Fmul,
                Src::Reg,
                &[
                    r(1, 2, 3).as_slice(),
                    &[("Scale", 5), ("RoundMode", 3), ("NegA", 1), ("Sat", 1)],
                ]
                .concat(),
            ),
            "FMUL.M4.RZ.SAT R1, -R2, R3",
        ),
        (
            maxwell(
                Op::Fmul,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("CbufSlot", 3),
                    ("CbufOffset", 5),
                    ("Scale", 1),
                ],
            ),
            "FMUL.D2 R1, R2, c[0x3][0x14]",
        ),
        (
            maxwell(
                Op::Fmul,
                Src::Imm32,
                &[("Dest", 1), ("SrcA", 2), ("Imm32", 0x3f00_0000), ("Fmz", 1)],
            ),
            "FMUL.FTZ R1, R2, 0.5",
        ),
        (
            maxwell(
                Op::Fmul,
                Src::Reg,
                &[r(1, 2, 3).as_slice(), &[("Fmz", 2)]].concat(),
            ),
            "stop: float arithmetic with .FMZ",
        ),
        (
            maxwell(
                Op::Fadd,
                Src::Reg,
                &[
                    r(1, 2, 3).as_slice(),
                    &[("Ftz", 1), ("NegB", 1), ("AbsA", 1), ("Sat", 1)],
                ]
                .concat(),
            ),
            "FADD.FTZ.SAT R1, |R2|, -R3",
        ),
        (
            maxwell(
                Op::Fadd,
                Src::Imm,
                &[("Dest", 1), ("SrcA", 2), ("Imm20", 0xbf800), ("NegB", 1)],
            ),
            "FADD R1, R2, 1",
        ),
        (
            maxwell(
                Op::Fadd,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("CbufSlot", 3),
                    ("CbufOffset", 1),
                    ("AbsB", 1),
                ],
            ),
            "FADD R1, R2, |c[0x3][0x4]|",
        ),
        (
            maxwell(
                Op::Ffma,
                Src::Reg,
                &[
                    r(1, 2, 3).as_slice(),
                    &[("SrcC", 4), ("NegA", 1), ("NegC", 1)],
                ]
                .concat(),
            ),
            "FFMA R1, -R2, R3, -R4",
        ),
        (
            maxwell(
                Op::Ffma,
                Src::RegCBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcC", 4),
                    ("CbufSlot", 3),
                    ("CbufOffset", 2),
                    ("NegC", 1),
                ],
            ),
            "FFMA R1, R2, R4, -c[0x3][0x8]",
        ),
        (
            maxwell(
                Op::Ffma,
                Src::Imm32,
                &[("Dest", 5), ("SrcA", 2), ("Imm32", 0x4000_0000), ("Fmz", 1)],
            ),
            "FFMA.FTZ R5, R2, 2, R5",
        ),
        (
            maxwell(
                Op::Mufu,
                Src::None,
                &[("Dest", 1), ("SrcA", 2), ("MufuOp", 5), ("AbsA", 1)],
            ),
            "MUFU.RSQ R1, |R2|",
        ),
        (
            maxwell(
                Op::Mufu,
                Src::None,
                &[("Dest", 1), ("SrcA", 2), ("MufuOp", 2), ("Sat", 1)],
            ),
            "pseudo MUFU.EX2.SAT R1, R2",
        ),
        (
            maxwell(Op::Rro, Src::Reg, &[("Dest", 1), ("SrcB", 2), ("NegB", 1)]),
            "pseudo RRO.SINCOS R1, -R2",
        ),
        (
            maxwell(Op::Rro, Src::Reg, &[("Dest", 1), ("SrcB", 2), ("RroOp", 1)]),
            "pseudo RRO.EX2 R1, R2",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

#[test]
fn compare_and_conversion_forms_lower_by_their_fields() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Mov,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("QuadMask", 0xf)],
            ),
            "MOV R1, R2",
        ),
        (
            maxwell(
                Op::Mov,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("QuadMask", 1)],
            ),
            "stop: MOV with a lane mask other than 0xf",
        ),
        (
            maxwell(
                Op::Fmnmx,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("NegA", 1),
                    ("AbsB", 1),
                    ("Ftz", 1),
                    ("SrcPred", 7),
                ],
            ),
            "FMNMX.FTZ R1, -R2, |R3|, PT",
        ),
        (
            maxwell(
                Op::Fmnmx,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("WriteCC", 1)],
            ),
            "stop: FMNMX that writes the condition code",
        ),
        (maxwell(Op::Exit, Src::None, &[("Ccc", 28)]), "NOP"),
        (maxwell(Op::Exit, Src::None, &[("Ccc", 13)]), "@P29 EXIT"),
        (
            maxwell(
                Op::Fset,
                Src::Reg,
                &[
                    ("Dest", 4),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("FComp", 1),
                    ("Bop", 0),
                    ("BVal", 1),
                    ("Ftz", 1),
                    ("SrcPred", 7),
                ],
            ),
            "FSET.BF.LT.FTZ.AND R4, R2, R3, PT",
        ),
        (
            maxwell(
                Op::Sel,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("SrcPred", 2),
                    ("SrcPredInv", 1),
                ],
            ),
            "SEL R1, R2, R3, !P2",
        ),
        (
            maxwell(
                Op::Isetp,
                Src::Reg,
                &[
                    ("DestPred", 1),
                    ("DestPredInv", 7),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("IComp", 6),
                    ("Signed", 0),
                    ("Bop", 1),
                    ("SrcPred", 7),
                ],
            ),
            "ISETP.GE.U32.OR P1, PT, R2, R3, PT",
        ),
        (
            maxwell(
                Op::Isetp,
                Src::Reg,
                &[("X", 1), ("DestPred", 1), ("DestPredInv", 7)],
            ),
            "stop: ISETP.X",
        ),
        (
            maxwell(
                Op::Ldc,
                Src::None,
                &[
                    ("Dest", 8),
                    ("SrcA", 5),
                    ("CbufSlot", 3),
                    ("CbufOffset", 0x20),
                    ("LsSize", 5),
                ],
            ),
            "LDC.64 R8, c[0x3][R5+0x20]",
        ),
        (
            maxwell(
                Op::Ldc,
                Src::None,
                &[
                    ("Dest", 8),
                    ("SrcA", 255),
                    ("CbufSlot", 3),
                    ("CbufOffset", 0x20),
                    ("LsSize", 4),
                ],
            ),
            "LDC R8, c[0x3][0x20]",
        ),
        (
            maxwell(
                Op::Shl,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("M", 1)],
            ),
            "SHF.L.U32.W R1, R2, R3, RZ",
        ),
        (
            maxwell(
                Op::Shr,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("Signed", 1)],
            ),
            "SHF.R.S32.HI R1, RZ, R3, R2",
        ),
        (
            maxwell(
                Op::Lop,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Lop", 0),
                    ("NegB", 1),
                ],
            ),
            "LOP3.LUT R1, R2, R3, RZ, 0x30, !PT",
        ),
        (
            maxwell(
                Op::Lop,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Lop", 0),
                    ("PredicateOp", 3),
                    ("DestPred", 1),
                ],
            ),
            "LOP3.LUT P1, R1, R2, R3, RZ, 0xc0, !PT",
        ),
        (
            maxwell(
                Op::Lop,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Lop", 0),
                    ("PredicateOp", 2),
                    ("DestPred", 1),
                ],
            ),
            "stop: LOP with a predicate result other than not-zero",
        ),
        (
            maxwell(
                Op::Bfe,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Imm20", 0x808),
                    ("Signed", 1),
                    ("Brev", 1),
                ],
            ),
            "pseudo BFE.S32.BREV R1, R2, 0x808",
        ),
        (
            maxwell(
                Op::Bfi,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("SrcC", 4)],
            ),
            "pseudo BFI R1, R2, R3, R4",
        ),
        (
            maxwell(
                Op::Psetp,
                Src::None,
                &[
                    ("DestPred", 1),
                    ("DestPredInv", 7),
                    ("Src2Pred", 2),
                    ("Src1Pred", 3),
                    ("Src1PredInv", 1),
                    ("SrcPred", 7),
                    ("BoolOpAB", 1),
                ],
            ),
            "pseudo PSETP.OR.AND P1, PT, P2, !P3, PT",
        ),
        (
            maxwell(
                Op::Imnmx,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Imm20", 2),
                    ("SrcPred", 7),
                    ("Signed", 0),
                ],
            ),
            "IMNMX.U32 R1, R2, 0x2, PT",
        ),
        (
            maxwell(
                Op::Imnmx,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Signed", 1),
                    ("SrcPred", 1),
                    ("SrcPredInv", 1),
                ],
            ),
            "IMNMX R1, R2, R3, !P1",
        ),
        (
            maxwell(Op::Imnmx, Src::Reg, &[("Dest", 1), ("XMode", 1)]),
            "stop: IMNMX with an extended mode or the condition code",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 30)]),
            "MOV R3, 0x3f800000",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 1)]),
            "stop: S2R of a special register no draw value is known for",
        ),
        (maxwell(Op::Votevtg, Src::None, &[]), "NOP"),
        (
            maxwell(
                Op::Fsetp,
                Src::Reg,
                &[
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("FComp", 1),
                    ("Bop", 1),
                    ("SrcPred", 1),
                    ("SrcPredInv", 1),
                    ("Ftz", 1),
                ],
            ),
            "FSETP.LT.FTZ.OR P0, PT, R2, R3, !P1",
        ),
        (
            maxwell(
                Op::Fsetp,
                Src::Reg,
                &[("DestPred", 0), ("DestPredInv", 7), ("Bop", 3)],
            ),
            "stop: FSETP with an invalid boolean operation",
        ),
        (
            maxwell(
                Op::I2f,
                Src::Reg,
                &[("Dest", 1), ("SrcB", 2), ("ISrcFmt", 6), ("DstFmt", 2)],
            ),
            "I2F R1, R2",
        ),
        (
            maxwell(
                Op::I2f,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("ISrcFmt", 0),
                    ("DstFmt", 2),
                    ("ByteSel", 3),
                    ("RoundMode", 3),
                ],
            ),
            "I2F.U8.RZ R1, R2.B3",
        ),
        (
            maxwell(
                Op::I2f,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("ISrcFmt", 6),
                    ("DstFmt", 2),
                    ("NegB", 1),
                    ("AbsB", 1),
                ],
            ),
            "pseudo I2F.IABS.INEG R1, R2",
        ),
        (
            maxwell(
                Op::I2f,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("ISrcFmt", 5),
                    ("DstFmt", 2),
                    ("NegB", 1),
                ],
            ),
            "stop: I2F of an 8 or 16-bit integer with .ABS or .NEG",
        ),
        (
            maxwell(
                Op::F2i,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("SrcFmt", 2),
                    ("IDstFmt", 6),
                    ("RoundMode", 1),
                    ("Ftz", 1),
                    ("AbsB", 1),
                ],
            ),
            "F2I.FTZ.FLOOR.NTZ R1, |R2|",
        ),
        (
            maxwell(
                Op::F2i,
                Src::Reg,
                &[("Dest", 1), ("SrcB", 2), ("SrcFmt", 3), ("IDstFmt", 6)],
            ),
            "stop: F2I from F16 or F64",
        ),
        (
            maxwell(
                Op::F2f,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("SrcFmt", 2),
                    ("DstFmt", 2),
                    ("RoundMode", 6),
                    ("NegB", 1),
                ],
            ),
            "FRND.CEIL R1, -R2",
        ),
        (
            maxwell(
                Op::F2f,
                Src::Reg,
                &[("Dest", 1), ("SrcB", 2), ("SrcFmt", 1), ("DstFmt", 2)],
            ),
            "stop: F2F between formats",
        ),
        (
            maxwell(
                Op::Ast,
                Src::None,
                &[
                    ("SrcA", 255),
                    ("SrcB", 4),
                    ("SrcC", 255),
                    ("Imm11", 0x70),
                    ("AlSize", 3),
                ],
            ),
            "AST.128 a[0x70], R4",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

#[test]
fn texs_lowers_to_tex_scr_by_target() {
    let texs = |target, wmask, rd2| {
        maxwell(
            Op::Texs,
            Src::None,
            &[
                ("Dest", 1),
                ("Dest2", rd2),
                ("SrcA", 2),
                ("SrcB", 4),
                ("TidB", 0xa),
                ("Target", target),
                ("WMask", wmask),
            ],
        )
    };
    let cases: &[(Inst, &str)] = &[
        (texs(1, 4, 255), "TEX.SCR RZ, R1, R2, R4, 0x2, 0xa, 2D, 0x3"),
        (texs(1, 4, 6), "TEX.SCR R6, R1, R2, R4, 0x2, 0xa, 2D"),
        (texs(1, 0, 6), "TEX.SCR R6, R1, R2, R4, 0x2, 0xa, 2D, 0x7"),
        (
            texs(0, 0, 255),
            "TEX.SCR.LZ RZ, R1, R2, R4, 0x2, 0xa, 1D, 0x1",
        ),
        (
            texs(3, 5, 255),
            "TEX.SCR.LL RZ, R1, R2, R4, 0x2, 0xa, 2D, 0x9",
        ),
        (
            texs(6, 3, 255),
            "TEX.SCR.LZ.DC RZ, R1, R2, R4, 0x2, 0xa, 2D, 0x8",
        ),
        (
            texs(8, 1, 255),
            "TEX.SCR.LZ RZ, R1, R2, R4, 0x2, 0xa, ARRAY_2D, 0x2",
        ),
        (texs(10, 4, 6), "TEX.SCR R6, R1, R2, R4, 0x2, 0xa, 3D"),
        (
            texs(13, 2, 6),
            "TEX.SCR.LL R6, R1, R2, R4, 0x2, 0xa, CUBE, 0xd",
        ),
        (
            texs(5, 0, 255),
            "stop: TEXS with an explicit LOD and a depth compare or an array depth compare",
        ),
        (texs(1, 5, 6), "stop: TEXS with an empty write mask"),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

#[test]
fn texture_forms_lower_by_their_fields() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Tex,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 2),
                    ("SrcB", 8),
                    ("TidB", 0xc),
                    ("Dim", 3),
                    ("Dc", 1),
                    ("Lod", 3),
                    ("WMask", 1),
                    ("DestPred", 7),
                ],
            ),
            "TEX.LL.DC R6, R4, R2, R8, 0x2, 0xc, ARRAY_2D, 0x1",
        ),
        (
            maxwell(
                Op::TexB,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 2),
                    ("SrcB", 8),
                    ("Dim", 6),
                    ("Lodb", 1),
                    ("WMask", 7),
                    ("DestPred", 7),
                ],
            ),
            "TEX.B.LZ R6, R4, R2, R8, CUBE, 0x7",
        ),
        (
            maxwell(
                Op::Tex,
                Src::None,
                &[("Dest", 4), ("Dim", 5), ("WMask", 1), ("DestPred", 7)],
            ),
            "stop: TEX of a 3D array",
        ),
        (
            maxwell(
                Op::Tex,
                Src::None,
                &[("Dest", 4), ("Dim", 2), ("Lc", 1), ("DestPred", 7)],
            ),
            "stop: TEX with .LC or an array LOD mode",
        ),
        (
            maxwell(
                Op::Tld4s,
                Src::None,
                &[
                    ("Dest", 1),
                    ("Dest2", 3),
                    ("SrcA", 2),
                    ("SrcB", 4),
                    ("TidB", 0x8),
                    ("TexComp", 2),
                    ("Dc", 1),
                ],
            ),
            "TLD4.SCR.B.DC R3, R1, R2, R4, 0x2, 0x8, 2D",
        ),
        (
            maxwell(
                Op::Tlds,
                Src::None,
                &[
                    ("Dest", 1),
                    ("Dest2", 255),
                    ("SrcA", 2),
                    ("SrcB", 4),
                    ("TidB", 0x8),
                    ("Target", 12),
                    ("WMask", 4),
                ],
            ),
            "TLD.SCR.LL.AOFFI RZ, R1, R2, R4, 0x2, 0x8, 2D, 0x3",
        ),
        (
            maxwell(
                Op::Tlds,
                Src::None,
                &[("Dest", 1), ("Dest2", 255), ("Target", 8)],
            ),
            "TLD.SCR.LZ RZ, R1, R0, R0, 0x2, 0x0, ARRAY_2D, 0x1",
        ),
        (
            maxwell(
                Op::TldB,
                Src::None,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 4),
                    ("Dim", 2),
                    ("Ms", 1),
                    ("WMask", 1),
                    ("DestPred", 7),
                ],
            ),
            "TLD.B.LZ.MS R3, R1, R2, R4, 2D, 0x1",
        ),
        (
            maxwell(
                Op::Txq,
                Src::None,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("TidB", 0x8),
                    ("TexQuery", 1),
                    ("WMask", 3),
                ],
            ),
            "TXQ R3, R1, R2, TEX_HEADER_DIMENSION, 0x2, 0x8, 0x3",
        ),
        (
            maxwell(
                Op::TxqB,
                Src::None,
                &[("Dest", 1), ("SrcA", 2), ("TexQuery", 2), ("WMask", 3)],
            ),
            "stop: TXQ other than the dimensions",
        ),
        // Scarlet's census word (program f7e360cd at 0x70): tmml lod $r12 $r10 0x8 t2d 0x2
        (
            maxwell(
                Op::Tmml,
                Src::None,
                &[
                    ("Dest", 12),
                    ("SrcA", 10),
                    ("TidB", 0x8),
                    ("Dim", 2),
                    ("WMask", 2),
                ],
            ),
            "TMML.LOD R14, R12, R10, 0x2, 0x8, 2D, 0x2",
        ),
        (
            maxwell(
                Op::TmmlB,
                Src::None,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 4),
                    ("Dim", 3),
                    ("WMask", 3),
                ],
            ),
            "TMML.B.LOD R3, R1, R2, R4, ARRAY_2D, 0x3",
        ),
        (
            maxwell(
                Op::Tmml,
                Src::None,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Dim", 2),
                    ("Ndv", 1),
                    ("WMask", 3),
                ],
            ),
            "stop: TMML with .NDV",
        ),
        (
            maxwell(
                Op::Tmml,
                Src::None,
                &[("Dest", 1), ("SrcA", 2), ("Dim", 2), ("WMask", 0)],
            ),
            "stop: TMML with an empty write mask",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

#[test]
fn bindless_surface_stores_and_reductions_lower_to_sm86_surface_forms() {
    let cases: &[(Inst, &str)] = &[
        // Scarlet's census word: SUST.B 2D, data R4..R7, coordinates R0 and R1, handle R2
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 0),
                    ("SrcC", 2),
                    ("Dim", 3),
                    ("Rgba", 15),
                ],
            ),
            "SUST.P.2D.IGN [R0], R4, R2",
        ),
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 8),
                    ("SrcA", 1),
                    ("SrcC", 5),
                    ("Dim", 4),
                    ("Rgba", 15),
                    ("Clamp", 1),
                ],
            ),
            "SUST.P.2D_ARRAY [R1], R8, R5",
        ),
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 0),
                    ("SrcC", 2),
                    ("Dim", 3),
                    ("Rgba", 1),
                ],
            ),
            "stop: SUST.P of fewer than four components",
        ),
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 0),
                    ("SrcC", 2),
                    ("Dim", 3),
                    ("Rgba", 15),
                    ("Clamp", 2),
                ],
            ),
            "stop: surface access with .TRAP",
        ),
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 4),
                    ("SrcA", 0),
                    ("SrcC", 2),
                    ("Dim", 3),
                    ("Rgba", 15),
                    ("CacheOp", 1),
                ],
            ),
            "stop: SUST with a cache operation other than .WB",
        ),
        // Scarlet's census word: SURED.B 2D MAX U32, data R0, coordinates R10 and R11, handle R1
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 10),
                    ("SrcC", 1),
                    ("Dim", 3),
                    ("Op", 2),
                    ("Size", 0),
                ],
            ),
            "SURED.D.2D.MAX.IGN [R10], R0, R1",
        ),
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 3),
                    ("SrcA", 6),
                    ("SrcC", 9),
                    ("Dim", 0),
                    ("Op", 1),
                    ("Size", 1),
                    ("Clamp", 1),
                ],
            ),
            "SURED.D.1D.MIN.S32 [R6], R3, R9",
        ),
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 10),
                    ("SrcC", 1),
                    ("Dim", 3),
                    ("Op", 3),
                ],
            ),
            "stop: SURED .INC or .DEC",
        ),
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 10),
                    ("SrcC", 1),
                    ("Dim", 3),
                    ("Size", 3),
                ],
            ),
            "stop: SURED of a type other than U32 or S32",
        ),
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 10),
                    ("SrcC", 1),
                    ("Dim", 3),
                    ("Ba", 1),
                ],
            ),
            "stop: SURED with .BA",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
    // the fields the translator reads: coordinates Ra, data Rb, handle Rc, the dimension, operation and type
    let Lowered::Exact(p) = lower(&cases[5].0) else {
        panic!("SURED.B lowers")
    };
    assert_eq!(
        (p.fields.ra, p.fields.rb, p.fields.rc, p.fields.rd),
        (10, 0, 1, 255)
    );
    assert_eq!(
        (p.fields.tex.dim, p.fields.tex.atom, p.fields.tex.ty),
        (3, 2, 0)
    );
    assert_eq!(p.fields.tex.handle, relift_gpu_nv::fields::Handle::Reg);
    let Lowered::Exact(p) = lower(&cases[0].0) else {
        panic!("SUST.B lowers")
    };
    assert!(p.has("P"));
    assert_eq!(
        (p.fields.ra, p.fields.rb, p.fields.rc, p.fields.mask),
        (0, 4, 2, 15)
    );
}

#[test]
fn a_cull_pass_does_not_use_up_the_carry_predicate() {
    use relift_gpu_sm53::lower::flow::free_predicate;
    let fsetp = maxwell(
        Op::Fsetp,
        Src::Reg,
        &[("DestPred", 6), ("DestPredInv", 7), ("SrcPred", 7)],
    )
    .word;
    let bundle = |exit: u64| {
        let mut b = 0u64.to_le_bytes().to_vec();
        for w in [fsetp, exit, 0xe300_0000_0007_000f] {
            b.extend(w.to_le_bytes());
        }
        b
    };
    let fcsm = maxwell(Op::Exit, Src::None, &[("Ccc", 28)]).word;
    let plain = maxwell(Op::Exit, Src::None, &[("Ccc", 15)]).word;
    assert_eq!(free_predicate(&bundle(plain)), Some(5));
    assert_eq!(free_predicate(&bundle(fcsm)), Some(6));
}

/// The forms the Scarlet census needed, each as its lowering spells it (their behavior is pinned by the sm86
/// crate's Maxwell known answers, `tests/kat/maxwell.rs`).
#[test]
fn census_forms_lower_to_these_instructions() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Fcmp,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Imm20", 0x3f800),
                    ("SrcC", 3),
                    ("FComp", 9),
                    ("Ftz", 1),
                ],
            ),
            "pseudo FCMP.LTU.FTZ R1, R2, 1, R3",
        ),
        // Scarlet's vertex program 1c64ff71 at 0x158: R10 = R7 >= 0 ? RZ : 1.
        (
            maxwell(
                Op::Icmp,
                Src::Imm,
                &[
                    ("Dest", 10),
                    ("SrcA", 255),
                    ("Imm20", 1),
                    ("SrcC", 7),
                    ("IComp", 6),
                    ("Signed", 1),
                ],
            ),
            "pseudo ICMP.GE R10, RZ, 0x1, R7",
        ),
        (
            maxwell(
                Op::Icmp,
                Src::RegCBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcC", 3),
                    ("CbufSlot", 3),
                    ("CbufOffset", 4),
                    ("IComp", 1),
                ],
            ),
            "pseudo ICMP.LT.U32 R1, R2, R3, c[0x3][0x10]",
        ),
        (
            maxwell(
                Op::Iscadd,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Imm5", 4),
                    ("AvgMode", 2),
                ],
            ),
            "LEA R1, -R2, R3, 0x4",
        ),
        (
            maxwell(
                Op::Iscadd,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Imm5", 4),
                    ("AvgMode", 3),
                ],
            ),
            "stop: ISCADD.PO (Ryujinx) or both operands negated (envydis)",
        ),
        (
            maxwell(
                Op::I2i,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("IDstFmt", 1),
                    ("ISrcFmt", 2),
                    ("Sat", 1),
                ],
            ),
            "pseudo I2I.MAXWELL.U16.U32.SAT R1, R2",
        ),
        (
            maxwell(
                Op::Iadd3,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("SrcC", 4),
                    ("Lrs", 1),
                ],
            ),
            "pseudo IADD3.RS R1, R2, R3, R4",
        ),
        (
            maxwell(
                Op::Bfi,
                Src::RegCBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcC", 3),
                    ("CbufSlot", 1),
                    ("CbufOffset", 4),
                ],
            ),
            "pseudo BFI R1, R2, R3, c[0x1][0x10]",
        ),
        (
            maxwell(
                Op::Ldl,
                Src::None,
                &[("Dest", 1), ("SrcA", 2), ("LsSize", 4), ("Imm24", 8)],
            ),
            "LDL R1, [R2+0x8]",
        ),
        (
            maxwell(
                Op::Stl,
                Src::None,
                &[("Dest", 1), ("SrcA", 255), ("LsSize", 5), ("Imm24", 0x10)],
            ),
            "STL.64 [0x10], R1",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("OFmt", 1)],
            ),
            "HADD2.F32 R1, R2, R3",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("OFmt", 2)],
            ),
            "pseudo HADD2.MRG_H0 R1, R2, R3",
        ),
        (
            maxwell(
                Op::F2f,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("SrcFmt", 2),
                    ("DstFmt", 2),
                    ("RoundMode", 6),
                    ("Sat", 1),
                ],
            ),
            "pseudo FRND.CEIL.SAT R1, R2",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 1), ("SReg", 0x12)]),
            "pseudo S2R.YDIR R1",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// The compute forms Scarlet's census uses, and the rest of each form's cases, lower to these instructions; the
/// cases the sources do not settle stop.
#[test]
fn compute_forms_lower_to_these_instructions() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 2), ("SReg", 33)]),
            "S2R R2, SR_TID.X",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 48), ("SReg", 37)]),
            "S2R R48, SR_CTAID.X",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 7), ("SReg", 0)]),
            "S2R R7, SR_LANEID",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 21), ("SReg", 57)]),
            "S2R R21, SR_LTMASK",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 1), ("SReg", 40)]),
            "stop: S2R of a special register no draw value is known for",
        ),
        (
            maxwell(
                Op::Vote,
                Src::None,
                &[("Dest", 16), ("VpDest", 7), ("SrcPred", 7), ("VoteMode", 0)],
            ),
            "VOTE.ALL R16, PT, PT",
        ),
        (
            maxwell(
                Op::Vote,
                Src::None,
                &[
                    ("Dest", 255),
                    ("VpDest", 1),
                    ("SrcPred", 2),
                    ("SrcPredInv", 1),
                    ("VoteMode", 2),
                ],
            ),
            "VOTE.EQ RZ, P1, !P2",
        ),
        (
            maxwell(Op::Flo, Src::Reg, &[("Dest", 18), ("SrcB", 16)]),
            "FLO.U32 R18, R16",
        ),
        (
            maxwell(
                Op::Flo,
                Src::Reg,
                &[("Dest", 18), ("SrcB", 16), ("Signed", 1), ("Sh", 1)],
            ),
            "stop: FLO.SH of a signed source",
        ),
        (
            maxwell(
                Op::Popc,
                Src::Reg,
                &[("Dest", 17), ("SrcB", 16), ("NegB", 1)],
            ),
            "POPC R17, ~R16",
        ),
        (
            maxwell(
                Op::Atom,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 6),
                    ("SrcB", 17),
                    ("Size", 0),
                    ("Op", 0),
                    ("E", 1),
                ],
            ),
            "ATOMG.E.ADD.STRONG.GPU PT, R7, [R6.64], R17",
        ),
        (
            maxwell(
                Op::Atom,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 6),
                    ("SrcB", 17),
                    ("Size", 4),
                    ("Op", 0),
                    ("E", 1),
                ],
            ),
            "stop: an atomic type the sources disagree on (F16x2 or B128)",
        ),
        (
            maxwell(
                Op::Red,
                Src::None,
                &[
                    ("SrcB", 3),
                    ("SrcA", 4),
                    ("Imm20", 0x10),
                    ("RedSize", 1),
                    ("RedOp", 2),
                    ("E", 1),
                ],
            ),
            "RED.E.MAX.S32.STRONG.GPU [R4.64+0x10], R3",
        ),
        (
            maxwell(
                Op::Atoms,
                Src::None,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Imm22", 0x3f_ffff),
                    ("AtomOp", 8),
                ],
            ),
            "ATOMS.EXCH R1, [R2-0x4], R3",
        ),
        (
            maxwell(
                Op::Lds,
                Src::None,
                &[("Dest", 4), ("SrcA", 255), ("LsSize", 6), ("Imm24", 0x40)],
            ),
            "LDS.128 R4, [0x40]",
        ),
        (
            maxwell(
                Op::Sts,
                Src::None,
                &[("Dest", 4), ("SrcA", 9), ("LsSize", 1), ("Imm24", 3)],
            ),
            "STS.S8 [R9+0x3], R4",
        ),
        (
            maxwell(
                Op::Ldg,
                Src::None,
                &[
                    ("Dest", 0),
                    ("SrcA", 60),
                    ("LsSize", 7),
                    ("CacheOp", 2),
                    ("Imm24", 0xb0),
                    ("E", 1),
                ],
            ),
            "LDG.E.128 R0, [R60.64+0xb0]",
        ),
        (
            maxwell(
                Op::Bar,
                Src::None,
                &[("SrcA", 0), ("AFixBar", 1), ("Imm12", 0xff), ("SrcPred", 7)],
            ),
            "BAR.SYNC 0x0",
        ),
        (
            maxwell(
                Op::Bar,
                Src::None,
                &[("SrcA", 0), ("AFixBar", 1), ("BFixBar", 1), ("SrcPred", 7)],
            ),
            "stop: BAR with a thread count",
        ),
        (
            maxwell(Op::Membar, Src::None, &[("Membar", 1)]),
            "MEMBAR.GPU",
        ),
        (
            maxwell(
                Op::Vmnmx,
                Src::None,
                &[
                    ("Dest", 5),
                    ("SrcA", 15),
                    ("SrcB", 13),
                    ("SrcC", 16),
                    ("ASelect", 6),
                    ("BSelect", 6),
                    ("VideoOp", 6),
                    ("Mn", 1),
                    ("BVideo", 1),
                ],
            ),
            "pseudo VMNMX R5, R15, R13, R16, 0x6, 0x6, 0x6, 0x1",
        ),
        (
            maxwell(
                Op::Vmnmx,
                Src::None,
                &[
                    ("Dest", 5),
                    ("SrcA", 15),
                    ("SrcB", 13),
                    ("SrcC", 16),
                    ("ASelect", 6),
                    ("BSelect", 14),
                    ("BVideo", 1),
                ],
            ),
            "stop: VMNMX of a signed and an unsigned operand",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}
