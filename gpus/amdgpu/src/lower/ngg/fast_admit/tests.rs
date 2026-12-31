use super::*;
use crate::cfg::Graph;
use crate::lower::{fast_graph::OrdinaryGraph, fast_ready, fast_wait};
use crate::{Decode, Isa};

mod oracle;

const END: u32 = 0xbf810000;
const FULL: u32 = 0xbefe04c1;
const LOAD: [u32; 2] = [0xe0301000, 0x80000208];
const WAIT: u32 = 0xbf8c3f70;
const CVT: u32 = 0x7e140f02;

fn graph(code: &[u32]) -> OrdinaryGraph<'_> {
    let graph = Graph::decode(Isa::Ps5, code).unwrap();
    OrdinaryGraph::compare(code, &graph).unwrap()
}

#[test]
fn accumulator_dependency() {
    let [load, data] = LOAD;
    for op in [0xd51f8002, 0xd51f8102] {
        let src = 259 | (260 << 9);
        let i = decode(&[op, src]);
        let mut row = fast_aot::observe_form(&i).unwrap();
        validate(&i, &row).unwrap();
        assert!(row.read.remove(&Vector(2)));
        assert_eq!(validate(&i, &row), Err("operandMismatch"));
        let code = [FULL, op, src, END];
        let rows = fast_ready::analyze(&graph(&code), 16).unwrap();
        assert!(
            rows.iter()
                .any(|r| r.register == Vector(2)
                    && r.verdict == fast_ready::Verdict::Entry(u64::MAX))
        );
        assert_eq!(
            fast_wait::prove(&graph(&[load, data, op, src, END])),
            Err("vmRead")
        );
        fast_wait::prove(&graph(&[load, data, WAIT, op, src, END])).unwrap();
    }
}

#[test]
fn pending_conversion() {
    let [load, data] = LOAD;
    assert_eq!(
        fast_wait::prove(&graph(&[load, data, CVT, END])),
        Err("vmRead")
    );
    fast_wait::prove(&graph(&[load, data, WAIT, CVT, END])).unwrap();
}

fn decode(words: &[u32]) -> Inst {
    Isa::Ps5.decode(words).unwrap()
}

#[test]
fn named_forms_in_isolation_and_in_context() {
    let abc = 258 | (260 << 9) | (262 << 18);
    let sop = |op: u32| 0x800a0402 | (op << 23);
    let cases: &[(&str, &[u32])] = &[
        ("V_CVT_I32_F32", &[0x7e141102]),
        ("V_CVT_PKNORM_I16_F32", &[0xd768000a, 258 | (260 << 9)]),
        ("V_MED3_F32", &[0xd557000a, abc]),
        ("V_MED3_F32", &[0xd557800a, abc]),
        ("V_FMA_F32", &[0xd54b800a, abc]),
        ("V_MAD_F32", &[0xd541820a, abc | (3 << 27)]),
        ("V_MIN3_F32", &[0xd551800a, abc]),
        ("V_MAX3_F32", &[0xd554800a, abc]),
        ("V_MED3_F32", &[0xd557000a, abc | (1 << 29)]),
        ("V_CMPX_GT_I32", &[0x7c000902 | (148 << 17)]),
        ("V_CMP_LT_U32", &[0x7c000902 | (193 << 17)]),
        ("V_SQRT_F32", &[0x7e146702]),
        ("V_FRACT_F32", &[0x7e144102]),
        ("V_FRACT_F32", &[0xd5a0000a, 258]),
        ("V_FMA_F32", &[0xd54b000a, abc]),
        ("V_FMA_MIX_F32", &[0xcc20100a, abc | (2 << 27) | (1 << 29)]),
        ("V_COS_F32", &[0x7e146d02]),
        ("V_CVT_U32_F32", &[CVT]),
        ("V_RCP_F32", &[0x7e145502]),
        ("S_OR_B64", &[sop(17)]),
        ("S_ANDN2_B64", &[sop(21)]),
        ("S_CMP_LE_U32", &[0xbf0b0402]),
        ("V_RCP_IFLAG_F32", &[0x7e145702]),
        ("S_SUB_I32", &[sop(3)]),
        ("S_MUL_HI_U32", &[sop(53)]),
        ("V_OR3_B32", &[0xd772000a, abc]),
        ("V_MUL_HI_U32", &[0xd56a000a, 258 | (260 << 9)]),
        ("S_LSHL4_ADD_U32", &[sop(49)]),
        ("V_SUBREV_NC_U32", &[(39 << 25) | 0x140902]),
        ("V_ADD_LSHL_U32", &[0xd747000a, abc]),
        ("S_MAX_U32", &[sop(9)]),
        ("V_XOR3_B32", &[0xd578000a, abc]),
    ];
    for &(name, words) in cases {
        let i = decode(words);
        assert_eq!(i.name(), name);
        let mut cache = Cache::default();
        let form = cache.admit(&i).unwrap_or_else(|e| panic!("{name}: {e}"));
        assert!(form.row.read.contains(&if name.starts_with("V_") {
            Vector(2)
        } else {
            Scalar(2)
        }));
        if let Ok(bytes) = oracle::destination(&i) {
            assert_eq!(bytes, form.bytes, "{name}");
        }
        if let Some((reads, writes)) = oracle::waits(&i) {
            assert!(reads.iter().all(|r| form.row.read.contains(r)), "{name}");
            assert!(writes.iter().all(|r| form.row.write.contains(r)), "{name}");
        }
        for prefix in [&[][..], &[FULL, 0x7e040280, 0xbe820380][..]] {
            let code = [prefix, words, &[END]].concat();
            let g = graph(&code);
            fast_ready::analyze_detailed(&g, 16).unwrap_or_else(|e| panic!("{name}: {e}"));
            fast_wait::prove_detailed(&g).unwrap_or_else(|e| panic!("{name}: {e}"));
        }
    }
}

