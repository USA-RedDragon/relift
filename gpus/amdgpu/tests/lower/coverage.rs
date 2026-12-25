//! What lowers: every row of the disassembler's known answers
//! (`tests/kat/gfx1030.tsv`) that decodes, alone and followed by
//! S_ENDPGM, either lowers or answers `Unsupported` naming the
//! instruction; the instructions that lower are counted by encoding.

use crate::common::{lower_with, options};
use relift_gpu_amdgpu::lower::LowerError;
use relift_gpu_amdgpu::{Decode, Isa};
use std::collections::{BTreeMap, BTreeSet};

#[test]
fn every_instruction_lowers_or_names_itself() {
    let path = format!("{}/tests/kat/gfx1030.tsv", env!("CARGO_MANIFEST_DIR"));
    let text = std::fs::read_to_string(path).expect("known answers");
    let mut lowered: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
    let mut refused: BTreeSet<String> = BTreeSet::new();
    for line in text.lines().skip(1) {
        let f: Vec<&str> = line.split('\t').collect();
        let mut words: Vec<u32> = f[4]
            .split(' ')
            .map(|w| u32::from_str_radix(w, 16).expect("word"))
            .collect();
        let Ok(inst) = Isa::Gfx10_3.decode(&words) else {
            continue;
        };
        if inst.words() != words.len() {
            continue;
        }
        let name = inst.name().to_string();
        let branch = name == "S_BRANCH" || name.starts_with("S_CBRANCH_");
        if branch {
            words[0] &= 0xffff_0000;
        }
        words.push(0xbf81_0000);
        match lower_with(&words, &options()) {
            Ok(_) => {
                lowered
                    .entry(inst.encoding().name.to_string())
                    .or_default()
                    .insert(name);
            }
            Err(LowerError::Unsupported(why)) => {
                assert!(why.starts_with(&name), "{name}: {why}");
                refused.insert(name);
            }
        }
    }
    let names: BTreeSet<&String> = lowered.values().flatten().collect();
    for (enc, ops) in &lowered {
        eprintln!("lowered {enc}: {}", ops.len());
    }
    eprintln!(
        "lowered {} instructions; {} refused at least one form",
        names.len(),
        refused.len()
    );
    assert_eq!(names.len(), LOWERED, "lowered instruction count");
}

/// The instructions (by name) of which at least one form lowers.
const LOWERED: usize = 381;
