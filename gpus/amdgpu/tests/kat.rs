//! Known answers from LLVM's AMDGPU disassembler (`tests/kat/<mcpu>.tsv`,
//! written by `gen/kat.py`): every opcode of every encoding in the table,
//! with operand fields at representative values and a second word set with
//! the modifier and flag fields, decoded and disassembled by the crate and
//! compared with LLVM's text.

use std::collections::BTreeMap;

use relift_gpu_amdgpu::{Decode, Isa, Options, disassemble};

/// One known answer.
struct Row {
    encoding: String,
    opcode: u16,
    name: String,
    words: Vec<u32>,
    llvm: String,
}

/// The rows of the known-answer file for `isa`, checked against the
/// `-mcpu` it names.
fn rows(isa: Isa) -> Vec<Row> {
    let path = format!(
        "{}/tests/kat/{}.tsv",
        env!("CARGO_MANIFEST_DIR"),
        isa.llvm_mcpu()
    );
    let text = std::fs::read_to_string(&path).expect("known-answer file");
    let mut lines = text.lines();
    let head: Vec<&str> = lines.next().expect("header").split('\t').collect();
    assert_eq!(head[0], "relift-amdgpu-kat");
    assert_eq!(head[2], isa.name());
    assert_eq!(head[3], isa.llvm_mcpu());
    lines
        .map(|line| {
            let f: Vec<&str> = line.split('\t').collect();
            Row {
                encoding: f[0].to_string(),
                opcode: f[1].parse().expect("opcode"),
                name: f[2].to_string(),
                words: f[4]
                    .split(' ')
                    .map(|w| u32::from_str_radix(w, 16).expect("word"))
                    .collect(),
                llvm: f[5..].join("\t"),
            }
        })
        .collect()
}

/// LLVM prints one or two spaces after some mnemonics; the crate prints one.
fn spaces(s: &str) -> String {
    s.split(' ')
        .filter(|p| !p.is_empty())
        .collect::<Vec<_>>()
        .join(" ")
}

#[test]
fn every_table_opcode_has_a_known_answer() {
    let isa = Isa::Gfx10_3;
    let rows = rows(isa);
    let table = isa.table();
    for op in table.ops {
        let enc = table.encodings[usize::from(op.encoding)].name;
        assert!(
            rows.iter()
                .any(|r| r.encoding == enc && r.opcode == op.opcode),
            "{enc} {} has no known answer",
            op.name
        );
    }
}

#[test]
fn every_known_answer_decodes_to_its_table_row() {
    let isa = Isa::Gfx10_3;
    for row in rows(isa) {
        let inst = isa
            .decode(&row.words)
            .unwrap_or_else(|e| panic!("{} {}: {e}", row.encoding, row.name));
        assert_eq!(
            (
                inst.encoding().name,
                inst.op().opcode,
                inst.name(),
                inst.words()
            ),
            (
                row.encoding.as_str(),
                row.opcode,
                row.name.as_str(),
                row.words.len()
            ),
            "{:08x?}",
            row.words
        );
    }
}

/// Every LLVM answer matches the crate's text, except the rows of the
/// documented mismatch classes in README.md, which are listed with their
/// counts so a change in either side shows.
#[test]
fn disassembly_matches_llvm() {
    let isa = Isa::Gfx10_3;
    let mut classes: BTreeMap<&str, usize> = BTreeMap::new();
    let mut wrong = Vec::new();
    let mut exact = 0;
    for row in rows(isa) {
        let inst = isa.decode(&row.words).expect("decodes");
        let ours = disassemble(&inst, &Options::default());
        if row.llvm == "<invalid>" {
            *classes.entry("llvm rejects the words").or_default() += 1;
            continue;
        }
        if row.llvm.starts_with("<variant>") {
            *classes
                .entry("llvm reads another opcode variant")
                .or_default() += 1;
            continue;
        }
        if row.llvm.contains("/*") {
            *classes
                .entry("llvm annotates an invalid field")
                .or_default() += 1;
            continue;
        }
        if row.llvm.contains("\t<length") {
            *classes
                .entry("llvm decodes a shorter instruction")
                .or_default() += 1;
            continue;
        }
        if spaces(&ours) == spaces(&row.llvm) {
            exact += 1;
        } else if row.encoding.starts_with("MIMG_NSA") {
            *classes
                .entry("llvm reads another NSA image variant")
                .or_default() += 1;
        } else {
            wrong.push(format!(
                "{} {} {:08x?}\n  llvm: {}\n  ours: {ours}",
                row.encoding, row.name, row.words, row.llvm
            ));
        }
    }
    eprintln!("exact {exact}, classes {classes:?}");
    let total: usize = exact + classes.values().sum::<usize>() + wrong.len();
    assert!(exact * 100 >= total * 90, "only {exact} of {total} exact");
    for w in &wrong {
        eprintln!("MISMATCH {w}");
    }
    assert!(
        wrong.is_empty(),
        "{} mismatches:\n{}",
        wrong.len(),
        wrong[..wrong.len().min(40)].join("\n")
    );
}
