//! The census over a synthetic SM53 corpus: every word of every class a
//! fix made translatable is carved into a program of its stage, and each
//! program must translate through the lowering and the translator as
//! `relift shaders` does. A word whose lowering or translation stops again
//! fails the test with the class and the reason.

use std::path::{Path, PathBuf};

use relift_gpu_sm53::field::Kind;
use relift_gpu_sm53::form::ENCODINGS;
use relift_gpu_sm53::{Op, Src};
use relift_gpu_table::{ARCH_FILE, Arch, One, Programs, Translator, hex, sha256};

#[path = "census/attr.rs"]
mod attr;
#[path = "census/cache.rs"]
mod cache;
#[path = "census/carry.rs"]
mod carry;
#[path = "census/compare.rs"]
mod compare;
#[path = "census/half.rs"]
mod half;
#[path = "census/interlock.rs"]
mod interlock;
#[path = "census/sreg.rs"]
mod sreg;
#[path = "census/tex.rs"]
mod tex;
#[path = "census/video.rs"]
mod video;

/// The stage a corpus program is carved for (its program header).
#[derive(Clone, Copy, Debug)]
pub enum Stage {
    Fragment,
    Vertex,
    Compute,
}

/// One corpus program: a name, its stage and its instructions (an `EXIT`
/// follows them).
pub struct Case {
    pub name: String,
    pub stage: Stage,
    pub code: Vec<u64>,
}

/// A Maxwell word of the encoding `op`/`src` with `fields` set by
/// Ryujinx's field names and the guard predicate PT.
pub fn maxwell(op: Op, src: Src, fields: &[(&str, u64)]) -> u64 {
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
    w
}

const EXIT: u64 = 0xe300_0000_0007_000f;

fn carve(case: &Case) -> Vec<u8> {
    let sph: u32 = match case.stage {
        Stage::Fragment => 2 | 3 << 5 | 5 << 10,
        Stage::Vertex => 2 | 3 << 5 | 1 << 10,
        Stage::Compute => 0,
    };
    let mut b = Vec::new();
    if !matches!(case.stage, Stage::Compute) {
        b.extend(sph.to_le_bytes());
        b.resize(0x50, 0);
    }
    let mut words = case.code.clone();
    words.push(EXIT);
    while !words.len().is_multiple_of(3) {
        words.push(EXIT);
    }
    for bundle in words.chunks(3) {
        b.extend(0u64.to_le_bytes());
        for w in bundle {
            b.extend(w.to_le_bytes());
        }
    }
    b
}

fn scratch() -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("census-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(d.join("programs")).expect("scratch");
    d
}

const DEVICE: &str = r#"{"capabilities": {"device": {"extensions": {}, "features": {"shaderStorageImageReadWithoutFormat": true, "shaderStorageImageWriteWithoutFormat": true, "shaderInt64": true, "shaderFloat64": true, "shaderInt16": true}, "properties": {}}}}"#;

#[test]
fn every_corpus_word_translates() {
    let cases: Vec<Case> = [
        cache::cases(),
        tex::cases(),
        half::cases(),
        attr::cases(),
        sreg::cases(),
        video::cases(),
        compare::cases(),
        carry::cases(),
        interlock::cases(),
    ]
    .into_iter()
    .flatten()
    .collect();
    assert!(!cases.is_empty());
    let d = scratch();
    relift_cache::write_if_changed(&d.join(ARCH_FILE), Arch::Sm53.name().as_bytes()).unwrap();
    let mut names = Vec::new();
    for c in &cases {
        let code = carve(c);
        let key = sha256(&code);
        relift_cache::write_if_changed(
            &d.join("programs").join(format!("{}.bin", hex(&key))),
            &code,
        )
        .unwrap();
        names.push((key, code, c.name.clone()));
    }
    let programs = Programs::dir(&d).unwrap();
    let t = Translator::new(&programs, DEVICE.as_bytes()).unwrap();
    let refused: Vec<String> = names
        .into_iter()
        .filter_map(|(key, code, name)| match t.one(key, code) {
            One::Done { .. } => None,
            One::Failed(why) => Some(format!("{name}: {why}")),
        })
        .collect();
    std::fs::remove_dir_all(&d).unwrap();
    assert!(
        refused.is_empty(),
        "{} refused:\n{}",
        refused.len(),
        refused.join("\n")
    );
}