#[test]
fn cache_includes_literals_and_controls() {
    let mut cache = Cache::default();
    for literal in [1, 2, 1] {
        cache.admit(&decode(&[0xbe8a03ff, literal])).unwrap();
    }
    for bits in [0x00061402, 0x00061502, 0x00061402] {
        let form = cache.admit(&decode(&[0x7e1402f9, bits])).unwrap();
        assert_eq!(form.bytes, if bits == 0x00061402 { 3 } else { 12 });
    }
    assert_eq!(cache.0.len(), 4);
}

#[test]
fn lane_scope_and_explicit_guards() {
    for words in [
        &[0x7e1402fa, 0xff000102][..],
        &[0x7e148502],
        &[0xbe8a2e02],
        &[0xd761000a, 0x802],
        &[0xd760000a, 0x1502],
        &[0x7e140482],
        &[0xbefe2408],
        &[0x7e1402f9, 0x61c02],
        &[0xd58a080a, 258],
        &[0xbe8a047c],
    ] {
        let i = decode(words);
        assert!(Cache::default().admit(&i).is_err(), "{}", i.name());
    }
    for (words, lanes) in [(&[0xd760000a, 0x902][..], u64::MAX), (&[0x7e140502][..], 1)] {
        let code = [&[0xbefe0480][..], words, &[END]].concat();
        let rows = fast_ready::analyze(&graph(&code), 16).unwrap();
        assert!(
            rows.iter()
                .any(|r| r.register == Vector(2) && r.verdict == fast_ready::Verdict::Entry(lanes))
        );
    }
    for (bit, bytes) in [(0, 3), (0x4000, 12)] {
        let i = decode(&[0xd58a000a | bit, 258]);
        let mut cache = Cache::default();
        let form = cache.admit(&i).unwrap();
        assert_eq!(form.bytes, bytes);
        assert!(form.row.read.contains(&Vector(10)));
    }
}

#[test]
fn missing_implicit_words_are_fatal() {
    for (word, reg, write) in [
        (0xbe8a037c, Scalar(124), false),
        (0xbefc0302, Scalar(124), true),
        (0xbe8a0402, Scalar(3), false),
        (0xbe8a0402, Scalar(11), true),
        (FULL, Scalar(127), true),
        (0xbe902408, Scalar(126), false),
        (0xbe902408, Scalar(127), true),
        (0x7da80f02, Scalar(127), true),
        (0x7c000902 | (193 << 17), Scalar(107), true),
        (0x02140902, Scalar(107), false),
        (0xbf0b0402, Scc, true),
        (0xbe8a03fd, Scc, false),
        (0x7e140502, Scalar(127), false),
    ] {
        let i = decode(&[word]);
        let mut row = fast_aot::observe_form(&i).unwrap();
        assert!(validate(&i, &row).is_ok(), "{}", i.name());
        assert!(
            if write {
                row.write.remove(&reg)
            } else {
                row.read.remove(&reg)
            },
            "{}",
            i.name()
        );
        assert!(validate(&i, &row).is_err(), "{}", i.name());
    }
}

#[test]
fn vector_pairs_do_not_wrap() {
    let pair = |dst: u32, src: u32| decode(&[0xd6ff0000 | dst, 258 | (src << 9)]);
    let i = pair(10u32, 260u32);
    assert_eq!(i.name(), "V_LSHLREV_B64");
    let mut cache = Cache::default();
    let form = cache.admit(&i).unwrap();
    assert!(form.row.read.contains(&Vector(5)));
    assert!(form.row.write.contains(&Vector(11)));
    assert!(cache.admit(&pair(255, 260)).is_err());
    assert!(cache.admit(&pair(10, 511)).is_err());
}

