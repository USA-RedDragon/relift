use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::lower::flow::{flow, offset};
use relift_gpu_sm53::lower::{program, stops};
use relift_gpu_sm53::{Op, Program, Src};

/// One synthetic instruction: the encoding, its fields, and a branch
/// target index (for the forms with one).
struct I {
    op: Op,
    src: Src,
    fields: Vec<(&'static str, u64)>,
    to: Option<usize>,
}

fn i(op: Op, fields: &[(&'static str, u64)]) -> I {
    I {
        op,
        src: Src::None,
        fields: fields.to_vec(),
        to: None,
    }
}

fn to(op: Op, t: usize, fields: &[(&'static str, u64)]) -> I {
    I {
        to: Some(t),
        ..i(op, fields)
    }
}

fn mov(d: u64, v: u64) -> I {
    I {
        src: Src::Imm32,
        ..i(Op::Mov, &[("Dest", d), ("Imm32", v), ("QuadMask", 0xf)])
    }
}

const T: (&str, u64) = ("Ccc", 15);
const P0: (&str, u64) = ("Pred", 0);

/// The word of instruction `k`: its encoding with the fields set, the
/// guard PT unless the fields name one, and the target as an offset from
/// the instruction after it.
fn word(k: usize, x: &I) -> u64 {
    let e = ENCODINGS
        .iter()
        .find(|e| (e.op, e.src) == (x.op, x.src))
        .expect("an encoding");
    let mut fields = vec![("Pred", 7)];
    fields.extend(x.fields.iter().copied());
    if let Some(t) = x.to {
        let off = offset(t) as i64 - (offset(k) as i64 + 8);
        fields.push(("Imm24", (off as u64) & 0xff_ffff));
    }
    let mut w = e.bits;
    for (name, v) in fields {
        let Some(f) = e.form.field(name) else {
            continue;
        };
        // A value split over several parts fills them from the lowest shift, each with as many bits as its mask.
        let mut parts = f.parts.to_vec();
        parts.sort_by_key(|p| p.0);
        let mut rest = v;
        for (shift, mask) in parts {
            let bits = mask.count_ones();
            let part = if f.kind == Kind::Bool && v != 0 {
                mask
            } else {
                let x = rest & ((1u64 << bits) - 1);
                rest >>= bits;
                x & mask
            };
            w = (w & !(mask << shift)) | (part << shift);
        }
    }
    w
}

/// A fragment program of `code` (bundles with zero scheduling words),
/// ending in `BRA` to itself.
fn fragment(code: &[I]) -> Program {
    Program::parse(&fragment_bytes(code)).expect("parses")
}

fn fragment_bytes(code: &[I]) -> Vec<u8> {
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30, 0);
    let mut sph = [0u32; 20];
    sph[0] = 2 | (3 << 5) | (5 << 10);
    sph[18] = 0xf;
    for w in sph {
        b.extend(w.to_le_bytes());
    }
    let mut words: Vec<u64> = code.iter().enumerate().map(|(k, x)| word(k, x)).collect();
    let k = words.len();
    words.push(word(k, &to(Op::Bra, k, &[T])));
    while !words.len().is_multiple_of(3) {
        words.push(word(0, &i(Op::Nop, &[])));
    }
    for c in words.chunks(3) {
        b.extend(0u64.to_le_bytes());
        for w in c {
            b.extend(w.to_le_bytes());
        }
    }
    b
}

/// The SM86 text of each lowered word.
fn lowered(p: &Program) -> Vec<String> {
    let l = program(p).expect("lowers");
    l.code
        .iter()
        .map(|d| match d {
            Ok(i) => i.to_string(),
            Err(e) => format!("?? {e}"),
        })
        .collect()
}

fn translates(p: &Program) {
    let l = program(p).expect("lowers");
    if let Err(e) = relift_gpu_nv::translate::translate(&l) {
        panic!("translate: {e:?}");
    }
}

#[test]
fn geometry_constant_stream_selects_literal_spirv_streams() {
    let mut bytes = fragment_bytes(&[
        I {
            src: Src::CBuf,
            ..i(
                Op::Out,
                &[
                    ("Dest", 1),
                    ("SrcA", 2),
                    ("OutType", 3),
                    ("CbufSlot", 1),
                    ("CbufOffset", 3),
                ],
            )
        },
        i(Op::Exit, &[T]),
    ]);
    for (k, w) in [
        (0, 2_u32 | (3 << 5) | (4 << 10) | (1 << 28)),
        (2, 1 << 24),
        (3, 1 << 24),
        (4, 1),
        (18, 0),
    ] {
        let start = 0x30 + k * 4;
        bytes[start..start + 4].copy_from_slice(&w.to_le_bytes());
    }
    let p = Program::parse(&bytes).unwrap();
    let l = program(&p).unwrap();
    let s = relift_gpu_nv::translate::translate(&l).unwrap();
    let mut ops = Vec::new();
    let mut words = &s.spirv[5..];
    while !words.is_empty() {
        let n = (words[0] >> 16) as usize;
        ops.push((words[0] & 0xffff, &words[1..n]));
        words = &words[n..];
    }
    let mut streams = Vec::new();
    for (op, args) in &ops {
        match op {
            218 | 219 => streams.push((*op, 0)),
            220 | 221 => {
                let (_, literal) = ops
                    .iter()
                    .find(|(op, a)| *op == 43 && a[1] == args[0])
                    .unwrap();
                streams.push((*op, literal[2]));
            }
            _ => {}
        }
    }
    assert_eq!(
        streams,
        [
            (218, 0),
            (219, 0),
            (220, 1),
            (221, 1),
            (220, 2),
            (221, 2),
            (220, 3),
            (221, 3)
        ]
    );
}

#[test]
fn txa_queries_the_texture_address_not_its_color() {
    for (mask, ndv) in [(15, 0), (9, 1)] {
        let p = fragment(&[
            mov(4, u64::from(0.25f32.to_bits())),
            mov(5, u64::from(0.75f32.to_bits())),
            i(
                Op::Txa,
                &[
                    ("Dest", 0),
                    ("SrcA", 4),
                    ("TidB", 13),
                    ("WMask", mask),
                    ("Ndv", ndv),
                ],
            ),
            i(Op::Exit, &[T]),
        ]);
        let l = program(&p).unwrap();
        let i = l.code[2].as_ref().unwrap();
        assert_eq!(i.mnemonic, "TXA");
        assert_eq!(i.has("NDV"), ndv != 0);
        assert_eq!(
            (i.fields.rd, i.fields.rc, i.fields.ra, i.fields.mask),
            (0, 2, 4, mask as u8)
        );
        let s = relift_gpu_nv::translate::translate(&l).unwrap();
        assert!(s.interface.textures.contains(&(2, 52)));
        assert!(s.interface.texture_dims.contains_key(&(2, 52)));
        let mut words = &s.spirv[5..];
        let mut ops = Vec::new();
        while !words.is_empty() {
            ops.push(words[0] & 0xffff);
            words = &words[(words[0] >> 16) as usize..];
        }
        assert!(ops.contains(&103) && ops.contains(&105));
        assert!(!ops.iter().any(|op| (87..=97).contains(op)));
    }
}

#[test]
fn pixel_covered_addresses_a_bit_with_a_signed_displacement() {
    let p = fragment(&[
        mov(2, 3),
        i(
            Op::Pixld,
            &[("PixMode", 2), ("DestPred", 3), ("SrcA", 2), ("Imm8", 255)],
        ),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(lowered(&p)[1], "PIXLD.COVERED R0, P3, R2, -0x1");
    let s = relift_gpu_nv::translate::translate(&program(&p).unwrap()).unwrap();
    assert!(s.interface.builtins.contains(&20));
    assert!(!s.interface.builtins.contains(&18));
}

#[test]
fn pixel_offsets_follow_the_raster_sample_count() {
    let p = fragment(&[
        i(Op::Pixld, &[("PixMode", 0), ("DestPred", 7), ("SrcA", 255)]),
        i(
            Op::Pixld,
            &[
                ("PixMode", 3),
                ("DestPred", 7),
                ("SrcA", 255),
                ("Imm8", 1),
                ("Dest", 1),
            ],
        ),
        i(
            Op::Pixld,
            &[("PixMode", 4), ("DestPred", 7), ("SrcA", 255), ("Dest", 2)],
        ),
        i(Op::Exit, &[T]),
    ]);
    let s = relift_gpu_nv::translate::translate(&program(&p).unwrap()).unwrap();
    assert!(s.interface.builtins.contains(&20));
    assert!(!s.interface.builtins.contains(&18));
    let mut count = 0;
    let mut words = &s.spirv[5..];
    while !words.is_empty() {
        let n = (words[0] >> 16) as usize;
        if words[0] & 0xffff == 71 && words[2..n] == [1, 0x403] {
            count += 1;
        }
        words = &words[n..];
    }
    assert_eq!(count, 1);
    for mode in [6, 7] {
        let p = fragment(&[i(Op::Pixld, &[("PixMode", mode)]), i(Op::Exit, &[T])]);
        assert_eq!(reasons(&p), ["reserved PIXLD mode"]);
    }
}

#[test]
fn pixel_inputs_use_the_fragment_sample_builtins() {
    let mut bytes = fragment_bytes(&[
        i(
            Op::Pixld,
            &[("SrcA", 255), ("DestPred", 7), ("PixMode", 1), ("Dest", 4)],
        ),
        i(
            Op::Pixld,
            &[("SrcA", 255), ("DestPred", 7), ("PixMode", 5), ("Dest", 0)],
        ),
        i(Op::Exit, &[T]),
    ]);
    bytes[0x30 + 19 * 4] = 1;
    let p = Program::parse(&bytes).unwrap();
    let s = relift_gpu_nv::translate::translate(&program(&p).unwrap()).unwrap();
    let mut masks = Vec::new();
    let mut vars = Vec::new();
    let mut words = &s.spirv[5..];
    while !words.is_empty() {
        let n = (words[0] >> 16) as usize;
        match words[0] & 0xffff {
            71 if words[2] == 11 && words[3] == 20 => masks.push(words[1]),
            59 => vars.push((words[2], words[3])),
            _ => {}
        }
        words = &words[n..];
    }
    assert!(s.interface.builtins.contains(&18));
    let mut classes: Vec<_> = vars
        .into_iter()
        .filter_map(|(id, class)| masks.contains(&id).then_some(class))
        .collect();
    classes.sort_unstable();
    assert_eq!(classes, [1, 3]);
}

fn al2p(d: u64, a: u64, imm: u64, pred: u64) -> I {
    i(
        Op::Al2p,
        &[("Dest", d), ("SrcA", a), ("Imm11", imm), ("DestPred", pred)],
    )
}

fn isetp_p(d: u64, a: u64) -> I {
    I {
        src: Src::Reg,
        ..i(
            Op::Isetp,
            &[
                ("DestPred", d),
                ("DestPredInv", 7),
                ("SrcA", a),
                ("SrcB", 255),
                ("SrcPred", 7),
                ("IComp", 2),
            ],
        )
    }
}

const AL2P_READ: &str = "AL2P whose destination predicate the program may read";

#[test]
fn al2p_with_a_predicate_lowers_and_translates() {
    let p = fragment(&[
        al2p(0, 4, 0x80, 0),
        al2p(7, 0, 0x84, 1),
        al2p(1, 7, 0x84, 5),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(
        lowered(&p)[..3],
        [
            "IADD3 R0, R4, 0x80, RZ",
            "IADD3 R7, R0, 0x84, RZ",
            "IADD3 R1, R7, 0x84, RZ"
        ]
    );
    translates(&p);
}

#[test]
fn al2p_predicate_overwritten_on_every_path_lowers() {
    let p = fragment(&[
        al2p(1, 4, 0x80, 0),
        to(Op::Bra, 4, &[T, ("Pred", 2)]),
        isetp_p(0, 1),
        to(Op::Bra, 5, &[T]),
        isetp_p(0, 2),
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(lowered(&p)[0], "IADD3 R1, R4, 0x80, RZ");
    translates(&p);
}

#[test]
fn a_logic_operation_overwrites_the_predicate() {
    let lop = I {
        src: Src::Reg,
        ..i(
            Op::Lop,
            &[
                ("Dest", 9),
                ("SrcA", 4),
                ("SrcB", 6),
                ("DestPred", 0),
                ("PredicateOp", 3),
            ],
        )
    };
    let p = fragment(&[
        al2p(1, 4, 0x80, 0),
        lop,
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(lowered(&p)[0], "IADD3 R1, R4, 0x80, RZ");
}

#[test]
fn al2p_predicate_read_on_some_path_stops() {
    let guarded_read = fragment(&[al2p(1, 4, 0x80, 0), i(Op::Exit, &[T, P0])]);
    assert_eq!(reasons(&guarded_read), [AL2P_READ]);
    let one_path = fragment(&[
        al2p(1, 4, 0x80, 0),
        to(Op::Bra, 3, &[T, ("Pred", 2)]),
        isetp_p(0, 1),
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(reasons(&one_path), [AL2P_READ]);
    let guarded_write = fragment(&[
        al2p(1, 4, 0x80, 0),
        I {
            fields: [isetp_p(0, 1).fields, vec![("Pred", 2)]].concat(),
            ..isetp_p(0, 1)
        },
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(reasons(&guarded_write), [AL2P_READ]);
    let source = fragment(&[
        al2p(1, 4, 0x80, 0),
        I {
            fields: [isetp_p(3, 1).fields, vec![("SrcPred", 0)]].concat(),
            ..isetp_p(3, 1)
        },
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(reasons(&source), [AL2P_READ]);
}

#[test]
fn al2p_predicate_in_a_dispatch_program_follows_every_jump() {
    let brx = || i(Op::Brx, &[("SrcA", 3), ("Pred", 2), T]);
    let written = fragment(&[
        al2p(1, 4, 0x80, 0),
        isetp_p(0, 1),
        brx(),
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert!(flow(&written.code).unwrap().dispatch);
    assert_eq!(lowered(&written)[0], "IADD3 R1, R4, 0x80, RZ");
    let jumped = fragment(&[
        al2p(1, 4, 0x80, 0),
        brx(),
        isetp_p(0, 1),
        i(Op::Exit, &[T]),
        i(Op::Exit, &[T, P0]),
    ]);
    assert_eq!(reasons(&jumped), [AL2P_READ]);
}

fn ipa_idx(d: u64, a: u64, pred: u64) -> I {
    i(
        Op::Ipa,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("SrcB", 2),
            ("SrcC", 255),
            ("IpaOp", 1),
            ("Idx", 1),
            ("Imm10", 0x80),
            ("SrcPred", pred),
        ],
    )
}

const IPA_READ: &str = "indexed IPA whose predicate field the program may read";

#[test]
fn indexed_ipa_predicate_field_unread_lowers() {
    let p = fragment(&[
        al2p(1, 4, 0x80, 0),
        al2p(7, 4, 0x84, 1),
        ipa_idx(0, 1, 0),
        ipa_idx(1, 7, 1),
        isetp_p(0, 5),
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(
        lowered(&p)[2..4],
        ["IPA.PASS.MUL R0, a[R1], R2", "IPA.PASS.MUL R1, a[R7], R2"]
    );
    translates(&p);
}

#[test]
fn indexed_ipa_predicate_field_read_stops() {
    let p = fragment(&[
        al2p(1, 4, 0x80, 0),
        ipa_idx(0, 1, 0),
        i(Op::Exit, &[T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(reasons(&p), [IPA_READ]);
}

fn reasons(p: &Program) -> Vec<&'static str> {
    stops(p).iter().map(|s| s.reason).collect()
}

#[test]
fn maxwell_nested_calls_unwind_returns_and_preserve_outer_break() {
    let p = fragment(&[
        to(Op::Pbk, 3, &[]),
        to(Op::Cal, 4, &[("Inc", 1)]),
        i(Op::Brk, &[T]),
        i(Op::Exit, &[T]),
        to(Op::Pret, 7, &[("Inc", 1)]),
        to(Op::Bra, 8, &[T]),
        mov(1, 99),
        i(Op::Ret, &[T]),
        to(Op::Ssy, 10, &[]),
        i(Op::Ret, &[T, P0]),
        i(Op::Ret, &[T]),
    ]);
    let f = flow(&p.code).unwrap();
    assert_eq!(f.pops[&2], 3);
    assert_eq!(f.pops[&7], 2);
    assert_eq!(f.pops[&9], 7);
    assert_eq!(f.pops[&10], 7);
    assert!(!f.reached[6]);
    let t = lowered(&p);
    assert_eq!(t[9], "@P0 BRA 0x70");
    translates(&p);
}

#[test]
fn maxwell_shared_return_writes_a_selector_for_each_caller() {
    let p = fragment(&[
        to(Op::Cal, 3, &[("Inc", 1)]),
        to(Op::Cal, 3, &[("Inc", 1)]),
        i(Op::Exit, &[T]),
        mov(0, 17),
        i(Op::Ret, &[T]),
    ]);
    let t = lowered(&p);
    assert_eq!(t.iter().filter(|v| v.starts_with("BSSY.SEL")).count(), 2);
    assert_eq!(program(&p).unwrap().brx[&4], [1, 2]);
    translates(&p);
}

#[test]
fn maxwell_long_jump_unwinds_a_return_only_on_the_taken_edge() {
    let p = fragment(&[
        to(Op::Plongjmp, 6, &[]),
        to(Op::Cal, 4, &[("Inc", 1)]),
        i(Op::Longjmp, &[T]),
        mov(1, 99),
        i(Op::Longjmp, &[T, P0, ("PredInv", 1)]),
        i(Op::Ret, &[T]),
        mov(0, 42),
        i(Op::Exit, &[T]),
    ]);
    let f = flow(&p.code).unwrap();
    assert_eq!(f.pops[&2], 6);
    assert_eq!(f.pops[&4], 6);
    assert_eq!(f.pops[&5], 2);
    assert!(!f.reached[3]);
    assert_eq!(lowered(&p)[4], "@!P0 BRA 0x60");
    translates(&p);
}

#[test]
fn maxwell_absolute_edges_use_the_guest_bundle_base() {
    let base = 0x1234_0000u32;
    let p = fragment(&[
        i(
            Op::Jcal,
            &[("Imm32", u64::from(base) + offset(2)), ("Inc", 1)],
        ),
        i(Op::Exit, &[T]),
        i(Op::Jmp, &[("Imm32", u64::from(base) + 32), T]),
        i(Op::Ret, &[T]),
    ]);
    let mut p = p;
    p.code.extend_from_slice(&[0; 8]);
    p.code
        .extend_from_slice(&word(3, &i(Op::Ret, &[T])).to_le_bytes());
    p.code.resize(64, 0);
    assert!(program(&p).is_err());
    let l = relift_gpu_sm53::lower::program_at(&p, base, None).unwrap();
    assert_eq!(l.code[2].as_ref().unwrap().to_string(), "BRA 0x30");
    assert_eq!(l.code[3].as_ref().unwrap().to_string(), "BRA 0x10");
    relift_gpu_nv::translate::translate(&l).unwrap();
    assert!(relift_gpu_sm53::lower::program_at(&p, base + 64, None).is_err());
}

#[test]
fn maxwell_absolute_table_is_rebased_before_the_switch() {
    let mut p = table_brx();
    let base = 0x8000_0000u32;
    let jmx = i(Op::Jmx, &[("Imm32", 16), ("SrcA", 0), T]);
    let at = offset(5) as usize;
    p.code[at..at + 8].copy_from_slice(&word(5, &jmx).to_le_bytes());
    let b = bank(&[base + 48, base + 64, base + 88]);
    assert!(relift_gpu_sm53::lower::program_with_bank(&p, Some(&b)).is_err());
    let l = relift_gpu_sm53::lower::program_at(&p, base, Some(&b)).unwrap();
    assert_eq!(l.brx[&5], [6, 7, 9]);
    let jump = l.code[5].as_ref().unwrap();
    assert_eq!((64 + jump.fields.offset) as u32, 16u32.wrapping_sub(base));
    relift_gpu_nv::translate::translate(&l).unwrap();
}

#[test]
fn maxwell_inner_push_cannot_overwrite_the_live_return_selector() {
    let p = fragment(&[
        to(Op::Cal, 3, &[("Inc", 1)]),
        to(Op::Cal, 3, &[("Inc", 1)]),
        i(Op::Exit, &[T]),
        to(Op::Ssy, 2, &[]),
        i(Op::Ret, &[T]),
    ]);
    let f = flow(&p.code).unwrap();
    assert!(f.selecting.contains(&0) && f.selecting.contains(&1));
    assert!(!f.selecting.contains(&3));
    translates(&p);
}

#[test]
fn maxwell_unsupported_stack_forms_fail_explicitly() {
    for op in [Op::Ret, Op::Longjmp] {
        let p = fragment(&[i(op, &[T])]);
        assert_eq!(reasons(&p), ["pop with no push of its kind"]);
    }
    for op in [Op::Cal, Op::Pret] {
        let p = fragment(&[to(op, 1, &[]), i(Op::Exit, &[T])]);
        assert_eq!(reasons(&p), ["call or pre-return with .NOINC"]);
    }
    let p = fragment(&[to(Op::Pexit, 8, &[]), i(Op::Exit, &[T])]);
    assert_eq!(reasons(&p), ["control push target outside the code"]);
}

#[test]
fn maxwell_located_lepc_needs_hardware_confirmation() {
    let p = fragment(&[
        i(Op::Lepc, &[("Dest", 2), P0, ("PredInv", 1)]),
        mov(0, 1),
        mov(1, 2),
        i(Op::Lepc, &[("Dest", 3)]),
        i(Op::Exit, &[T]),
    ]);
    assert!(program(&p).is_err());
    let l = relift_gpu_sm53::lower::program_at(&p, 0x1000, None).unwrap();
    assert_eq!(
        l.code[0].as_ref().unwrap().to_string(),
        "@!P0 MOV R2, 0x1008"
    );
    assert_eq!(l.code[3].as_ref().unwrap().to_string(), "MOV R3, 0x1028");
    relift_gpu_nv::translate::translate(&l).unwrap();
}

#[test]
fn tex_offset_from_a_zero_register_move_is_constant() {
    let p = fragment(&[
        I {
            src: Src::Reg,
            ..i(Op::Mov, &[("SrcA", 255), ("Dest", 8), ("QuadMask", 15)])
        },
        i(
            Op::Tex,
            &[
                ("DestPred", 7),
                ("Dim", 2),
                ("WMask", 7),
                ("SrcA", 4),
                ("SrcB", 8),
                ("TidB", 8),
                ("Lod", 1),
                ("Aoffi", 1),
            ],
        ),
        i(Op::Exit, &[T]),
    ]);
    translates(&p);
}

#[test]
fn maxwell_texture_sources_translate_whole() {
    for (op, dim, offset) in [(Op::Txd, 2, 0), (Op::Txd, 3, 0), (Op::Tld, 2, 1)] {
        let p = fragment(&[
            mov(8, 0),
            i(
                op,
                &[
                    ("DestPred", 7),
                    ("Dim", dim),
                    ("WMask", 5),
                    ("SrcA", 4),
                    ("SrcB", 8),
                    ("TidB", 12),
                    ("Toff", offset),
                ],
            ),
            i(Op::Exit, &[T]),
        ]);
        translates(&p);
    }
}

#[test]
fn pset_materializes_a_predicate_with_two_true_inputs() {
    let p = fragment(&[
        i(
            Op::Pset,
            &[
                ("Dest", 39),
                ("Src2Pred", 0),
                ("Src1Pred", 7),
                ("SrcPred", 7),
            ],
        ),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(lowered(&p)[0], "PSET.AND.AND R39, P0, PT, PT");
    translates(&p);
}

#[test]
fn ssy_and_sync_become_bssy_and_branches() {
    let p = fragment(&[
        to(Op::Ssy, 6, &[]),
        to(Op::Bra, 4, &[T, P0]),
        mov(0, 1),
        i(Op::Sync, &[T]),
        mov(0, 2),
        i(Op::Sync, &[T]),
        mov(1, 3),
        i(Op::Exit, &[T]),
    ]);
    let f = flow(&p.code).expect("resolves");
    assert_eq!(f.pushes.into_iter().collect::<Vec<_>>(), [(0, (0, 6))]);
    assert_eq!(f.pops.into_iter().collect::<Vec<_>>(), [(3, 6), (5, 6)]);
    let t = lowered(&p);
    assert_eq!(t[0], "BSSY B0, 0x60");
    assert_eq!(t[1], "@P0 BRA 0x40");
    assert_eq!(t[3], "BRA 0x60");
    assert_eq!(t[5], "BRA 0x60");
    assert_eq!(t[7], "EXIT");
    translates(&p);
}

#[test]
fn a_guarded_sync_falls_through_when_its_guard_fails() {
    let p = fragment(&[
        to(Op::Ssy, 4, &[]),
        i(Op::Sync, &[T, P0, ("PredInv", 1)]),
        mov(0, 1),
        i(Op::Sync, &[T]),
        i(Op::Exit, &[T]),
    ]);
    let t = lowered(&p);
    assert_eq!(t[1], "@!P0 BRA 0x40");
    assert_eq!(t[3], "BRA 0x40");
    translates(&p);
}

#[test]
fn continue_unwinds_sync_but_preserves_the_outer_break() {
    let p = fragment(&[
        to(Op::Pbk, 7, &[]),
        to(Op::Pcnt, 6, &[]),
        to(Op::Ssy, 5, &[]),
        i(Op::Cont, &[T, P0]),
        i(Op::Sync, &[T]),
        i(Op::Cont, &[T]),
        i(Op::Brk, &[T]),
        i(Op::Exit, &[T]),
    ]);
    let t = lowered(&p);
    assert_eq!(t[1], "BSSY B1, 0x60");
    assert_eq!(t[3], "@P0 BRA 0x60");
    assert_eq!(t[5], "BRA 0x60");
    assert_eq!(t[6], "BRA 0x70");
    translates(&p);
}

#[test]
fn brk_unwinds_the_ssy_entries_above_its_pbk() {
    let p = fragment(&[
        to(Op::Pbk, 7, &[]),
        to(Op::Ssy, 5, &[]),
        i(Op::Brk, &[T, P0]),
        mov(0, 1),
        i(Op::Sync, &[T]),
        to(Op::Bra, 1, &[T, ("Pred", 1)]),
        i(Op::Brk, &[T]),
        i(Op::Exit, &[T]),
    ]);
    let f = flow(&p.code).expect("resolves");
    assert_eq!(
        f.pushes.into_iter().collect::<Vec<_>>(),
        [(0, (0, 7)), (1, (1, 5))]
    );
    assert_eq!(
        f.pops.into_iter().collect::<Vec<_>>(),
        [(2, 7), (4, 5), (6, 7)]
    );
    let t = lowered(&p);
    assert_eq!(t[0], "BSSY B0, 0x70");
    assert_eq!(t[1], "BSSY B1, 0x50");
    assert_eq!(t[2], "@P0 BRA 0x70");
    assert_eq!(t[5], "@P1 BRA 0x10");
    translates(&p);
}

#[test]
fn unreached_words_become_nops() {
    let p = fragment(&[to(Op::Bra, 2, &[T]), mov(0, 1), i(Op::Exit, &[T])]);
    let t = lowered(&p);
    assert_eq!(t[..3], ["BRA 0x20", "NOP", "EXIT"]);
    translates(&p);
}

#[test]
fn an_unguarded_kil_ends_the_invocation_after_it() {
    let p = fragment(&[
        to(Op::Bra, 3, &[T, P0]),
        i(Op::Kil, &[T]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    let f = flow(&p.code).expect("resolves");
    assert!(f.kil_exits.contains(&2));
    let t = lowered(&p);
    assert_eq!(t[1..3], ["KILL", "EXIT"]);
    translates(&p);
    let reached = fragment(&[
        to(Op::Bra, 2, &[T, P0]),
        i(Op::Kil, &[T]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    assert!(flow(&reached.code).expect("resolves").kil_exits.is_empty());
    assert_eq!(lowered(&reached)[2], "MOV R0, 0x1");
    translates(&reached);
}

#[test]
fn unresolved_control_stops_with_its_reason() {
    let two = fragment(&[
        to(Op::Bra, 3, &[T, P0]),
        to(Op::Ssy, 5, &[]),
        to(Op::Bra, 4, &[T]),
        to(Op::Ssy, 6, &[]),
        i(Op::Sync, &[T]),
        i(Op::Exit, &[T]),
        i(Op::Exit, &[T]),
    ]);
    // Two pushes at one depth reach the pop: it jumps through the selector, which is no stop.
    assert!(reasons(&two).is_empty(), "{:?}", reasons(&two));
    // A guarded pop of two pushes cannot take the selector jump.
    let guarded = fragment(&[
        to(Op::Bra, 3, &[T, P0]),
        to(Op::Ssy, 5, &[]),
        to(Op::Bra, 4, &[T]),
        to(Op::Ssy, 6, &[]),
        i(Op::Sync, &[T, P0]),
        i(Op::Exit, &[T]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(
        reasons(&guarded),
        ["guarded pop that more than one push reaches (its selector jump takes no guard)"]
    );
    let depths = fragment(&[
        to(Op::Bra, 2, &[T, P0]),
        to(Op::Ssy, 5, &[]),
        to(Op::Ssy, 5, &[]),
        mov(0, 1),
        i(Op::Sync, &[T]),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(reasons(&depths), ["push at two control stack depths"]);
    let none = fragment(&[i(Op::Sync, &[T]), i(Op::Exit, &[T])]);
    assert_eq!(reasons(&none), ["pop with no push of its kind"]);
    // CSM_TR (25) tests a primitive's clip state, not the flags.
    let cc = fragment(&[to(Op::Bra, 2, &[("Ccc", 25)]), mov(0, 1), i(Op::Exit, &[T])]);
    assert_eq!(reasons(&cc), ["branch on a clip state test"]);
    let jmx = fragment(&[i(Op::Jmx, &[T]), i(Op::Exit, &[T])]);
    assert_eq!(reasons(&jmx), ["JMX needs a guest code base"]);
}

#[test]
fn a_float_program_translates_whole() {
    let f = |op: Op, src: Src, fields: &[(&'static str, u64)]| I {
        src,
        ..i(op, fields)
    };
    let p = fragment(&[
        mov(0, 0x3f00_0000),
        f(Op::Rro, Src::Reg, &[("Dest", 1), ("SrcB", 0)]),
        f(
            Op::Mufu,
            Src::None,
            &[("Dest", 1), ("SrcA", 1), ("MufuOp", 1)],
        ),
        f(
            Op::Fmul,
            Src::Reg,
            &[
                ("Dest", 2),
                ("SrcA", 1),
                ("SrcB", 0),
                ("Fmz", 1),
                ("Scale", 6),
            ],
        ),
        f(
            Op::Ffma,
            Src::Reg,
            &[
                ("Dest", 3),
                ("SrcA", 2),
                ("SrcB", 2),
                ("SrcC", 1),
                ("Sat", 1),
            ],
        ),
        f(
            Op::Fadd,
            Src::Reg,
            &[
                ("Dest", 0),
                ("SrcA", 3),
                ("SrcB", 1),
                ("NegB", 1),
                ("Ftz", 1),
            ],
        ),
        f(
            Op::Mufu,
            Src::None,
            &[("Dest", 1), ("SrcA", 0), ("MufuOp", 2), ("Sat", 1)],
        ),
        i(Op::Exit, &[T]),
    ]);
    let t = lowered(&p);
    assert_eq!(t[2], "MUFU.SIN R1, R1");
    assert_eq!(t[3], "FMUL.FTZ.M2 R2, R1, R0");
    assert_eq!(t[4], "FFMA.SAT R3, R2, R2, R1");
    assert_eq!(t[5], "FADD.FTZ R0, R3, -R1");
    let l = program(&p).expect("lowers");
    assert_eq!(
        l.code[1]
            .as_ref()
            .map(ToString::to_string)
            .unwrap_or_default(),
        "RRO.SINCOS R1, R0"
    );
    assert_eq!(
        l.code[6]
            .as_ref()
            .map(ToString::to_string)
            .unwrap_or_default(),
        "MUFU.EX2.SAT R1, R0"
    );
    translates(&p);
}

/// A constant bank window of zeros with `words` at byte offset 0x80.
fn bank(words: &[u32]) -> Vec<u8> {
    let mut b = vec![0u8; relift_gpu_sm53::lower::flow::BANK_WINDOW];
    for (k, w) in words.iter().enumerate() {
        b[0x80 + 4 * k..0x84 + 4 * k].copy_from_slice(&w.to_le_bytes());
    }
    b
}

/// The table form of a `BRX` on R0: clamp to 2, scale by 4, load c[1][R0 + 0x80], jump (base 0: the words are
/// absolute Maxwell addresses). Cases: instruction 6, the bundle start of instruction 6 is also its entry
/// (64), instruction 7 and instruction 9.
fn table_brx() -> Program {
    Program::parse(&table_bytes(to(Op::Ssy, 9, &[]))).unwrap()
}

fn table_bytes(first: I) -> Vec<u8> {
    let imm = |op: Op, f: &[(&'static str, u64)]| I {
        src: Src::Imm,
        ..i(op, f)
    };
    fragment_bytes(&[
        first,
        mov(0, 1),
        imm(
            Op::Imnmx,
            &[("Dest", 0), ("SrcA", 0), ("Imm20", 2), ("SrcPred", 7)],
        ),
        imm(Op::Shl, &[("Dest", 0), ("SrcA", 0), ("Imm20", 2)]),
        i(
            Op::Ldc,
            &[
                ("Dest", 0),
                ("SrcA", 0),
                ("CbufSlot", 1),
                ("CbufOffset", 0x80),
                ("LsSize", 4),
            ],
        ),
        i(
            Op::Brx,
            &[("SrcA", 0), T, ("Imm24", (-64i64 as u64) & 0xff_ffff)],
        ),
        mov(1, 5),
        i(Op::Exit, &[T]),
        mov(1, 7),
        i(Op::Exit, &[T]),
    ])
}

#[test]
fn a_brx_goes_exactly_to_the_entries_of_its_table_and_translates() {
    let p = table_brx();
    // Entries: 64 (the start of the bundle of instructions 6 to 8: it runs 6), 80 (instruction 7) and 104 (9).
    let b = bank(&[64, 80, 104]);
    let f = relift_gpu_sm53::lower::flow::flow_with(&p.code, Some(&b)).expect("resolves");
    assert_eq!(f.brx.get(&5), Some(&vec![6, 7, 9]));
    let l = relift_gpu_sm53::lower::program_with_bank(&p, Some(&b)).expect("lowers");
    assert_eq!(l.code[5].as_ref().unwrap().to_string(), "BRX.MAXWELL R0");
    assert_eq!(l.brx.get(&5), Some(&vec![6, 7, 9]));
    relift_gpu_nv::translate::translate(&l).expect("translates");
}

#[test]
fn a_brx_dispatches_without_its_bank_or_with_an_invalid_entry() {
    let p = table_brx();
    assert!(flow(&p.code).unwrap().dispatch);
    for words in [[64, 80, 0x9999], [64, 80, 91]] {
        let b = bank(&words);
        let f = relift_gpu_sm53::lower::flow::flow_with(&p.code, Some(&b)).unwrap();
        assert!(f.dispatch && f.brx.is_empty());
        assert!(f.reached.iter().all(|&v| v));
        let l = relift_gpu_sm53::lower::program_with_bank(&p, Some(&b)).unwrap();
        relift_gpu_nv::translate::translate(&l).unwrap();
    }
}

#[test]
fn a_brx_without_a_proven_table_does_not_guess_targets() {
    let p = fragment(&[
        to(Op::Ssy, 7, &[]),
        mov(0, 56),
        i(Op::Brx, &[("SrcA", 0), T, ("Imm24", 0)]),
        mov(1, 5),
        i(Op::Exit, &[T]),
        mov(1, 6),
        i(Op::Exit, &[T]),
        i(Op::Exit, &[T]),
    ]);
    // base = offset(2) + 8 = 32: words 8 and 24 reach instructions 3 and 5; 1 and the float are no target.
    let b = bank(&[8, 24, 1, 0x3f80_0000]);
    let f = relift_gpu_sm53::lower::flow::flow_with(&p.code, Some(&b)).unwrap();
    assert!(f.dispatch && f.brx.is_empty());
}

#[test]
fn a_brx_accepts_zero_displacement_and_dispatches_bypassed_producers() {
    use relift_gpu_sm53::lower::flow::flow_with;
    let mut p = table_brx();
    let at = offset(5) as usize;
    p.code[at..at + 8].copy_from_slice(&word(5, &i(Op::Brx, &[("SrcA", 0), T])).to_le_bytes());
    let b = bank(&[0, 16, 40]);
    assert_eq!(flow_with(&p.code, Some(&b)).unwrap().brx[&5], [6, 7, 9]);
    let at = offset(1) as usize;
    p.code[at..at + 8].copy_from_slice(&word(1, &to(Op::Bra, 3, &[T, P0])).to_le_bytes());
    assert!(flow_with(&p.code, Some(&b)).unwrap().dispatch);
    let mut p = table_brx();
    let at = offset(4) as usize;
    p.code[at + 2] &= !7;
    assert!(
        flow_with(&p.code, Some(&bank(&[64, 80, 104])))
            .unwrap()
            .dispatch
    );
}

/// The table form with the clamp read from another register and moves of other registers between its steps
/// (one after the load writes the index register): instructions 2 (`IMNMX R0, R7, 2`), 4, 5 and the `BRX` at 7
/// through R5, base 0. Cases: instructions 8, 10 and 11. Moves and other one-register arithmetic may stand between
/// the steps, and none may write the register the next step reads.
fn spread_table(mid: I) -> Vec<u8> {
    let imm = |op: Op, f: &[(&'static str, u64)]| I {
        src: Src::Imm,
        ..i(op, f)
    };
    fragment_bytes(&[
        to(Op::Ssy, 11, &[]),
        mov(7, 1),
        imm(
            Op::Imnmx,
            &[("Dest", 0), ("SrcA", 7), ("Imm20", 2), ("SrcPred", 7)],
        ),
        mid,
        imm(Op::Shl, &[("Dest", 0), ("SrcA", 0), ("Imm20", 2)]),
        i(
            Op::Ldc,
            &[
                ("Dest", 5),
                ("SrcA", 0),
                ("CbufSlot", 1),
                ("CbufOffset", 0x80),
                ("LsSize", 4),
            ],
        ),
        mov(0, 4),
        i(
            Op::Brx,
            &[("SrcA", 5), T, ("Imm24", (-88i64 as u64) & 0xff_ffff)],
        ),
        mov(1, 5),
        i(Op::Exit, &[T]),
        mov(1, 7),
        i(Op::Exit, &[T]),
    ])
}

#[test]
fn a_brx_table_with_moves_between_its_steps_resolves() {
    use relift_gpu_sm53::lower::flow::flow_with;
    let b = bank(&[88, 112, 120]);
    let p = Program::parse(&spread_table(mov(9, 3))).unwrap();
    let f = flow_with(&p.code, Some(&b)).expect("resolves");
    assert!(!f.dispatch);
    assert_eq!(f.brx.get(&7), Some(&vec![8, 10, 11]));
    let l = relift_gpu_sm53::lower::program_with_bank(&p, Some(&b)).expect("lowers");
    relift_gpu_nv::translate::translate(&l).expect("translates");
    let p = Program::parse(&spread_table(mov(5, 3))).unwrap();
    assert_eq!(flow_with(&p.code, Some(&b)).unwrap().brx[&7], [8, 10, 11]);
    let p = Program::parse(&spread_table(mov(0, 3))).unwrap();
    assert!(flow_with(&p.code, Some(&b)).unwrap().dispatch);
    let mut p = Program::parse(&spread_table(mov(9, 3))).unwrap();
    let at = offset(1) as usize;
    p.code[at..at + 8].copy_from_slice(&word(1, &to(Op::Bra, 3, &[T, P0])).to_le_bytes());
    assert!(
        flow_with(&p.code, Some(&b)).unwrap().dispatch,
        "a jump into the steps"
    );
}

fn fmul(d: u64, guard: Option<u64>) -> I {
    let mut f = vec![("Dest", d), ("SrcA", 1), ("SrcB", 2)];
    f.extend(guard.map(|p| ("Pred", p)));
    I {
        src: Src::Reg,
        ..i(Op::Fmul, &f)
    }
}

/// `spread_table` with `x` in place of the move after the load (instruction 6, between the `LDC` into R5 and the
/// `BRX`).
fn after_load(x: &I) -> Program {
    let mut p = Program::parse(&spread_table(mov(9, 3))).unwrap();
    let at = offset(6) as usize;
    p.code[at..at + 8].copy_from_slice(&word(6, x).to_le_bytes());
    p
}

#[test]
fn a_brx_table_with_unrelated_arithmetic_between_its_steps_resolves() {
    use relift_gpu_sm53::lower::flow::flow_with;
    let b = bank(&[88, 112, 120]);
    let resolved = |p: &Program| {
        let f = flow_with(&p.code, Some(&b)).expect("resolves");
        assert!(!f.dispatch);
        assert_eq!(f.brx.get(&7), Some(&vec![8, 10, 11]));
        let l = relift_gpu_sm53::lower::program_with_bank(p, Some(&b)).expect("lowers");
        relift_gpu_nv::translate::translate(&l).expect("translates");
    };
    for mid in [fmul(9, None), fmul(3, Some(0)), i(Op::Nop, &[])] {
        resolved(&Program::parse(&spread_table(mid)).unwrap());
    }
    resolved(&after_load(&fmul(43, None)));
    resolved(&after_load(&fmul(4, Some(0))));
    let dispatches = |p: &Program| flow_with(&p.code, Some(&b)).unwrap().dispatch;
    assert!(dispatches(
        &Program::parse(&spread_table(fmul(0, None))).unwrap()
    ));
    assert!(dispatches(
        &Program::parse(&spread_table(fmul(0, Some(0)))).unwrap()
    ));
    assert!(dispatches(&after_load(&fmul(5, None))));
    assert!(dispatches(&after_load(&fmul(5, Some(0)))));
    let wide = i(
        Op::Ldc,
        &[
            ("Dest", 4),
            ("SrcA", 255),
            ("CbufSlot", 1),
            ("CbufOffset", 0x40),
            ("LsSize", 5),
        ],
    );
    assert!(
        dispatches(&after_load(&wide)),
        "a load whose pair reaches R5"
    );
}

#[test]
fn a_carved_program_carries_its_bank_in_its_key_bytes() {
    use relift_gpu_sm53::lower::{BANK_TAG, split_bank, with_bank};
    let code = vec![1u8, 2, 3];
    let w = bank(&[1, 2]);
    let all = with_bank(&code, &w);
    assert_eq!(&all[all.len() - 8..], BANK_TAG);
    assert_eq!(split_bank(&all), (&code[..], Some(&w[..])));
    assert_eq!(split_bank(&code), (&code[..], None));
}

#[test]
fn a_guarded_brx_dispatches() {
    let p = fragment(&[
        mov(0, 0),
        i(Op::Brx, &[("SrcA", 0), T, P0]),
        i(Op::Exit, &[T]),
    ]);
    assert!(flow(&p.code).unwrap().dispatch);
    translates(&p);
}

#[test]
fn the_translators_maxwell_addresses_are_the_passes_offsets() {
    for k in 0..60 {
        assert_eq!(
            relift_gpu_nv::translate::pseudo::maxwell_address(k),
            offset(k)
        );
    }
}

#[test]
fn a_neu_branch_after_an_iset_that_wrote_the_code_tests_its_result() {
    let iset = |cc: u64| I {
        src: Src::Reg,
        ..i(
            Op::Iset,
            &[
                ("Dest", 1),
                ("SrcA", 0),
                ("SrcB", 2),
                ("IComp", 2),
                ("Bop", 0),
                ("SrcPred", 7),
                ("WriteCC", cc),
            ],
        )
    };
    let p = fragment(&[
        iset(1),
        to(Op::Bra, 3, &[("Ccc", 13)]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    // NEU (13) is a test of two flags: the ISET writes the zero and sign flags and computes the test's predicate
    // again (mask bit 13), and the branch reads it (P16 + 13).
    let t = lowered(&p);
    assert_eq!(t[0], "ISET.EQ.U32.AND.CCZ R1, R0, R2, PT, 0x2000");
    assert_eq!(t[1], "BRA P29, 0x30");
    translates(&p);
    // A carry write in a program that reads the zero or sign flag: the pseudo-instruction IADD3.CCF writes every
    // flag and computes the test's predicate again.
    let adds = || I {
        src: Src::Reg,
        ..i(
            Op::Iadd,
            &[("Dest", 1), ("SrcA", 0), ("SrcB", 2), ("WriteCC", 1)],
        )
    };
    let q = fragment(&[
        adds(),
        to(Op::Bra, 3, &[("Ccc", 13)]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    assert!(reasons(&q).is_empty());
    assert_eq!(lowered(&q)[0], "IADD3.CCF R1, R0, R2, 0x2000");
    translates(&q);
    // The carry alone: HS (22) reads the carry predicate itself.
    let hs = fragment(&[
        adds(),
        to(Op::Bra, 3, &[("Ccc", 22)]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    assert_eq!(lowered(&hs)[1], "BRA P10, 0x30");
    translates(&hs);
    // A guarded EXIT on a test: a branch on the test, under the guard, to an EXIT past the code.
    let ex = fragment(&[
        iset(1),
        i(Op::Exit, &[("Ccc", 13), ("Pred", 0)]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    let t = lowered(&ex);
    assert_eq!(t[1], "@P0 BRA P29, 0x60");
    assert_eq!(t[6], "EXIT");
    translates(&ex);
}

#[test]
fn an_fsetp_between_the_iset_and_the_branch_is_not_a_condition_code_writer() {
    // FSETP's bit 47 is .FTZ, which the form table names WriteCC: set here, it must not hide the ISET before it.
    let iset = I {
        src: Src::Reg,
        ..i(
            Op::Iset,
            &[
                ("Dest", 1),
                ("SrcA", 0),
                ("SrcB", 2),
                ("IComp", 2),
                ("Bop", 0),
                ("SrcPred", 7),
                ("WriteCC", 1),
            ],
        )
    };
    let fsetp = I {
        src: Src::Reg,
        ..i(
            Op::Fsetp,
            &[
                ("DestPred", 0),
                ("DestPredInv", 7),
                ("SrcA", 0),
                ("SrcB", 2),
                ("Bop", 0),
                ("SrcPred", 7),
                ("Ftz", 1),
            ],
        )
    };
    let p = fragment(&[
        iset,
        fsetp,
        to(Op::Bra, 4, &[("Ccc", 13)]),
        mov(0, 1),
        i(Op::Exit, &[T]),
    ]);
    assert!(stops(&p).is_empty(), "{:?}", reasons(&p));
}

#[test]
fn a_brx_table_that_reaches_past_the_bank_window_dispatches() {
    // The table at 0x1f8 with bound 2 ends past the 0x200-byte window.
    let big = fragment(&[
        to(Op::Ssy, 9, &[]),
        mov(0, 1),
        I {
            src: Src::Imm,
            ..i(
                Op::Imnmx,
                &[("Dest", 0), ("SrcA", 0), ("Imm20", 2), ("SrcPred", 7)],
            )
        },
        I {
            src: Src::Imm,
            ..i(Op::Shl, &[("Dest", 0), ("SrcA", 0), ("Imm20", 2)])
        },
        i(
            Op::Ldc,
            &[
                ("Dest", 0),
                ("SrcA", 0),
                ("CbufSlot", 1),
                ("CbufOffset", 0x1f8),
                ("LsSize", 4),
            ],
        ),
        i(
            Op::Brx,
            &[("SrcA", 0), T, ("Imm24", (-64i64 as u64) & 0xff_ffff)],
        ),
        mov(1, 5),
        i(Op::Exit, &[T]),
        mov(1, 7),
        i(Op::Exit, &[T]),
    ]);
    let b = bank(&[64, 80, 104]);
    assert!(
        relift_gpu_sm53::lower::flow::flow_with(&big.code, Some(&b))
            .unwrap()
            .dispatch
    );
}

/// A shared tail reached under two different SSY pushes at one depth: the `SYNC` at 9 goes to 12 when the SSY
/// at 2 is on top and to 14 when the SSY at 4 is.
fn shared_tail() -> Program {
    fragment(&[
        to(Op::Bra, 4, &[T, P0]), // 0
        to(Op::Ssy, 12, &[]),     // 1: push A, target 12
        mov(1, 1),                // 2
        to(Op::Bra, 7, &[T]),     // 3: the first path goes to the tail
        to(Op::Ssy, 14, &[]),     // 4: push B, target 14
        mov(1, 3),                // 5
        to(Op::Bra, 7, &[T]),     // 6
        mov(1, 4),                // 7 (the tail)
        mov(1, 5),                // 8
        i(Op::Sync, &[T]),        // 9
        mov(2, 1),                // 10 (dead)
        i(Op::Exit, &[T]),        // 11
        mov(2, 5),                // 12: A's target
        i(Op::Exit, &[T]),        // 13
        mov(2, 6),                // 14: B's target
        i(Op::Exit, &[T]),        // 15
    ])
}

#[test]
fn a_shared_tail_reached_under_two_pushes_jumps_through_the_selector() {
    let p = shared_tail();
    let f = relift_gpu_sm53::lower::flow::flow(&p.code).expect("resolves");
    let (depth, targets) = &f.selected[&9];
    assert_eq!(*depth, 0);
    assert_eq!(targets, &vec![12, 14]);
    assert!(f.selecting.contains(&1) && f.selecting.contains(&4));
    let t = lowered(&p);
    // The pushes write the selector with their target's Maxwell address, the pop jumps through it.
    assert!(t[1].starts_with("BSSY.SEL B0, R"), "{}", t[1]);
    assert!(t[1].contains(&format!("0x{:x}", offset(12))), "{}", t[1]);
    assert!(t[4].contains(&format!("0x{:x}", offset(14))), "{}", t[4]);
    assert!(t[9].starts_with("BRX.MAXWELL R"), "{}", t[9]);
    translates(&p);
    let l = program(&p).expect("lowers");
    assert_eq!(l.brx.get(&9), Some(&vec![12, 14]));
}

#[test]
fn a_nested_ssy_inside_the_shared_tail_keeps_its_own_depth() {
    // The tail pushes another SSY (depth 1) with its own pop, then pops the outer entry (A or B).
    let p = fragment(&[
        to(Op::Bra, 4, &[T, P0]), // 0
        to(Op::Ssy, 12, &[]),     // 1: A (depth 0)
        mov(1, 1),                // 2
        to(Op::Bra, 6, &[T]),     // 3
        to(Op::Ssy, 14, &[]),     // 4: B (depth 0)
        mov(1, 3),                // 5
        to(Op::Ssy, 9, &[]),      // 6: the tail: C (depth 1)
        mov(1, 4),                // 7
        i(Op::Sync, &[T]),        // 8: pops C -> 9
        i(Op::Sync, &[T]),        // 9: pops A or B
        mov(2, 1),                // 10 (dead)
        i(Op::Exit, &[T]),        // 11
        mov(2, 5),                // 12
        i(Op::Exit, &[T]),        // 13
        mov(2, 6),                // 14
        i(Op::Exit, &[T]),        // 15
    ]);
    let f = relift_gpu_sm53::lower::flow::flow(&p.code).expect("resolves");
    assert_eq!(f.selected[&9], (0, vec![12, 14]));
    assert!(!f.selected.contains_key(&8));
    let t = lowered(&p);
    assert!(t[8].starts_with("BRA"), "{}", t[8]);
    assert!(t[9].starts_with("BRX.MAXWELL R"), "{}", t[9]);
    translates(&p);
}

#[test]
fn bfe_bfi_and_psetp_translate() {
    let imm = |op: Op, f: &[(&'static str, u64)]| I {
        src: Src::Imm,
        ..i(op, f)
    };
    let p = fragment(&[
        mov(2, 0xf0f0_1234),
        imm(
            Op::Bfe,
            &[("Dest", 1), ("SrcA", 2), ("Imm20", 0x808), ("Signed", 1)],
        ),
        imm(
            Op::Bfe,
            &[("Dest", 3), ("SrcA", 2), ("Imm20", 0x1004), ("Brev", 1)],
        ),
        I {
            src: Src::Imm,
            ..i(
                Op::Bfi,
                &[("Dest", 4), ("SrcA", 2), ("Imm20", 0x0c04), ("SrcC", 1)],
            )
        },
        i(
            Op::Psetp,
            &[
                ("DestPred", 1),
                ("DestPredInv", 2),
                ("Src2Pred", 3),
                ("Src1Pred", 4),
                ("SrcPred", 7),
                ("BoolOpAB", 1),
            ],
        ),
        i(Op::Exit, &[T]),
    ]);
    assert!(stops(&p).is_empty(), "{:?}", reasons(&p));
    translates(&p);
}

#[test]
fn a_pop_reached_at_two_stack_depths_shares_one_selector_register() {
    // Path 1 pushes A (depth 0); path 2 pushes X then B (depth 1); both reach the SYNC at 9, which pops A or B.
    let p = fragment(&[
        to(Op::Bra, 4, &[T, P0]), // 0
        to(Op::Ssy, 12, &[]),     // 1: A at depth 0
        mov(1, 1),                // 2
        to(Op::Bra, 8, &[T]),     // 3
        to(Op::Ssy, 16, &[]),     // 4: X at depth 0
        to(Op::Ssy, 14, &[]),     // 5: B at depth 1
        mov(1, 3),                // 6
        to(Op::Bra, 8, &[T]),     // 7
        mov(1, 4),                // 8 (the tail)
        i(Op::Sync, &[T]),        // 9
        mov(2, 1),                // 10 (dead)
        i(Op::Exit, &[T]),        // 11
        mov(2, 5),                // 12: A
        i(Op::Exit, &[T]),        // 13
        mov(2, 6),                // 14: B
        i(Op::Sync, &[T]),        // 15: pops X
        mov(2, 7),                // 16: X
        i(Op::Exit, &[T]),        // 17
    ]);
    let f = relift_gpu_sm53::lower::flow::flow(&p.code).expect("resolves");
    assert_eq!(f.selected[&9].1, vec![12, 14]);
    assert!(f.selecting.contains(&1) && f.selecting.contains(&5));
    assert_eq!(f.push_slot[&1], f.push_slot[&5]);
    translates(&p);
}

/// A shared tail inside a loop, reached under two pushes: the loop's header is entered from outside, and the tail
/// is entered from outside too (push A, target 15 outside the loop) and from inside (push B, target 12 inside).
/// Through one selector the tail's pop gives the outside path an edge into the loop's middle, which makes the
/// loop irreducible; the translator splits the tail by the pushes' constants.
fn tail_in_loop() -> Program {
    fragment(&[
        to(Op::Bra, 4, &[T, P0]), // 0
        mov(1, 1),                // 1
        to(Op::Bra, 7, &[T]),     // 2: to the loop header
        i(Op::Exit, &[T]),        // 3 (dead)
        to(Op::Ssy, 15, &[]),     // 4: push A
        to(Op::Bra, 9, &[T]),     // 5: to the tail
        i(Op::Exit, &[T]),        // 6 (dead)
        mov(3, 1),                // 7: the loop header
        to(Op::Ssy, 12, &[]),     // 8: push B
        mov(1, 5),                // 9: the tail
        i(Op::Sync, &[T]),        // 10
        i(Op::Exit, &[T]),        // 11 (dead)
        mov(2, 6),                // 12: B's target, in the loop
        to(Op::Bra, 7, &[T, P0]), // 13: the back edge
        i(Op::Exit, &[T]),        // 14
        mov(2, 5),                // 15: A's target, outside the loop
        to(Op::Bra, 7, &[T]),     // 16: into the loop's header
    ])
}

#[test]
fn a_shared_tail_in_a_loop_reached_under_two_pushes_translates() {
    let p = tail_in_loop();
    let f = relift_gpu_sm53::lower::flow::flow(&p.code).expect("resolves");
    assert_eq!(f.selected[&10].1, vec![12, 15]);
    translates(&p);
}
#[test]
fn carved_brx_reaches_bundles_after_the_jump_without_a_push() {
    use relift_gpu_sm53::lower::{carved_program, census, with_bank};
    let raw = table_bytes(mov(1, 0));
    let bytes = with_bank(&raw[0x30..], &bank(&[64, 80, 104]));
    for l in [carved_program(&bytes), census(&bytes).0] {
        assert_eq!(l.brx.get(&5), Some(&vec![6, 7, 9]));
        relift_gpu_nv::translate::translate(&l).expect("translates");
    }
}

#[test]
fn a_single_attribute_load_keeps_the_offset_register_after_it() {
    let ald = |size: u64| {
        i(
            Op::Ald,
            &[
                ("Dest", 7),
                ("SrcA", 255),
                ("SrcB", 255),
                ("Imm11", 0x80),
                ("AlSize", size),
            ],
        )
    };
    let tex = i(
        Op::Tex,
        &[
            ("Dest", 4),
            ("SrcA", 0),
            ("SrcB", 9),
            ("TidB", 0x10),
            ("Dim", 2),
            ("Aoffi", 1),
            ("WMask", 1),
            ("DestPred", 7),
        ],
    );
    let p = |size| {
        fragment(&[
            mov(9, 0xffff_ffff),
            mov(0, u64::from(0.25f32.to_bits())),
            mov(1, u64::from(0.75f32.to_bits())),
            ald(size),
            I {
                fields: tex.fields.clone(),
                ..i(Op::Tex, &[])
            },
            i(Op::Exit, &[T]),
        ])
    };
    translates(&p(0));
    translates(&p(1));
    let l = program(&p(2)).expect("lowers");
    let e = relift_gpu_nv::translate::translate(&l)
        .err()
        .expect("ALD.96 writes R9");
    assert!(format!("{e:?}").contains("TEX offsets not known"), "{e:?}");
}

fn spirv_ops(words: &[u32]) -> Vec<&[u32]> {
    let mut out = Vec::new();
    let mut k = 5;
    while k < words.len() {
        let n = ((words[k] >> 16) as usize).max(1);
        out.push(&words[k..k + n]);
        k += n;
    }
    out
}

#[test]
fn run_time_texture_offsets_sample_with_their_own_constant_offset() {
    let tex = |lod: u64| {
        i(
            Op::Tex,
            &[
                ("Dest", 4),
                ("SrcA", 0),
                ("SrcB", 9),
                ("TidB", 0x10),
                ("Dim", 2),
                ("Lod", lod),
                ("Aoffi", 1),
                ("WMask", 1),
                ("DestPred", 7),
            ],
        )
    };
    let p = |lod| {
        fragment(&[
            I {
                src: Src::CBuf,
                ..i(
                    Op::Mov,
                    &[
                        ("Dest", 9),
                        ("CbufSlot", 1),
                        ("CbufOffset", 0x10),
                        ("QuadMask", 0xf),
                    ],
                )
            },
            mov(0, u64::from(0.25f32.to_bits())),
            mov(1, u64::from(0.75f32.to_bits())),
            tex(lod),
            i(Op::Exit, &[T]),
        ])
    };
    let l = program(&p(0)).expect("lowers");
    let e = relift_gpu_nv::translate::translate(&l)
        .err()
        .expect("an implicit LOD cannot sample in a switch");
    assert!(format!("{e:?}").contains("implicit LOD"), "{e:?}");
    let l = program(&p(1)).expect("lowers");
    let s = relift_gpu_nv::translate::translate(&l).unwrap_or_else(|e| panic!("{e:?}"));
    let ops = spirv_ops(&s.spirv);
    let mut consts = std::collections::HashMap::new();
    let mut pairs = std::collections::HashMap::new();
    for o in &ops {
        match o[0] & 0xffff {
            43 => {
                consts.insert(o[2], o[3] as i32);
            }
            44 if o.len() == 5 => {
                pairs.insert(o[2], (o[3], o[4]));
            }
            _ => {}
        }
    }
    let offset_of = |id: u32| {
        let (x, y) = pairs[&id];
        (consts[&x], consts[&y])
    };
    let field = |v: u32, k: u32| (((v >> (4 * k)) & 15) as i32) << 28 >> 28;
    let mut switches = 0;
    for (n, o) in ops.iter().enumerate() {
        if o[0] & 0xffff != 251 {
            continue;
        }
        let mut targets = vec![(0u32, o[2])];
        targets.extend(o[3..].chunks(2).map(|c| (c[0], c[1])));
        if targets.len() != 256 {
            continue;
        }
        switches += 1;
        let mut seen = std::collections::BTreeSet::new();
        for (v, label) in targets {
            let at = ops[n..]
                .iter()
                .position(|x| x[0] & 0xffff == 248 && x[1] == label)
                .expect("the case block")
                + n;
            let sample = ops[at..]
                .iter()
                .find(|x| x[0] & 0xffff == 88)
                .expect("a sample in the case");
            let mask_at = 5;
            assert_eq!(sample[mask_at] & 8, 8, "ConstOffset");
            let off = sample[mask_at + 1 + usize::from(sample[mask_at] & 2 != 0)];
            assert_eq!(offset_of(off), (field(v, 0), field(v, 1)), "case {v:#x}");
            seen.insert(v);
        }
        assert_eq!(seen.len(), 256);
    }
    assert!(switches >= 1, "a switch over the 256 offsets");
}

#[test]
fn thread_kill_reads_whether_the_invocation_is_a_helper() {
    let s2r = |d: u64| i(Op::S2r, &[("Dest", d), ("SReg", 19)]);
    let p = fragment(&[s2r(0), i(Op::Exit, &[T])]);
    let l = program(&p).expect("lowers");
    let s = relift_gpu_nv::translate::translate(&l).unwrap_or_else(|e| panic!("{e:?}"));
    let ops = spirv_ops(&s.spirv);
    let helper = ops
        .iter()
        .find(|o| o[0] & 0xffff == 5381)
        .expect("OpIsHelperInvocationEXT");
    assert!(ops.iter().any(|o| o[0] & 0xffff == 17 && o[1] == 5379));
    let mut consts = std::collections::HashMap::new();
    for o in &ops {
        if o[0] & 0xffff == 43 {
            consts.insert(o[2], o[3]);
        }
    }
    let pick = ops
        .iter()
        .find(|o| o[0] & 0xffff == 169 && o[3] == helper[2])
        .expect("a select on it");
    assert_eq!((consts[&pick[4]], consts[&pick[5]]), (u32::MAX, 0));
}
