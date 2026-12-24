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
    let unchecked = maxwell(Op::Isberd, Src::None, &[("O", 1)]).word;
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
            ("ISBERD", 40, "ISBERD other than map access")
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
    let guard: &[(&str, u64)] = if e.form.field("Pred").is_some() {
        &[("Pred", 7)]
    } else {
        &[]
    };
    for &(name, v) in guard.iter().chain(fields) {
        let f = e
            .form
            .field(name)
            .unwrap_or_else(|| panic!("{op:?} {src:?} has no field {name}"));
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
fn maxwell_gradients() {
    let fields = (7 << 51) | (3 << 31) | (3 << 28) | (8 << 20) | (7 << 16) | (2 << 8) | 4;
    for (base, want) in [
        (
            0xde00_0000_0000_0000_u64 | (12 << 36),
            "TXD R6, R4, R2, R8, 0x2, 0xc, ARRAY_2D, 0x3",
        ),
        (0xde40_0000_0000_0000, "TXD.B R6, R4, R2, R8, ARRAY_2D, 0x3"),
    ] {
        let word = base | fields;
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(sm86_text(&read(word)), want);
        assert!(matches!(read(word | (1 << 50)), Lowered::Stop(_)));
        assert!(matches!(read(word ^ (1 << 51)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_fetch_handles() {
    let fields = (7 << 51) | (5 << 31) | (2 << 28) | (8 << 20) | (7 << 16) | (2 << 8) | 4;
    for (base, want) in [
        (
            0xdc00_0000_0000_0000_u64 | (12 << 36) | (1 << 35),
            "TLD.LZ.AOFFI R6, R4, R2, R8, 0x2, 0xc, 2D, 0x5",
        ),
        (
            0xdec0_0000_0000_0000 | (1 << 38),
            "TLD4.B.G R6, R4, R2, R8, 2D, 0x5",
        ),
    ] {
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(sm86_text(&read(base | fields)), want);
        assert!(matches!(
            read((base | fields) ^ (1 << 51)),
            Lowered::Stop(_)
        ));
    }
}

#[test]
fn maxwell_integer_products() {
    let common = (7 << 16) | (2 << 8) | 1;
    let c = 4 << 39;
    let b = 3 << 20;
    for (base, want) in [
        (0x5a00_0000_0000_0000_u64 | c, "R3, R4"),
        (0x3400_0000_0000_0000 | c, "0x3, R4"),
        (0x4a00_0000_0000_0000 | c, "c[0x0][0xc], R4"),
        (0x5200_0000_0000_0000 | c, "R4, c[0x0][0xc]"),
        (0x1000_0000_0000_0000, "0x3, R1"),
        (0x5c38_0000_0000_0000, "R3, RZ"),
        (0x3838_0000_0000_0000, "0x3, RZ"),
        (0x4c38_0000_0000_0000, "c[0x0][0xc], RZ"),
        (0x1f00_0000_0000_0000, "0x3, RZ"),
    ] {
        let i = Inst::decode(base | common | b, 8).unwrap();
        assert_eq!(sm86_text(&lower(&i)), format!("IMAD.U32 R1, R2, {want}"));
    }
    for flag in [47, 49, 50, 51, 54] {
        let i = Inst::decode(0x5a00_0000_0000_0000 | common | b | c | (1 << flag), 8).unwrap();
        assert!(matches!(lower(&i), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_funnel_shift() {
    let args = (4 << 39) | (3 << 20) | (7 << 16) | (2 << 8) | 1;
    for (bits, want) in [
        (0x5bf8_0000_0000_0000_u64, "SHF.L.U32.HI R1, R2, R3, R4"),
        (
            0x5cf8_0000_0000_0000 | (3 << 37) | (1 << 48),
            "SHF.R.S64.HI R1, R2, R3, R4",
        ),
        (
            0x36f8_0000_0000_0000 | (2 << 37) | (1 << 50) | (1 << 25),
            "SHF.L.U64.W.HI R1, R2, 0x23, R4",
        ),
        (
            0x38f8_0000_0000_0000 | (1 << 50),
            "SHF.R.U32.W R1, R2, 0x3, R4",
        ),
    ] {
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(sm86_text(&read(bits | args)), want);
        assert!(matches!(read(bits | args | (1 << 49)), Lowered::Stop(_)));
        assert!(matches!(read(bits | args | (1 << 47)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_byte_permutation() {
    let args = (4 << 39) | (3 << 20) | (7 << 16) | (2 << 8) | 1;
    for (bits, want) in [
        (0x5bc0_0000_0000_0000_u64, "R3, R4"),
        (0x36c0_0000_0000_0000, "0x3, R4"),
        (0x4bc0_0000_0000_0000, "c[0x0][0xc], R4"),
        (0x53c0_0000_0000_0000, "R4, c[0x0][0xc]"),
    ] {
        for (mode, suffix) in ["", ".F4E", ".B4E", ".RC8", ".ECL", ".ECR", ".RC16"]
            .iter()
            .enumerate()
        {
            let i = Inst::decode(bits | args | ((mode as u64) << 48), 8).unwrap();
            assert_eq!(
                sm86_text(&lower(&i)),
                format!("PRMT{suffix} R1, R2, {want}")
            );
        }
        assert!(matches!(
            lower(&Inst::decode(bits | args | (7 << 48), 8).unwrap()),
            Lowered::Stop(_)
        ));
    }
}

#[test]
fn maxwell_mov_small() {
    let word = 0x3898_0000_0007_0001_u64 | (15 << 39) | (5 << 20);
    let read = |w| sm86_text(&lower(&Inst::decode(w, 8).unwrap()));
    assert_eq!(read(word), "MOV R1, 0x5");
    assert_eq!(read(word | (1 << 56)), "MOV R1, 0xfff80005");
    assert!(read(word ^ (1 << 39)).starts_with("stop:"));
}

#[test]
fn maxwell_double_arithmetic() {
    let args = (7 << 16) | (2 << 8) | 6;
    for (opc, src, want) in [
        (0x5c70_u64, 4, "DADD R6, R2, R4"),
        (0x3870, 0x3ff00, "DADD R6, R2, 1"),
        (0x4c70, 4, "DADD R6, R2, c[0x0][0x10]"),
        (0x5c80, 4, "DMUL R6, R2, R4"),
        (0x3880, 0x3ff00, "DMUL R6, R2, 1"),
        (0x4c80, 4, "DMUL R6, R2, c[0x0][0x10]"),
        (0x5b70, 4, "DFMA R6, R2, R4, R8"),
        (0x3670, 0x3ff00, "DFMA R6, R2, 1, R8"),
        (0x4b70, 4, "DFMA R6, R2, c[0x0][0x10], R8"),
        (0x5370, 4, "DFMA R6, R2, R8, c[0x0][0x10]"),
    ] {
        let rc = if want.starts_with("DFMA") { 8 << 39 } else { 0 };
        let w = (opc << 48) | rc | (src << 20) | args;
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(sm86_text(&read(w)), want);
        assert!(matches!(read(w | (1 << 47)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_double_minmax() {
    for (base, src, want) in [
        (0x5c50_u64, 4, "R4"),
        (0x3950, 0x3ff00, "-1"),
        (0x4c50, 4, "c[0x0][0x10]"),
    ] {
        let word = (base << 48) | (11 << 39) | (src << 20) | (7 << 16) | (2 << 8) | 6;
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(
            sm86_text(&read(word)),
            format!("pseudo DMNMX R6, R2, {want}, !P3")
        );
        assert!(matches!(read(word | (1 << 47)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_divide_check() {
    for (base, src, want) in [
        (0x5c88_u64, 5, "R5"),
        (0x3888, 0x3f800, "1"),
        (0x4c88, 0x4001, "c[0x1][0x4]"),
    ] {
        let word = (base << 48) | (src << 20) | (7 << 16) | (4 << 8) | (6 << 3);
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(
            sm86_text(&read(word)),
            format!("pseudo FCHK.DIVIDE P6, R4, {want}")
        );
        assert_eq!(
            sm86_text(&read(word | (1 << 48))),
            format!("pseudo FCHK.DIVIDE P6, -R4, {want}")
        );
        for mode in 1..64 {
            assert!(matches!(read(word | (mode << 39)), Lowered::Stop(_)));
        }
    }
}

#[test]
fn maxwell_double_predicates() {
    for (base, src, want) in [
        (0x5b84_u64, 4, "R4"),
        (0x3684, 0x3ff00, "1"),
        (0x4b84, 4, "c[0x0][0x10]"),
    ] {
        let word = (base << 48) | (7 << 39) | (src << 20) | (7 << 16) | (2 << 8) | 6;
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(
            sm86_text(&read(word)),
            format!("DSETP.GT.AND P0, P6, R2, {want}, PT")
        );
        assert!(matches!(read(word | (3 << 45)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_dset_sources() {
    for (base, src, want) in [
        (0x5904_u64, 4, "R4"),
        (0x3204, 0x3ff00, "1"),
        (0x4904, 4, "c[0x0][0x10]"),
    ] {
        let word = (base << 48) | (7 << 39) | (src << 20) | (7 << 16) | (2 << 8) | 6;
        let read = |w| lower(&Inst::decode(w, 8).unwrap());
        assert_eq!(
            sm86_text(&read(word)),
            format!("pseudo DSET.GT.AND R6, R2, {want}, PT")
        );
        assert!(matches!(read(word | (1 << 47)), Lowered::Stop(_)));
    }
}

#[test]
fn maxwell_packed_samples() {
    for (base, name, dim) in [
        (0xd030_u64, "TEX", 1),
        (0xd230, "TLD", 0),
        (0xdf80, "TLD4", 1),
    ] {
        let word = (base << 48) | (8 << 36) | (6 << 28) | (4 << 20) | (7 << 16) | (2 << 8) | 1;
        let Lowered::Exact(s) = lower(&Inst::decode(word, 8).unwrap()) else {
            panic!("{name} packed result stopped")
        };
        assert_eq!(s.mnemonic, name);
        assert!(s.has("SCR") && s.has("F16.RN"));
        assert_eq!((s.fields.rd, s.fields.rc, s.fields.mask), (1, 6, 15));
        assert_eq!((s.fields.tex.dim, s.fields.tex.f16), (dim, 1));
    }
}

#[test]
fn maxwell_surface_images() {
    let args = (3 << 33) | (7 << 16) | (2 << 8) | 4;
    let bound = 8 << 36;
    let reg = 6 << 39;
    for (base, want) in [
        (
            0xeb08_0000_0000_0000_u64 | bound | (15 << 20),
            "SULD.P.2D.IGN R4, [R2], 0x2, 0x8",
        ),
        (
            0xeb00_0000_0000_0000 | reg | (15 << 20),
            "SULD.P.2D.IGN R4, [R2], R6",
        ),
        (
            0xeb28_0000_0000_0000 | bound | (15 << 20),
            "SUST.P.2D.IGN [R2], R4, 0x2, 0x8",
        ),
        (
            0xeb58_0000_0000_0000 | bound,
            "SURED.D.2D.ADD.IGN [R2], R4, 0x2, 0x8",
        ),
        (
            0xea00_0000_0000_0000 | bound | (8 << 20),
            "SUATOM.D.2D.ADD.IGN R4, [R2], R8, 0x2, 0x8",
        ),
        (
            0xea70_0000_0000_0000 | reg | (8 << 20),
            "SUATOM.D.2D.ADD.IGN R4, [R2], R8, R6",
        ),
        (
            0xeb80_0000_0000_0000 | reg | (8 << 20),
            "SUATOM.D.2D.ADD.IGN R4, [R2], R8, R6",
        ),
    ] {
        let i = Inst::decode(base | args, 8).unwrap();
        let l = lower(&i);
        assert_eq!(sm86_text(&l), want);
        let Lowered::Exact(s) = l else { unreachable!() };
        assert_eq!(s.fields.ra, 2);
        if s.mnemonic == "SUATOM" {
            assert_eq!((s.fields.rd, s.fields.rb), (4, 8));
        }
        if s.mnemonic == "SULD" {
            assert_eq!(s.fields.rd, 4);
        }
    }
}

#[test]
fn maxwell_raw_images() {
    for (base, name, reg) in [
        (0xeb18_u64, "SULD", false),
        (0xeb10, "SULD", true),
        (0xeb38, "SUST", false),
        (0xeb30, "SUST", true),
    ] {
        for size in 0..7 {
            let handle = if reg { 6 << 39 } else { 8 << 36 };
            let word = (base << 48) | handle | (3 << 33) | (size << 20) | (7 << 16) | (2 << 8) | 4;
            let read = |w| lower(&Inst::decode(w, 8).unwrap());
            let Lowered::Exact(op) = read(word) else {
                panic!("{name} size {size} stopped")
            };
            assert_eq!(op.mnemonic, name);
            assert!(op.has("D"));
            assert_eq!(op.fields.tex.ty, u8::try_from(size).unwrap());
            assert!(matches!(read(word | (1 << 23)), Lowered::Stop(_)));
        }
    }
}

#[test]
fn volatile_and_write_through_global_accesses_order_the_access() {
    for (op, cache, want) in [
        (Op::Ldg, 0_u64, None),
        (Op::Ldg, 3, Some("MMIO.GPU")),
        (Op::Ld, 3, Some("MMIO.GPU")),
        (Op::St, 3, Some("STRONG.GPU")),
        (Op::Stg, 3, None),
    ] {
        let mut fields = vec![
            ("Dest", 0),
            ("SrcA", 2),
            ("E", 1),
            ("LsSize", 4),
            ("CacheOp", cache),
        ];
        if matches!(op, Op::Ld | Op::St) {
            fields.push(("SrcPred", 7));
        }
        let l = lower(&maxwell(op, Src::None, &fields));
        let (Lowered::Exact(i) | Lowered::Pseudo(i)) = l else {
            panic!("{op:?} cache {cache}: {}", sm86_text(&l))
        };
        for m in ["STRONG.GPU", "MMIO.GPU"] {
            assert_eq!(i.has(m), want == Some(m), "{op:?} cache {cache}: {m}");
        }
    }
}

#[test]
fn maxwell_surface_cache_operations_order_the_access() {
    for (base, store) in [
        (0xeb18_u64, false),
        (0xeb10, false),
        (0xeb38, true),
        (0xeb30, true),
    ] {
        let reg = base & 8 == 0;
        let handle = if reg { 6 << 39 } else { 8 << 36 };
        let word = (base << 48) | handle | (3 << 33) | (7 << 16) | (2 << 8) | 4;
        for (cache, order) in [
            (0_u64, None),
            (1, Some("STRONG.GPU")),
            (2, Some("MMIO.GPU")),
            (3, Some(if store { "STRONG.GPU" } else { "MMIO.GPU" })),
        ] {
            let l = lower(&Inst::decode(word | (cache << 24), 8).unwrap());
            let Lowered::Exact(op) = l else {
                panic!("{base:#x} cache {cache}: {}", sm86_text(&l))
            };
            for m in ["STRONG.GPU", "MMIO.GPU"] {
                assert_eq!(op.has(m), order == Some(m), "{base:#x} cache {cache}: {m}");
            }
        }
    }
}

#[test]
fn maxwell_geometry_io() {
    for (word, want) in [
        (0xefa0_7000_0047_0201_u64, "IADD3 R1, R2, 0x4, RZ"),
        (0xefa0_7000_7ff7_0201, "IADD3 R1, R2, 0xffffffff, RZ"),
        (0xefd0_0000_0007_0201, "ISBERD R1, [R2]"),
        (0xfbe0_0080_0ff7_0201, "OUT.EMIT R1, R2, RZ"),
        (
            0xebe0_0184_0037_0201,
            "OUT.EMIT_THEN_CUT R1, R2, c[0x1][0xc]",
        ),
        (0xfbe0_0080_0037_0201, "OUT.EMIT R1, R2, R3"),
        (0xf6e0_0100_0007_0201, "OUT.CUT R1, R2, 0x0"),
        (0xf6e0_0180_0037_0201, "OUT.EMIT_THEN_CUT R1, R2, 0x3"),
    ] {
        assert_eq!(sm86_text(&lower(&Inst::decode(word, 8).unwrap())), want);
    }
}

#[test]
fn maxwell_video_predicate() {
    let word = 0x50f4_0000_0000_0000_u64
        | (1 << 43)
        | (7 << 39)
        | (6 << 36)
        | (6 << 28)
        | (5 << 20)
        | (7 << 16)
        | (4 << 8)
        | 15;
    let read = |w| sm86_text(&lower(&Inst::decode(w, 8).unwrap()));
    assert_eq!(read(word), "ISETP.LT.U32.AND P1, PT, R4, R5, PT");
    assert_eq!(read(word | (3 << 48)), "ISETP.LT.AND P1, PT, R4, R5, PT");
    assert_eq!(
        read(word | (1 << 48)),
        "pseudo VSETP.LT.AND P1, PT, R4, R5, PT, 0xe, 0x6"
    );
}

#[test]
fn maxwell_stop_reasons() {
    for (op, src) in forms() {
        if let Row::Stop { reason } = row(op, src) {
            assert_ne!(reason, "no semantic check yet", "{op:?} {src:?}");
            let enc = ENCODINGS
                .iter()
                .find(|e| e.op == op && e.src == src)
                .unwrap();
            let inst = Inst::decode(enc.bits, 8).unwrap();
            assert_eq!(lower(&inst), Lowered::Stop(reason));
        }
    }
}

#[test]
fn maxwell_cas_operands() {
    let args = (8 << 20) | (7 << 16) | (2 << 8) | 4;
    let read = |w| sm86_text(&lower(&Inst::decode(w | args, 8).unwrap()));
    assert_eq!(
        read(0xeef1_0000_c000_0000),
        "ATOMG.E.CAS.STRONG.GPU PT, R4, [R2.64+0xc], R8, R9"
    );
    assert_eq!(
        read(0xeef3_ffff_8000_0000),
        "ATOMG.E.CAS.64.STRONG.GPU PT, R4, [R2.64-0x8], R8, R10"
    );
    assert_eq!(
        read(0xee40_0000_c000_0000),
        "ATOMS.CAS R4, [R2+0xc], R8, R9"
    );
    assert_eq!(
        read(0xee4f_ffff_c000_0000),
        "ATOMS.CAS R4, [R2-0x4], R8, R9"
    );
    for top in [
        0xee00_u64, 0xee20, 0xee50, 0xee60, 0xee70, 0xeef0, 0xeef5, 0xeef9, 0xeefd,
    ] {
        assert!(read(top << 48).starts_with("stop:"));
    }
}

#[test]
fn maxwell_cas_rejects_incomplete_tuples() {
    for (top, ra, rb, rd) in [
        (0xeef1_u64, 254_u64, 8_u64, 4_u64),
        (0xeef1, 2, 254, 4),
        (0xeef3, 2, 252, 4),
        (0xeef3, 2, 8, 254),
        (0xee40, 2, 254, 4),
        (0xee40, 2, 255, 4),
    ] {
        let w = top << 48 | rb << 20 | 7 << 16 | ra << 8 | rd;
        assert!(
            matches!(lower(&Inst::decode(w, 8).unwrap()), Lowered::Stop(_)),
            "{w:016x}"
        );
    }
}

#[test]
fn maxwell_bound_surface_cas_never_becomes_add() {
    let args = (3 << 33) | (8 << 20) | (7 << 16) | (2 << 8) | 4;
    let bound = 0xea80_0000_0000_0000_u64 | (8 << 36);
    let indirect = 0xead0_0000_0000_0000_u64 | (6 << 39);
    for (base, op, text) in [
        (
            bound,
            Op::SuatomCas,
            "SUATOM.D.2D.CAS.IGN R4, [R2], R8, 0x2, 0x8",
        ),
        (
            bound | (1 << 51),
            Op::SuatomCas,
            "SUATOM.D.2D.CAS.S32.IGN R4, [R2], R8, 0x2, 0x8",
        ),
        (
            indirect,
            Op::SuatomCasB,
            "SUATOM.D.2D.CAS.IGN R4, [R2], R8, R6",
        ),
        (
            indirect | (1 << 36),
            Op::SuatomCasB,
            "SUATOM.D.2D.CAS.S32.IGN R4, [R2], R8, R6",
        ),
    ] {
        let i = Inst::decode(base | args, 8).unwrap();
        assert_eq!(i.op(), op);
        assert_eq!(sm86_text(&lower(&i)), text);
    }
    for base in [
        0xeac0_u64 << 48,
        0xeac8 << 48,
        bound | (2 << 51),
        indirect | (2 << 36),
        bound | (1 << 30),
        indirect | (254 << 20),
    ] {
        assert!(matches!(
            lower(&Inst::decode(base | args, 8).unwrap()),
            Lowered::Stop(_)
        ));
    }
}

#[test]
fn maxwell_formatted_atomics_never_become_raw_word_operations() {
    for top in [0xeb40_u64, 0xeb48, 0xea60, 0xea68] {
        let i = Inst::decode((top << 48) | (7 << 16), 8).unwrap();
        assert!(matches!(lower(&i), Lowered::Stop(_)), "{top:x}");
    }
}

#[test]
fn maxwell_form_masks_are_disjoint() {
    for (n, a) in ENCODINGS.iter().enumerate() {
        for b in &ENCODINGS[n + 1..] {
            assert_ne!(
                (a.bits ^ b.bits) & a.mask & b.mask,
                0,
                "{:?} and {:?} overlap at {:#018x}",
                a.form,
                b.form,
                a.bits | b.bits
            );
        }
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
        (
            maxwell(Op::R2p, Src::Imm, &[("SrcA", 12), ("Imm20", 5)]),
            "R2P PR, R12, 0x5",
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

fn al2p(d: u64, a: u64, imm: u64, pred: u64, size: u64, out: u64) -> Inst {
    maxwell(
        Op::Al2p,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("Imm11", imm),
            ("DestPred", pred),
            ("AlSize", size),
            ("Aio", out),
        ],
    )
}

#[test]
fn al2p_lowers_to_the_address_sum_in_every_form() {
    const STOP: &str = "stop: AL2P whose destination predicate the program may read";
    let cases: &[(Inst, &str)] = &[
        (al2p(1, 4, 0x80, 7, 0, 0), "IADD3 R1, R4, 0x80, RZ"),
        (al2p(0, 4, 0x80, 0, 0, 0), STOP),
        (al2p(7, 0, 0x84, 1, 0, 0), STOP),
        (al2p(1, 7, 0x84, 2, 0, 0), STOP),
        (al2p(1, 7, 0x84, 3, 0, 0), STOP),
        (al2p(1, 7, 0x84, 4, 0, 0), STOP),
        (al2p(1, 7, 0x80, 5, 0, 0), STOP),
        (al2p(1, 7, 0x84, 5, 0, 0), STOP),
        (al2p(1, 7, 0x7fc, 0, 0, 0), STOP),
        (al2p(1, 4, 0x80, 0, 1, 0), STOP),
        (al2p(1, 4, 0x80, 0, 3, 0), STOP),
        (al2p(1, 4, 0x80, 7, 0, 1), "IADD3 R1, R4, 0x80, RZ"),
        (al2p(2, 3, 0x400, 6, 2, 1), STOP),
        (al2p(1, 7, 0x7fc, 7, 0, 0), "IADD3 R1, R7, 0xfffffffc, RZ"),
        (al2p(1, 4, 0x80, 7, 1, 0), "IADD3 R1, R4, 0x80, RZ"),
        (al2p(1, 4, 0x80, 7, 3, 0), "IADD3 R1, R4, 0x80, RZ"),
        (al2p(2, 3, 0x400, 7, 2, 1), "IADD3 R2, R3, 0xfffffc00, RZ"),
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

fn ipa_idx(d: u64, a: u64, b: u64, op: u64, pred: u64, more: &[(&str, u64)]) -> Inst {
    let mut fields = vec![
        ("Dest", d),
        ("SrcA", a),
        ("SrcB", b),
        ("SrcC", 255),
        ("IpaOp", op),
        ("Idx", 1),
        ("Imm10", 0x80),
        ("SrcPred", pred),
    ];
    fields.extend_from_slice(more);
    maxwell(Op::Ipa, Src::None, &fields)
}

#[test]
fn indexed_ipa_lowers_to_the_indexed_attribute() {
    const STOP: &str = "stop: indexed IPA whose predicate field the program may read";
    let cases: &[(Inst, &str)] = &[
        (ipa_idx(0, 0, 2, 1, 0, &[]), STOP),
        (ipa_idx(1, 1, 2, 1, 1, &[]), STOP),
        (ipa_idx(5, 1, 2, 1, 2, &[]), STOP),
        (ipa_idx(6, 7, 2, 1, 3, &[]), STOP),
        (ipa_idx(0, 11, 2, 1, 4, &[]), STOP),
        (ipa_idx(1, 1, 2, 1, 5, &[]), STOP),
        (
            ipa_idx(1, 1, 2, 1, 7, &[]),
            "pseudo IPA.PASS.MUL R1, a[R1], R2",
        ),
        (ipa_idx(3, 4, 255, 0, 0, &[]), STOP),
        (ipa_idx(3, 4, 255, 0, 7, &[]), "IPA.PASS R3, a[R4]"),
        (
            ipa_idx(3, 4, 2, 1, 7, &[("Sat", 1)]),
            "pseudo IPA.PASS.MUL.SAT R3, a[R4], R2",
        ),
        (ipa_idx(3, 4, 255, 2, 7, &[]), "IPA.CONSTANT R3, a[R4]"),
        (ipa_idx(3, 4, 255, 3, 7, &[]), "IPA.PASS R3, a[R4]"),
        (
            ipa_idx(3, 4, 2, 1, 7, &[("Msi", 1)]),
            "pseudo IPA.PASS.CENTROID.MUL R3, a[R4], R2",
        ),
        (
            ipa_idx(3, 4, 255, 2, 7, &[("Msi", 1), ("Sat", 1)]),
            "pseudo IPA.CONSTANT.CENTROID.SAT R3, a[R4]",
        ),
        (
            ipa_idx(3, 4, 2, 1, 7, &[("Msi", 2), ("SrcC", 5)]),
            "stop: IPA at an offset or a sample",
        ),
        (
            ipa_idx(3, 4, 255, 0, 7, &[("Msi", 3)]),
            "stop: IPA with the reserved sample mode 3",
        ),
        (
            ipa_idx(3, 4, 255, 0, 7, &[("Imm10", 0)]),
            "IPA.PASS R3, a[R4]",
        ),
        (
            ipa_idx(3, 4, 255, 0, 7, &[("Imm10", 0x13d)]),
            "IPA.PASS R3, a[R4]",
        ),
        (
            ipa_idx(3, 4, 255, 0, 7, &[("SrcC", 5)]),
            "IPA.PASS R3, a[R4]",
        ),
        (
            ipa_idx(3, 4, 255, 0, 7, &[("Msi", 1), ("SrcC", 5)]),
            "IPA.PASS.CENTROID R3, a[R4]",
        ),
        (
            ipa_idx(3, 4, 2, 1, 7, &[("SrcPredInv", 1)]),
            "pseudo IPA.PASS.MUL R3, a[R4], R2",
        ),
        (ipa_idx(3, 4, 255, 0, 0, &[("SrcPredInv", 1)]), STOP),
        (
            ipa_idx(3, 255, 2, 1, 7, &[]),
            "pseudo IPA.PASS.MUL R3, a[0x80], R2",
        ),
        (
            ipa_idx(3, 255, 255, 0, 7, &[("Imm10", 0x94), ("Msi", 1)]),
            "IPA.PASS.CENTROID R3, a[0x94]",
        ),
        (ipa_idx(3, 255, 255, 3, 7, &[]), "stop: IPA.SC"),
        (
            ipa_idx(3, 255, 255, 0, 7, &[("Imm10", 0x81)]),
            "stop: IPA of an unaligned attribute",
        ),
        (ipa_idx(3, 4, 255, 0, 7, &[]), "IPA.PASS R3, a[R4]"),
        (
            ipa_idx(3, 4, 7, 0, 7, &[]),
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
                &[
                    ("X", 1),
                    ("IComp", 2),
                    ("SrcA", 3),
                    ("SrcB", 8),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                ],
            ),
            "pseudo ISETP.EQ.U32.AND.CCX P0, PT, R3, R8, PT",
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
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 17)]),
            "S2R R3, SR_INVOCATION_ID",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 29)]),
            "S2R R3, SR_INVOCATION_INFO",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 30)]),
            "MOV R3, 0x3f800000",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 31)]),
            "MOV R3, 0x3f800000",
        ),
        (
            maxwell(Op::S2r, Src::None, &[("Dest", 3), ("SReg", 19)]),
            "S2R R3, SR_THREAD_KILL",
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
            "F2I.F64.NTZ R1, R2",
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
            "F2F.F32.F16 R1, R2.H0",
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
        // A Y-only result uses the second destination and leaves the X register unused.
        (
            maxwell(
                Op::Tmml,
                Src::None,
                &[
                    ("Dest", 20),
                    ("SrcA", 5),
                    ("TidB", 0x18),
                    ("Dim", 2),
                    ("WMask", 2),
                ],
            ),
            "TMML.LOD R22, R20, R5, 0x2, 0x18, 2D, 0x2",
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
        (
            maxwell(
                Op::SustB,
                Src::None,
                &[
                    ("Dest", 16),
                    ("SrcA", 6),
                    ("SrcC", 9),
                    ("Dim", 3),
                    ("Rgba", 15),
                ],
            ),
            "SUST.P.2D.IGN [R6], R16, R9",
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
            "SUST.P.2D.STRONG.GPU.IGN [R0], R4, R2",
        ),
        (
            maxwell(
                Op::SuredB,
                Src::None,
                &[
                    ("Dest", 15),
                    ("SrcA", 8),
                    ("SrcC", 3),
                    ("Dim", 3),
                    ("Op", 2),
                    ("Size", 0),
                ],
            ),
            "SURED.D.2D.MAX.IGN [R8], R15, R3",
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
        (8, 15, 3, 255)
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
        (6, 16, 9, 15)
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

/// The forms in this instruction table, each as its lowering spells it (their behavior is pinned by the sm86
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
        (
            maxwell(
                Op::Icmp,
                Src::Imm,
                &[
                    ("Dest", 11),
                    ("SrcA", 255),
                    ("Imm20", 17),
                    ("SrcC", 3),
                    ("IComp", 6),
                    ("Signed", 1),
                ],
            ),
            "pseudo ICMP.GE R11, RZ, 0x11, R3",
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

/// These compute form variants lower to the specified instructions; the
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
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 1),
                    ("SrcC", 255),
                    ("ASelect", 0),
                    ("BSelect", 2),
                    ("BVideo", 1),
                ],
            ),
            "pseudo VMAD.SEL R7, R1, R1, RZ, 0x0, 0x2, 0x0",
        ),
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("SrcC", 3),
                    ("ASelect", 14),
                    ("BSelect", 9),
                    ("AvgMode", 2),
                    ("VideoScale", 2),
                    ("Sat", 1),
                    ("BVideo", 1),
                ],
            ),
            "pseudo VMAD.SEL R7, R1, R2, R3, 0xe, 0x9, 0x3a",
        ),
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("Imm16", 0x8001),
                    ("SrcC", 3),
                    ("ASelect", 4),
                    ("BSelect", 8),
                ],
            ),
            "pseudo VMAD.SEL R7, R1, 0xffff8001, R3, 0x4, 0xe, 0x0",
        ),
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("Imm16", 2),
                    ("SrcC", 3),
                    ("Sat", 1),
                ],
            ),
            "pseudo VMAD.SEL R7, R1, 0x2, R3, 0x0, 0x6, 0x10",
        ),
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("SrcC", 3),
                    ("WriteCC", 1),
                    ("BVideo", 1),
                ],
            ),
            "stop: VMAD with the condition code",
        ),
        (
            maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("SrcC", 3),
                    ("VideoScale", 3),
                    ("BVideo", 1),
                ],
            ),
            "stop: VMAD with the reserved scale",
        ),
        (
            maxwell(
                Op::Vsetp,
                Src::None,
                &[
                    ("SrcA", 1),
                    ("Imm16", 0x2),
                    ("ASelect", 2),
                    ("BSelect", 0),
                    ("VComp", 3),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                ],
            ),
            "pseudo VSETP.LE.AND P0, PT, R1, 0x2, PT, 0x2, 0x6",
        ),
        (
            maxwell(
                Op::Vsetp,
                Src::None,
                &[
                    ("SrcA", 1),
                    ("SrcB", 1),
                    ("ASelect", 2),
                    ("BSelect", 6),
                    ("VComp", 3),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("BVideo", 1),
                ],
            ),
            "pseudo VSETP.LE.AND P0, PT, R1, R1, PT, 0x2, 0x6",
        ),
        (
            maxwell(
                Op::Vsetp,
                Src::None,
                &[
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("ASelect", 10),
                    ("BSelect", 6),
                    ("VComp", 1),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("BVideo", 1),
                ],
            ),
            "pseudo VSETP.LT.AND P0, PT, R1, R2, PT, 0xa, 0x6",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// HADD2 with a constant reads it as one binary32 on both lanes (Ryujinx's Hadd2C), the mixed form CBUF_F32; the
/// 32-bit immediate holds two whole halves, low lane in bits 0 to 15 (Hadd232i), with the binary16 output only.
#[test]
fn half_add_constant_and_wide_immediate_forms() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Hadd2,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 255),
                    ("CbufSlot", 1),
                    ("CbufOffset", 0),
                    ("OFmt", 2),
                    ("ASwizzle", 2),
                    ("NegA", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.MRG_H0 R1, -RZ.H0_H0, c[0x1][0x0].F32",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("CbufSlot", 3),
                    ("CbufOffset", 5),
                    ("OFmt", 1),
                    ("ASwizzle", 3),
                    ("NegB", 1),
                    ("AbsB", 1),
                    ("Sat", 1),
                    ("Ftz", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.F32.FTZ.SAT R1, R2.H1_H1, -|c[0x3][0x14]|.F32",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("CbufSlot", 1),
                    ("OFmt", 3),
                    ("ASwizzle", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.MRG_H1 R1, R2.F32, c[0x1][0x0].F32",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Imm32,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Imm", 0x3c00_4000),
                    ("NegA", 1),
                    ("Sat", 1),
                ],
            ),
            "HADD2.SAT R1, -R2, 1, 2",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Imm32,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("Imm", 0xbc00_0001),
                    ("ASwizzle", 2),
                    ("Ftz", 1),
                ],
            ),
            "HADD2.FTZ R1, R2.H0_H0, -1, 5.9604644775390625e-08",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// A source swizzle of F32 reads the register as one binary32 on both lanes (Ryujinx's GetHalfUnpacked), so the
/// instruction takes the mixed form CBUF_F32: lanes widened to binary32, then each result rounded once to binary16.
#[test]
fn half_sources_read_as_f32_take_the_mixed_form() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Hadd2,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 1),
                    ("SrcB", 255),
                    ("OFmt", 2),
                    ("ASwizzle", 1),
                    ("BSwizzle", 2),
                    ("NegB", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.MRG_H0 R1, R1.F32, -RZ.H0_H0",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Reg,
                &[
                    ("Dest", 3),
                    ("SrcA", 3),
                    ("SrcB", 8),
                    ("OFmt", 1),
                    ("ASwizzle", 1),
                    ("BSwizzle", 1),
                    ("AbsA", 1),
                    ("Sat", 1),
                    ("Ftz", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.F32.FTZ.SAT R3, |R3|.F32, R8.F32",
        ),
        (
            maxwell(
                Op::Hadd2,
                Src::Imm,
                &[
                    ("Dest", 4),
                    ("SrcA", 4),
                    ("BimmH0", 0xe0),
                    ("BimmH1", 0xe0),
                    ("OFmt", 3),
                    ("ASwizzle", 1),
                    ("NegA", 1),
                ],
            ),
            "pseudo HADD2.CBUF_F32.MRG_H1 R4, -R4.F32, 0.5, 0.5",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[
                    ("Dest", 3),
                    ("SrcA", 3),
                    ("SrcB", 0),
                    ("OFmt", 1),
                    ("ASwizzle", 1),
                    ("BSwizzle", 1),
                    ("Sat", 1),
                    ("NegA", 1),
                ],
            ),
            "pseudo HMUL2.CBUF_F32.F32.SAT R3, -R3.F32, R0.F32",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[
                    ("Dest", 4),
                    ("SrcA", 5),
                    ("SrcB", 4),
                    ("OFmt", 2),
                    ("ASwizzle", 2),
                    ("BSwizzle", 1),
                    ("AbsB", 1),
                    ("Fmz", 1),
                ],
            ),
            "pseudo HMUL2.CBUF_F32.MRG_H0.FTZ R4, R5.H0_H0, |R4|.F32",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("BimmH0", 0xf0),
                    ("BimmH1", 0x2f0),
                    ("OFmt", 1),
                    ("ASwizzle", 1),
                ],
            ),
            "pseudo HMUL2.CBUF_F32.F32 R1, R2.F32, -1, 1",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Reg,
                &[
                    ("Dest", 3),
                    ("SrcA", 4),
                    ("SrcB", 3),
                    ("SrcC", 2),
                    ("OFmt", 1),
                    ("ASwizzle", 3),
                    ("BSwizzle", 2),
                    ("CSwizzle", 1),
                    ("NegA", 1),
                    ("NegC", 1),
                ],
            ),
            "pseudo HFMA2.CBUF_F32.F32 R3, -R4.H1_H1, R3.H0_H0, -R2.F32",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("BimmH0", 0xf0),
                    ("BimmH1", 0xf0),
                    ("SrcC", 6),
                    ("OFmt", 1),
                    ("ASwizzle", 1),
                    ("CSwizzle", 3),
                    ("NegC", 1),
                    ("Sat", 1),
                ],
            ),
            "pseudo HFMA2.CBUF_F32.F32.SAT R1, R2.F32, 1, 1, -R6.H1_H1",
        ),
        (
            maxwell(
                Op::Hsetp2,
                Src::Reg,
                &[
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("SrcA", 2),
                    ("SrcB", 255),
                    ("FComp2", 6),
                    ("SrcPred", 7),
                    ("ASwizzle", 1),
                    ("BSwizzle", 2),
                ],
            ),
            "pseudo HSETP2.GE.AND.CBUF_F32 P0, PT, R2.F32, RZ.H0_H0, PT",
        ),
        (
            maxwell(
                Op::Hsetp2,
                Src::Imm,
                &[
                    ("DestPred", 1),
                    ("DestPredInv", 7),
                    ("SrcA", 2),
                    ("FComp", 3),
                    ("SrcPred", 1),
                    ("ASwizzle", 1),
                ],
            ),
            "pseudo HSETP2.LE.AND.CBUF_F32 P1, PT, R2.F32, 0, 0, P1",
        ),
        (
            maxwell(
                Op::Hset2,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("Cmp", 1),
                    ("SrcPred", 7),
                    ("BSwizzle", 1),
                    ("Bval", 1),
                ],
            ),
            "pseudo HSET2.LT.BF.AND.CBUF_F32 R1, R2, R3.F32, PT",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// HMUL2 and HFMA2 of binary16 sources with a merge output write one half of the result and keep the other
/// (MRG_H0, MRG_H1); FMZ flushes subnormals and makes a product with a zero factor +0. The reserved flush mode stops.
#[test]
fn half_products_merge_and_flush_to_zero_products() {
    let cases: &[(Inst, &str)] = &[
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[
                    ("Dest", 4),
                    ("SrcA", 5),
                    ("SrcB", 4),
                    ("OFmt", 2),
                    ("ASwizzle", 2),
                    ("BSwizzle", 2),
                ],
            ),
            "pseudo HMUL2.MRG_H0 R4, R5.H0_H0, R4.H0_H0",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[
                    ("Dest", 4),
                    ("SrcA", 5),
                    ("SrcB", 4),
                    ("OFmt", 3),
                    ("ASwizzle", 3),
                    ("BSwizzle", 3),
                    ("Sat", 1),
                ],
            ),
            "pseudo HMUL2.SAT.MRG_H1 R4, R5.H1_H1, R4.H1_H1",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Reg,
                &[
                    ("Dest", 3),
                    ("SrcA", 4),
                    ("SrcB", 3),
                    ("SrcC", 6),
                    ("OFmt", 2),
                    ("ASwizzle", 2),
                    ("BSwizzle", 2),
                    ("CSwizzle", 3),
                    ("NegA", 1),
                ],
            ),
            "pseudo HFMA2.MRG_H0 R3, -R4.H0_H0, R3.H0_H0, R6.H1_H1",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Imm,
                &[
                    ("Dest", 3),
                    ("SrcA", 4),
                    ("BimmH0", 0xf0),
                    ("BimmH1", 0xf0),
                    ("SrcC", 6),
                    ("OFmt", 3),
                    ("NegC", 1),
                ],
            ),
            "pseudo HFMA2.MRG_H1 R3, R4, 1, 1, -R6",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("Fmz", 2)],
            ),
            "pseudo HMUL2.FMZ R1, R2, R3",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("SrcC", 4),
                    ("Fmz", 2),
                    ("OFmt", 2),
                ],
            ),
            "pseudo HFMA2.FMZ.MRG_H0 R1, R2, R3, R4",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Imm32,
                &[("Dest", 1), ("SrcA", 2), ("Imm32", 0x3c00_4000), ("Fmz", 2)],
            ),
            "pseudo HMUL2.FMZ R1, R2, 1, 2",
        ),
        (
            maxwell(
                Op::Hmul2,
                Src::Reg,
                &[("Dest", 1), ("SrcA", 2), ("SrcB", 3), ("Fmz", 3)],
            ),
            "stop: reserved half flush mode",
        ),
        (
            maxwell(
                Op::Hfma2,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("SrcB", 3),
                    ("SrcC", 4),
                    ("OFmt", 1),
                    ("ASwizzle", 2),
                    ("BSwizzle", 3),
                    ("CSwizzle", 2),
                ],
            ),
            "pseudo HFMA2.CBUF_F32.F32 R1, R2.H0_H0, R3.H1_H1, R4.H0_H0",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// F2F between formats and from F16 to F16, and F2I from F16: the half source is the low or (with .SH) the high half