#[test]
fn refusal_keeps_emitter_reason() {
    let code = [0x7e146602, END];
    let why = fast_aot::observe_form(&decode(&code)).unwrap_err();
    assert!(why.contains("wave math requires plain VOP1 VGPR"), "{why}");
    let g = graph(&code);
    assert_eq!(fast_ready::analyze_detailed(&g, 16).unwrap_err(), why);
    assert_eq!(fast_wait::prove_detailed(&g).unwrap_err(), why);
}

fn set(i: &mut Inst, name: &str, mut value: u32) {
    let Some(field) = i.encoding().fields.iter().find(|f| f.name == name) else {
        return;
    };
    for &(start, width) in field.spans {
        for bit in start..start + width {
            let slot = &mut i.raw[usize::from(bit / 32)];
            let shift = bit % 32;
            *slot = (*slot & !(1 << shift)) | ((value & 1) << shift);
            value >>= 1;
        }
    }
}

fn sample(index: u16) -> Inst {
    let mut i = Inst {
        isa: Isa::Ps5,
        index,
        raw: [0; crate::decode::MAX_WORDS],
    };
    let value = i.encoding().value;
    i.raw[0] = value as u32;
    i.raw[1] = (value >> 32) as u32;
    let op = i.op();
    set(&mut i, "OP", op.opcode.into());
    for operand in op.operands {
        let Some(field) = operand.field else { continue };
        let value = match field {
            "VDST" if operand.kind == Kind::Exec => 126,
            "VDST" => 10,
            "SDST" => 16,
            "SSRC0" | "VSRC0" => 2,
            "SSRC1" | "VSRC1" => 4,
            "SRC0" => 258,
            "SRC1" if operand.kind == Kind::SsrcLanesel => 4,
            "SRC1" => 260,
            "SRC2" if operand.format == "NUM_M64" => 6,
            "SRC2" => 262,
            _ => continue,
        };
        set(&mut i, field, value);
    }
    if i.encoding().name.contains("SDWA") {
        for field in ["DST_SEL", "SRC0_SEL", "SRC1_SEL"] {
            set(&mut i, field, 6);
        }
    }
    if let Some(condition) = op.when.first() {
        for &(field, values) in *condition {
            set(&mut i, field, values[0].into());
        }
    }
    i
}

#[test]
fn every_decodable_arithmetic_encoding() {
    let table = Isa::Ps5.table();
    let mut witnessed = std::collections::BTreeSet::new();
    for enc in table.encodings {
        let class = enc.name.trim_start_matches("ENC_");
        if !(class.starts_with("SOP") || class.starts_with("VOP")) {
            continue;
        }
        for &(_, index) in enc.ops {
            let i = sample(index);
            if !arithmetic(&i) {
                continue;
            }
            assert_eq!(Isa::Ps5.decode(&i.raw), Ok(i), "{} {}", enc.name, i.name());
            let mut cache = Cache::default();
            let admitted = cache.admit(&i);
            let Ok(row) = fast_aot::observe_form(&i) else {
                assert!(admitted.is_err());
                continue;
            };
            let Ok(bytes) = width(&i) else {
                assert!(admitted.is_err());
                continue;
            };
            if oracle::destination(&i).is_ok() && oracle::waits(&i).is_some() {
                assert!(admitted.is_ok(), "lost {} {}", enc.name, i.name());
            }
            let expected = operands(&i, bytes);
            let same = expected
                .as_ref()
                .is_ok_and(|r| r.read == row.read && r.write == row.write);
            assert_eq!(admitted.is_ok(), same, "{} {}", enc.name, i.name());
            if let Ok(form) = admitted {
                witnessed.insert(i.name());
                assert_eq!(form.row, row);
                if let Ok(old) = oracle::destination(&i) {
                    assert_eq!(bytes, old, "{} {}", enc.name, i.name());
                }
                for &(reg, write) in &row.events {
                    let mut short = row.clone();
                    if write {
                        short.write.remove(&reg);
                    } else {
                        short.read.remove(&reg);
                    }
                    assert!(validate(&i, &short).is_err(), "{} {reg:?}", i.name());
                }
            }
        }
    }
    for witness in [
        "V_CVT_I32_F32",
        "S_OR_B64",
        "V_XOR3_B32",
        "V_MOV_B32",
        "S_MOV_B32",
    ] {
        assert!(witnessed.contains(witness), "{witness}");
    }
}
