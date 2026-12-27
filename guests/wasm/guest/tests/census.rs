//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.
//!
//! The reference is the operator list of wasmparser (`for_each_operator!`)
//! restricted to the proposals of WebAssembly 2.0 plus threads, the feature
//! set `relift-wasm-formats` validates. Its binary encodings are read back
//! out of wasmparser's own decoder (the opcode table of
//! <https://webassembly.github.io/spec/core/binary/instructions.html> and the
//! SIMD and threads proposals it implements). Each operator is placed in a
//! one-instruction function that validates, and counted when
//! `relift_wasm::build` lifts and emits it without an unsupported operator.

use std::collections::BTreeMap;

use relift_wasm::build;
use relift_wasm_formats::FEATURES;
use wasmparser::{BinaryReader, OperatorsReader, Validator};

const PROPOSALS: &[&str] = &[
    "mvp",
    "sign_extension",
    "saturating_float_to_int",
    "bulk_memory",
    "reference_types",
    "simd",
    "threads",
];

/// Operators wasmparser can parse but no validator accepts (multi-result
/// `select` is invalid in every proposal).
const NOT_VALID: &[&str] = &["TypedSelectMulti"];

struct Reference {
    proposal: &'static str,
    name: &'static str,
    arity: Option<(usize, usize)>,
}

macro_rules! reference {
    ($( @$p:ident $op:ident $({ $($arg:ident: $argty:ty),* })? => $visit:ident ($($ann:tt)*) )*) => {
        fn reference() -> Vec<Reference> {
            vec![$(Reference {
                proposal: stringify!($p),
                name: stringify!($op),
                arity: arity(stringify!($($ann)*)),
            }),*]
        }
    };
}

wasmparser::for_each_operator!(reference);

fn arity(ann: &str) -> Option<(usize, usize)> {
    let t: Vec<&str> = ann.split_whitespace().collect();
    match t.as_slice() {
        ["arity", a, "->", b] | ["arity", "memarg", a, "->", b] => {
            Some((a.parse().ok()?, b.parse().ok()?))
        }
        _ => None,
    }
}

fn name_of(op: &wasmparser::Operator<'_>) -> String {
    let s = format!("{op:?}");
    s.split([' ', '{', '(']).next().unwrap_or("").to_string()
}

fn encodings() -> BTreeMap<String, Vec<Vec<u8>>> {
    let mut prefixes: Vec<Vec<u8>> = (0..=0xffu8).map(|b| vec![b]).collect();
    for (p, n) in [(0xfcu8, 0x20u32), (0xfd, 0x200), (0xfe, 0x80)] {
        for code in 0..n {
            let mut v = vec![p];
            let mut c = code;
            loop {
                let byte = (c & 0x7f) as u8;
                c >>= 7;
                if c == 0 {
                    v.push(byte);
                    break;
                }
                v.push(byte | 0x80);
            }
            prefixes.push(v);
        }
    }
    let variants: [&[u8]; 7] = [&[], &[1], &[2], &[3], &[4], &[0x70], &[1, 0x7f]];
    let mut out: BTreeMap<String, Vec<Vec<u8>>> = BTreeMap::new();
    for p in prefixes {
        if matches!(p.as_slice(), [0xfc] | [0xfd] | [0xfe]) {
            continue;
        }
        for var in variants {
            let mut buf = p.clone();
            buf.extend_from_slice(var);
            let fixed = buf.len();
            buf.resize(fixed + 24, 0);
            let mut r = OperatorsReader::new(BinaryReader::new(&buf, 0));
            let Ok(op) = r.read() else { continue };
            let used = r.original_position();
            let list = out.entry(name_of(&op)).or_default();
            let enc = buf[..used as usize].to_vec();
            if !list.contains(&enc) {
                list.push(enc);
            }
        }
    }
    out
}

fn leb(n: usize, out: &mut Vec<u8>) {
    out.push(n as u8);
}

fn module(body: &[u8]) -> Vec<u8> {
    let mut code = vec![
        7u8, 1, 0x7f, 1, 0x7e, 1, 0x7d, 1, 0x7c, 1, 0x7b, 1, 0x70, 1, 0x6f,
    ];
    code.extend_from_slice(body);
    code.push(0x0b);
    let mut func = Vec::new();
    leb(code.len(), &mut func);
    func.extend(code);
    let mut sec10 = vec![1u8];
    sec10.extend(func);
    let mut m = b"\0asm\x01\0\0\0".to_vec();
    m.extend_from_slice(&[1, 4, 1, 0x60, 0, 0]);
    m.extend_from_slice(&[3, 2, 1, 0]);
    m.extend_from_slice(&[4, 4, 1, 0x70, 0, 1]);
    m.extend_from_slice(&[5, 4, 1, 0x03, 1, 1]);
    m.extend_from_slice(&[6, 6, 1, 0x7f, 1, 0x41, 0, 0x0b]);
    m.extend_from_slice(&[9, 5, 1, 1, 0, 1, 0]);
    m.extend_from_slice(&[12, 1, 1]);
    m.push(10);
    leb(sec10.len(), &mut m);
    m.extend(sec10);
    m.extend_from_slice(&[11, 4, 1, 1, 1, 0]);
    m
}