/// of the register; an integer rounding of F16 to F16 is SM86 FRND.F16, a plain F16 to F16 the pseudo-instruction
/// F2F.F16.F16 (sign modifiers, a NaN canonical); conversions between F16, F32 and F64 keep the float rounding.
#[test]
fn conversions_between_float_formats() {
    let f2f = |fields: &[(&str, u64)]| {
        maxwell(
            Op::F2f,
            Src::Reg,
            &[&[("Dest", 1), ("SrcB", 2)], fields].concat(),
        )
    };
    let cases: &[(Inst, &str)] = &[
        (
            f2f(&[("SrcFmt", 1), ("DstFmt", 1), ("RoundMode", 5)]),
            "FRND.F16.FLOOR R1, R2.H0",
        ),
        (
            f2f(&[
                ("SrcFmt", 1),
                ("DstFmt", 1),
                ("RoundMode", 5),
                ("Sh", 1),
                ("Ftz", 1),
            ]),
            "FRND.FTZ.F16.FLOOR R1, R2.H1",
        ),
        (
            f2f(&[("SrcFmt", 1), ("DstFmt", 1), ("AbsB", 1)]),
            "pseudo F2F.F16.F16 R1, |R2.H0|",
        ),
        (
            f2f(&[
                ("SrcFmt", 1),
                ("DstFmt", 1),
                ("AbsB", 1),
                ("Sh", 1),
                ("NegB", 1),
            ]),
            "pseudo F2F.F16.F16 R1, -|R2.H1|",
        ),
        (
            f2f(&[
                ("SrcFmt", 1),
                ("DstFmt", 2),
                ("Sh", 1),
                ("Ftz", 1),
                ("NegB", 1),
            ]),
            "F2F.FTZ.F32.F16 R1, -R2.H1",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 1), ("RoundMode", 3), ("AbsB", 1)]),
            "F2F.F16.F32.RZ R1, |R2|",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 3), ("NegB", 1)]),
            "F2F.F64.F32 R1, -R2",
        ),
        (
            f2f(&[("SrcFmt", 3), ("DstFmt", 2), ("RoundMode", 2)]),
            "F2F.F32.F64.RP R1, R2",
        ),
        (
            f2f(&[("SrcFmt", 1), ("DstFmt", 1), ("RoundMode", 5), ("Sat", 1)]),
            "pseudo MXF2F.F16.F16.FLOOR.SAT R1, R2.H0",
        ),
        (
            f2f(&[("SrcFmt", 1), ("DstFmt", 3), ("Sh", 1)]),
            "pseudo MXF2F.F64.F16 R1, R2.H1",
        ),
        (
            f2f(&[("SrcFmt", 3), ("DstFmt", 1), ("RoundMode", 1), ("NegB", 1)]),
            "pseudo MXF2F.F16.F64.RM R1, -R2",
        ),
        (
            f2f(&[("SrcFmt", 1), ("DstFmt", 2), ("RoundMode", 5)]),
            "pseudo MXF2F.F32.F16.FLOOR R1, R2.H0",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 1), ("RoundMode", 4), ("AbsB", 1)]),
            "pseudo MXF2F.F16.F32.ROUND R1, |R2|",
        ),
        (
            f2f(&[("SrcFmt", 3), ("DstFmt", 2), ("RoundMode", 7), ("Sat", 1)]),
            "pseudo MXF2F.F32.F64.TRUNC.SAT R1, R2",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 3), ("Ftz", 1)]),
            "pseudo MXF2F.FTZ.F64.F32 R1, R2",
        ),
        (
            f2f(&[("SrcFmt", 3), ("DstFmt", 2), ("Ftz", 1), ("RoundMode", 2)]),
            "pseudo MXF2F.FTZ.F32.F64.RP R1, R2",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 2), ("NegB", 1)]),
            "pseudo MXF2F.F32.F32 R1, -R2",
        ),
        (
            f2f(&[("SrcFmt", 3), ("DstFmt", 3), ("RoundMode", 6)]),
            "pseudo MXF2F.F64.F64.CEIL R1, R2",
        ),
        (
            f2f(&[("SrcFmt", 2), ("DstFmt", 1), ("Sat", 1), ("RoundMode", 3)]),
            "pseudo MXF2F.F16.F32.RZ.SAT R1, R2",
        ),
        (
            maxwell(
                Op::F2f,
                Src::CBuf,
                &[
                    ("Dest", 1),
                    ("CbufSlot", 3),
                    ("CbufOffset", 5),
                    ("SrcFmt", 1),
                    ("DstFmt", 2),
                    ("Sh", 1),
                ],
            ),
            "F2F.F32.F16 R1, c[0x3][0x14].H1",
        ),
        (
            maxwell(
                Op::F2f,
                Src::Imm,
                &[
                    ("Dest", 1),
                    ("Imm20", 0x3e000),
                    ("SrcFmt", 1),
                    ("DstFmt", 2),
                    ("Sh", 1),
                    ("NegB", 1),
                ],
            ),
            "F2F.F32.F16 R1, 0xbe00",
        ),
        (
            maxwell(
                Op::F2f,
                Src::Imm,
                &[
                    ("Dest", 2),
                    ("Imm20", 0x3ff00),
                    ("SrcFmt", 3),
                    ("DstFmt", 2),
                ],
            ),
            "F2F.F32.F64 R2, 1",
        ),
        (
            maxwell(
                Op::F2i,
                Src::Reg,
                &[("Dest", 1), ("SrcB", 2), ("SrcFmt", 1), ("IDstFmt", 1)],
            ),
            "F2I.U16.F16.NTZ R1, R2.H0",
        ),
        (
            maxwell(
                Op::F2i,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("SrcFmt", 1),
                    ("IDstFmt", 6),
                    ("Sh", 1),
                    ("RoundMode", 3),
                    ("NegB", 1),
                ],
            ),
            "F2I.F16.TRUNC.NTZ R1, -R2.H1",
        ),
        (
            maxwell(
                Op::F2i,
                Src::Reg,
                &[
                    ("Dest", 1),
                    ("SrcB", 2),
                    ("SrcFmt", 1),
                    ("IDstFmt", 1),
                    ("Ftz", 1),
                ],
            ),
            "pseudo F2I.U16.F16.NTZ.FTZ_IN R1, R2.H0",
        ),
    ];
    for (i, want) in cases {
        assert_eq!(sm86_text(&lower(i)), *want, "{:016x}", i.word);
    }
}

/// F2I from F64 is SM86 F2I.F64 of the register pair (Ryujinx's UnpackReg reads it as one binary64); .FTZ flushes
/// only binary32 inputs, so it has no effect on a binary64 source.
#[test]
fn f2i_from_f64_reads_the_pair() {
    for (fields, want) in [
        (
            &[("SrcFmt", 3), ("IDstFmt", 7), ("RoundMode", 1), ("Ftz", 1)][..],
            "F2I.S64.F64.FLOOR.NTZ R2, R4",
        ),
        (
            &[("SrcFmt", 3), ("IDstFmt", 3), ("NegB", 1)],
            "F2I.U64.F64.NTZ R2, -R4",
        ),
        (
            &[("SrcFmt", 3), ("IDstFmt", 5), ("AbsB", 1)],
            "F2I.S16.F64.NTZ R2, |R4|",
        ),
    ] {
        let i = maxwell(
            Op::F2i,
            Src::Reg,
            &[&[("Dest", 2), ("SrcB", 4)], fields].concat(),
        );
        assert_eq!(sm86_text(&lower(&i)), want, "{:016x}", i.word);
    }
}

struct Lk {
    op: Op,
    src: Src,
    fields: Vec<(&'static str, u64)>,
    to: Option<usize>,
}

fn lk(op: Op, src: Src, fields: &[(&'static str, u64)]) -> Lk {
    Lk {
        op,
        src,
        fields: fields.to_vec(),
        to: None,
    }
}

fn lk_to(op: Op, to: usize, fields: &[(&'static str, u64)]) -> Lk {
    Lk {
        to: Some(to),
        ..lk(op, Src::None, fields)
    }
}

fn lk_word(k: usize, x: &Lk) -> u64 {
    let offset = relift_gpu_sm53::lower::flow::offset;
    let mut fields = x.fields.clone();
    if let Some(t) = x.to {
        let off = offset(t) as i64 - (offset(k) as i64 + 8);
        fields.push(("Imm24", (off as u64) & 0xff_ffff));
    }
    maxwell(x.op, x.src, &fields).word
}

fn lk_bytes(code: &[Lk]) -> Vec<u8> {
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30, 0);
    let mut sph = [0u32; 20];
    sph[0] = 2 | (3 << 5) | (5 << 10);
    sph[18] = 0xf;
    for w in sph {
        b.extend(w.to_le_bytes());
    }
    let mut words: Vec<u64> = code
        .iter()
        .enumerate()
        .map(|(k, x)| lk_word(k, x))
        .collect();
    let k = words.len();
    words.push(lk_word(k, &lk_to(Op::Bra, k, &[("Ccc", 15)])));
    while !words.len().is_multiple_of(3) {
        words.push(maxwell(Op::Nop, Src::None, &[("Ccc", 15)]).word);
    }
    for c in words.chunks(3) {
        b.extend(0u64.to_le_bytes());
        for w in c {
            b.extend(w.to_le_bytes());
        }
    }
    b
}

const LK_SETUP: usize = 9;
const LK_ELECT: usize = 19;
const LK_WAIT: usize = 27;
const LK_RELEASE: usize = 38;

fn lk_ret(guard: Option<(u64, bool)>) -> Lk {
    let mut f = vec![("Ccc", 15)];
    if let Some((p, inv)) = guard {
        f.extend([("Pred", p), ("PredInv", u64::from(inv))]);
    }
    lk(Op::Ret, Src::None, &f)
}

fn lk_mov(d: u64, v: u64) -> Lk {
    lk(
        Op::Mov,
        Src::Imm32,
        &[("Dest", d), ("Imm32", v), ("QuadMask", 0xf)],
    )
}

fn lk_s2r(d: u64, sr: u64) -> Lk {
    lk(Op::S2r, Src::None, &[("Dest", d), ("SReg", sr)])
}

fn lk_isetp(p: u64, a: u64, b: u64, cmp: u64) -> Lk {
    lk(
        Op::Isetp,
        Src::Reg,
        &[
            ("SrcA", a),
            ("SrcB", b),
            ("IComp", cmp),
            ("SrcPred", 7),
            ("DestPred", p),
            ("DestPredInv", 7),
        ],
    )
}

fn lk_load(d: u64, a: u64) -> Lk {
    lk(
        Op::Ldg,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("LsSize", 4),
            ("CacheOp", 1),
            ("E", 1),
        ],
    )
}

fn lk_shr16(d: u64, a: u64) -> Lk {
    lk(
        Op::Shr,
        Src::Imm,
        &[("Dest", d), ("SrcA", a), ("Imm20", 0x10), ("M", 1)],
    )
}

fn lk_program() -> Vec<Lk> {
    vec![
        lk_to(Op::Cal, LK_SETUP, &[("Inc", 1)]),
        lk_to(Op::Cal, LK_WAIT, &[("Inc", 1)]),
        lk_mov(9, 0x3f80_0000),
        lk_to(Op::Cal, LK_RELEASE, &[("Inc", 1)]),
        lk_mov(0, 0),
        lk_mov(1, 0),
        lk_mov(2, 0x3e80_0000),
        lk_mov(3, 0x3f80_0000),
        lk(Op::Exit, Src::None, &[("Ccc", 15)]),
        lk_s2r(1, 15),
        lk_s2r(2, 28),
        lk(
            Op::Lop,
            Src::Imm32,
            &[("Dest", 0), ("SrcA", 1), ("Imm32", 0xff)],
        ),
        lk(
            Op::Lop,
            Src::Imm32,
            &[("Dest", 10), ("SrcA", 1), ("Imm32", 0xfe00)],
        ),
        lk(
            Op::Bfi,
            Src::Imm,
            &[("Dest", 0), ("SrcA", 2), ("Imm20", 0x808), ("SrcC", 0)],
        ),
        lk(
            Op::Iadd,
            Src::Imm32,
            &[("Dest", 10), ("SrcA", 10), ("Imm32", 0x200)],
        ),
        lk(
            Op::Iscadd,
            Src::CBuf,
            &[
                ("Dest", 6),
                ("SrcA", 0),
                ("CbufOffset", 0x194),
                ("WriteCC", 1),
                ("Imm5", 2),
            ],
        ),
        lk_shr16(0, 1),
        lk(
            Op::Iadd,
            Src::CBuf,
            &[("Dest", 7), ("SrcA", 0xff), ("CbufOffset", 0x195), ("X", 1)],
        ),
        lk_ret(None),
        lk_s2r(2, 19),
        lk_s2r(3, 0),
        lk(
            Op::Lop,
            Src::Reg,
            &[
                ("Dest", 2),
                ("SrcA", 0xff),
                ("SrcB", 2),
                ("DestPred", 7),
                ("Lop", 3),
                ("NegB", 1),
            ],
        ),
        lk_isetp(1, 2, 0xff, 5),
        lk(
            Op::Vote,
            Src::None,
            &[("Dest", 2), ("SrcPred", 1), ("VoteMode", 1), ("VpDest", 7)],
        ),
        lk(Op::Flo, Src::Reg, &[("Dest", 2), ("SrcB", 2)]),
        lk_isetp(1, 2, 3, 2),
        lk_ret(None),
        lk_to(Op::Cal, LK_ELECT, &[("Inc", 1)]),
        lk_ret(Some((1, true))),
        lk_load(2, 6),
        lk_shr16(2, 2),
        lk_isetp(1, 2, 0, 2),
        lk_ret(Some((1, false))),
        lk_load(2, 6),
        lk_shr16(2, 2),
        lk_isetp(1, 2, 0, 2),
        lk_to(Op::Bra, 33, &[("Ccc", 15), ("Pred", 1), ("PredInv", 1)]),
        lk_ret(None),
        lk_to(Op::Cal, LK_ELECT, &[("Inc", 1)]),
        lk_ret(Some((1, true))),
        lk_s2r(0, 19),
        lk_isetp(0, 0, 0xff, 5),
        lk(Op::Membar, Src::None, &[("Membar", 3)]),
        lk_ret(Some((0, false))),
        lk(
            Op::Vote,
            Src::None,
            &[("Dest", 0), ("SrcPred", 7), ("VpDest", 7)],
        ),
        lk_s2r(3, 0),
        lk(Op::Flo, Src::Reg, &[("Dest", 2), ("SrcB", 0)]),
        lk(Op::Popc, Src::Reg, &[("Dest", 1), ("SrcB", 0)]),
        lk_isetp(0, 2, 3, 2),
        lk(
            Op::Xmad,
            Src::Reg,
            &[("Dest", 3), ("SrcA", 10), ("SrcB", 1), ("SrcC", 0xff)],
        ),
        lk(
            Op::Xmad,
            Src::Reg,
            &[
                ("Dest", 1),
                ("SrcA", 10),
                ("SrcB", 1),
                ("SrcC", 0xff),
                ("Mrg", 1),
                ("HiloB", 1),
            ],
        ),
        lk(
            Op::Xmad,
            Src::Reg,
            &[
                ("Dest", 1),
                ("SrcA", 10),
                ("SrcB", 1),
                ("SrcC", 3),
                ("HiloA", 1),
                ("XmadCop", 4),
                ("Psl", 1),
                ("HiloB", 1),
            ],
        ),
        lk(
            Op::Red,
            Src::None,
            &[("SrcA", 6), ("SrcB", 1), ("E", 1), ("Pred", 0)],
        ),
        lk_ret(None),
    ]
}

fn lk_lowered(code: &[Lk]) -> Result<Vec<String>, Vec<String>> {
    let p = relift_gpu_sm53::Program::parse(&lk_bytes(code)).expect("parses");
    match relift_gpu_sm53::lower::program(&p) {
        Ok(l) => Ok(l
            .code
            .iter()
            .map(|d| match d {
                Ok(i) => i.to_string(),
                Err(e) => format!("?? {e}"),
            })
            .collect()),
        Err(s) => Err(s.iter().map(|x| x.reason.to_string()).collect()),
    }
}

#[test]
fn ordered_ticket_lock_lowers_to_a_pixel_interlock() {
    let code = lk_lowered(&lk_program()).unwrap_or_else(|e| panic!("{e:?}"));
    assert_eq!(code[0], "NOP");
    assert_eq!(code[1], "MXLOCK.BEGIN");
    assert_eq!(code[3], "MXLOCK.END");
    assert_eq!(code[8], "EXIT");
    assert_eq!(code.iter().filter(|c| c.starts_with("MXLOCK")).count(), 2);
    assert!(code[LK_SETUP..].iter().all(|c| c == "NOP"), "{code:?}");
}

#[test]
fn ordered_ticket_lock_lowering_translates_with_the_interlock() {
    let p = relift_gpu_sm53::Program::parse(&lk_bytes(&lk_program())).expect("parses");
    let l = relift_gpu_sm53::lower::program(&p).expect("lowers");
    let s = relift_gpu_nv::translate::translate(&l).unwrap_or_else(|e| panic!("{e:?}"));
    assert!(s.interface.interlock);
}

fn lk_refuses(edit: impl FnOnce(&mut Vec<Lk>), what: &str) {
    let mut code = lk_program();
    edit(&mut code);
    match lk_lowered(&code) {
        Ok(c) => panic!("{what}: lowered {c:?}"),
        Err(r) => assert!(
            r.iter().any(|x| x.contains("SR_ORDERING_TICKET")),
            "{what}: {r:?}"
        ),
    }
}

fn lk_set(code: &mut [Lk], k: usize, name: &'static str, v: u64) {
    match code[k].fields.iter_mut().find(|(n, _)| *n == name) {
        Some(f) => f.1 = v,
        None => code[k].fields.push((name, v)),
    }
}

#[test]
fn ordered_ticket_lock_refuses_every_perturbation() {
    let nop = || lk(Op::Nop, Src::None, &[("Ccc", 15)]);
    lk_refuses(|c| lk_set(c, 14, "Imm32", 0x300), "hold step");
    lk_refuses(|c| lk_set(c, 12, "Imm32", 0xff00), "hold mask");
    lk_refuses(|c| lk_set(c, 11, "Imm32", 0x7f), "slot mask");
    lk_refuses(|c| lk_set(c, 13, "Imm20", 0x810), "affinity field");
    lk_refuses(|c| lk_set(c, 15, "CbufOffset", 0x196), "slot base");
    lk_refuses(|c| lk_set(c, 17, "CbufOffset", 0x196), "slot base high");
    lk_refuses(|c| lk_set(c, 15, "Imm5", 3), "slot stride");
    lk_refuses(|c| lk_set(c, 10, "SReg", 15), "affinity register");
    lk_refuses(
        |c| lk_set(c, 31, "SrcB", 1),
        "wait compares the whole ticket",
    );
    lk_refuses(
        |c| lk_set(c, 35, "SrcB", 1),
        "loop compares the whole ticket",
    );
    lk_refuses(|c| lk_set(c, 33, "SrcA", 8), "loop loads another word");
    lk_refuses(|c| lk_set(c, 29, "CacheOp", 0), "wait load not .CG");
    lk_refuses(|c| lk_set(c, 31, "IComp", 5), "wait not equal");
    lk_refuses(|c| lk_set(c, 52, "SrcA", 8), "release address");
    lk_refuses(|c| lk_set(c, 52, "SrcB", 3), "release amount");
    lk_refuses(|c| lk_set(c, 52, "Pred", 1), "release guard");
    lk_refuses(
        |c| lk_set(c, 49, "SrcA", 9),
        "release multiplies another value",
    );
    lk_refuses(|c| lk_set(c, 47, "SrcB", 2), "release counts another mask");
    lk_refuses(|c| c[23] = nop(), "elect without the vote");
    lk_refuses(|c| lk_set(c, 25, "SrcB", 2), "elect compares another lane");
    lk_refuses(
        |c| lk_set(c, 19, "SReg", 0),
        "elect without the helper test",
    );
    lk_refuses(
        |c| lk_set(c, 43, "PredInv", 1),
        "release helper test inverted",
    );
    lk_refuses(|c| c[42] = nop(), "release without the barrier");
    lk_refuses(
        |c| c[2] = lk(Op::Exit, Src::None, &[("Ccc", 15), ("Pred", 0)]),
        "a guarded exit in the section",
    );
    lk_refuses(|c| c.swap(1, 3), "release before wait");
    lk_refuses(
        |c| c[2] = lk_to(Op::Cal, LK_SETUP, &[("Inc", 1)]),
        "the setup called twice",
    );
    lk_refuses(|c| c.swap(0, 1), "the wait before the setup");
    lk_refuses(|c| c[3] = nop(), "no release");
    lk_refuses(|c| c[2] = lk_mov(6, 0), "address clobbered in the section");
    lk_refuses(|c| c[2] = lk_mov(10, 0), "hold clobbered in the section");
    lk_refuses(
        |c| {
            c[2] = lk(
                Op::Mov,
                Src::Reg,
                &[("Dest", 9), ("SrcA", 2), ("QuadMask", 0xf)],
            )
        },
        "the section reads a lock temporary",
    );
    lk_refuses(
        |c| {
            c[4] = lk(
                Op::Mov,
                Src::Reg,
                &[("Dest", 0), ("SrcA", 1), ("QuadMask", 0xf)],
            )
        },
        "the output reads the release's count",
    );
    lk_refuses(
        |c| {
            c[4] = lk(
                Op::Sel,
                Src::Reg,
                &[("Dest", 0), ("SrcA", 9), ("SrcB", 9), ("SrcPred", 0)],
            )
        },
        "the output reads the release's predicate",
    );
    lk_refuses(
        |c| {
            c[2] = lk(
                Op::Mov,
                Src::CBuf,
                &[("Dest", 9), ("CbufOffset", 0x194), ("QuadMask", 0xf)],
            )
        },
        "the section reads the slot base",
    );
    lk_refuses(
        |c| c[2] = lk_to(Op::Bra, 4, &[("Ccc", 15), ("Pred", 0)]),
        "a branch past the release",
    );
    lk_refuses(
        |c| c[2] = lk_to(Op::Cal, LK_ELECT, &[("Inc", 1)]),
        "the elect called from the section",
    );
    lk_refuses(
        |c| c[2] = lk_to(Op::Cal, LK_WAIT, &[("Inc", 1)]),
        "a second wait",
    );
}

#[test]
fn ordering_ticket_alone_stays_a_named_stop() {
    for (sr, name) in [(15, "SR_ORDERING_TICKET"), (28, "SR_AFFINITY")] {
        match lower(&maxwell(Op::S2r, Src::None, &[("Dest", 2), ("SReg", sr)])) {
            Lowered::Stop(r) => assert!(r.contains(name), "{r}"),
            other => panic!("{sr}: {other:?}"),
        }
    }
}

#[test]
fn the_lock_slot_base_outside_a_lock_stops() {
    let mut code = lk_program();
    for k in [9, 10] {
        code[k] = lk_mov(9 + k as u64, 0);
    }
    code[15] = lk(
        Op::Mov,
        Src::CBuf,
        &[("Dest", 6), ("CbufOffset", 0x194), ("QuadMask", 0xf)],
    );
    let r = lk_lowered(&code).expect_err("reads the slot base");
    assert!(r.iter().any(|x| x.contains("slot base")), "{r:?}");
}