fn valid(m: &[u8]) -> bool {
    Validator::new_with_features(FEATURES)
        .validate_all(m)
        .is_ok()
}

const OPERANDS: usize = 7;

fn control(name: &str) -> Option<Vec<u8>> {
    Some(match name {
        "End" => vec![],
        "Block" => vec![0x02, 0x40, 0x0b],
        "Loop" => vec![0x03, 0x40, 0x0b],
        "If" => vec![0x41, 0, 0x04, 0x40, 0x0b],
        "Else" => vec![0x41, 0, 0x04, 0x40, 0x05, 0x0b],
        "Br" => vec![0x02, 0x40, 0x0c, 0, 0x0b],
        "BrIf" => vec![0x02, 0x40, 0x41, 0, 0x0d, 0, 0x0b],
        "BrTable" => vec![0x02, 0x40, 0x41, 0, 0x0e, 0, 0, 0x0b],
        "Return" => vec![0x0f],
        "Call" => vec![0x10, 0],
        "CallIndirect" => vec![0x41, 0, 0x11, 0, 0],
        _ => return None,
    })
}

fn bodies(r: &Reference, encs: &[Vec<u8>]) -> Option<Vec<u8>> {
    if let Some(b) = control(r.name) {
        return Some(b);
    }
    let (pops, pushes) = r.arity?;
    let mut combo = vec![0usize; pops];
    loop {
        for enc in encs {
            let mut body = Vec::new();
            for &k in &combo {
                body.extend_from_slice(&[0x20, k as u8]);
            }
            body.extend_from_slice(enc);
            body.extend(std::iter::repeat_n(0x1au8, pushes));
            if valid(&module(&body)) {
                return Some(body);
            }
        }
        let mut i = 0;
        loop {
            if i == combo.len() {
                return None;
            }
            combo[i] += 1;
            if combo[i] < OPERANDS {
                break;
            }
            combo[i] = 0;
            i += 1;
        }
    }
}

#[test]
fn atomic_fence_is_a_sequentially_consistent_barrier() {
    let bytes = module(&[0xfe, 0x03, 0x00]);
    let m = relift_wasm_formats::parse(&bytes).expect("valid atomic.fence");
    let (_, funcs) = relift_wasm::lift::lift_module(&m, &bytes).expect("module lifts");
    let pc = m.funcs[0].body.ops.start as u64;
    let block = funcs[0].blocks[&pc].as_ref().expect("fence lifts");
    assert_eq!(block.insts.len(), 1);
    assert!(matches!(
        block.insts[0].op,
        relift_ir::Op::Fence(relift_ir::Order::SeqCst)
    ));
}

#[test]
fn vector_conversions_do_not_fall_through_to_scalar_lowering() {
    let encs = encodings();
    for r in reference().iter().filter(|r| {
        r.proposal == "simd" && (r.name.contains("Convert") || r.name.contains("TruncSat"))
    }) {
        let body = bodies(r, &encs[r.name]).expect("valid vector conversion");
        let Err(message) = build(&module(&body), "census") else {
            panic!("{} must not lift as a scalar conversion", r.name);
        };
        assert!(message.contains(r.name), "{message}");
    }
}

#[test]
fn the_census_is_current() {
    let encs = encodings();
    let mut total = 0;
    let mut lifted = 0;
    let mut unvalidated = Vec::new();
    let mut unsupported = Vec::new();
    for r in reference()
        .iter()
        .filter(|r| PROPOSALS.contains(&r.proposal) && !NOT_VALID.contains(&r.name))
    {
        total += 1;
        let Some(body) = encs
            .get(r.name)
            .map_or_else(|| control(r.name), |e| bodies(r, e))
        else {
            unvalidated.push(r.name);
            continue;
        };
        match build(&module(&body), "census") {
            Ok(b) if b.failed.is_empty() && b.undefined == 0 => lifted += 1,
            Ok(b) => unsupported.push(format!("{}: {:?}", r.name, b.failed)),
            Err(e) => unsupported.push(format!("{}: {e}", r.name)),
        }
    }
    if std::env::var_os("RELIFT_CENSUS_VERBOSE").is_some() {
        eprintln!("not validated: {unvalidated:?}");
        eprintln!("not lifted ({}): {unsupported:#?}", unsupported.len());
    }
    assert!(unvalidated.is_empty(), "no valid body for {unvalidated:?}");
    check(
        vec![("wasm".to_string(), lifted, total)],
        "WebAssembly 2.0 and threads operators of wasmparser, and how many lift",
    );
}

fn check(rows: Vec<(String, usize, usize)>, title: &str) {
    let mut out = format!("# title: {title}\n# profile\tlifting\tdefined\n");
    for (name, have, total) in rows {
        out.push_str(&format!("{name}\t{have}\t{total}\n"));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
