//! The `coverage: flash/avm2` marks in `src/lib.rs` claim every row of
//! `docs/coverage/flash/avm2.tsv`; this checks the claim against the
//! generated templates, so a mark cannot outlive its template.

use std::collections::BTreeSet;
use std::path::Path;

fn root() -> &'static Path {
    Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../.."))
}

fn table_ids() -> Vec<u8> {
    let text = std::fs::read_to_string(root().join("docs/coverage/flash/avm2.tsv"))
        .expect("docs/coverage/flash/avm2.tsv is readable");
    text.lines()
        .filter(|l| !l.starts_with('#') && !l.starts_with("id\t") && !l.is_empty())
        .map(|l| {
            let id = l.split('\t').next().expect("an id column");
            u8::from_str_radix(id.trim_start_matches("0x"), 16).expect("a hex opcode id")
        })
        .collect()
}

fn marked_ids() -> BTreeSet<u8> {
    let text = std::fs::read_to_string(root().join("cpus/avm2/src/lib.rs"))
        .expect("cpus/avm2/src/lib.rs is readable");
    text.lines()
        .filter_map(|l| l.strip_prefix("//! coverage: flash/avm2 "))
        .flat_map(|l| l.split_whitespace())
        .map(|id| u8::from_str_radix(id.trim_start_matches("0x"), 16).expect("a hex mark"))
        .collect()
}

#[test]
fn every_table_row_is_marked_and_has_a_template() {
    let ids = table_ids();
    assert_eq!(ids.len(), 167, "control: the table was not read");
    let marks = marked_ids();
    let table: BTreeSet<u8> = ids.iter().copied().collect();
    assert_eq!(marks, table, "the marks and the table differ");
    let missing: Vec<u8> = ids
        .iter()
        .copied()
        .filter(|&op| !relift_cpu_avm2::has_template(op))
        .collect();
    assert!(
        missing.is_empty(),
        "marked opcodes with no template: {missing:02x?}"
    );
    let undefined: Vec<u8> = (0..=255u8)
        .filter(|op| !table.contains(op) && relift_cpu_avm2::has_template(*op))
        .collect();
    assert!(
        undefined.is_empty(),
        "templates outside the table: {undefined:02x?}"
    );
}

fn calling_templates(text: &str) -> BTreeSet<u8> {
    text.split("\npub(super) fn Op")
        .skip(1)
        .filter(|t| t.contains("rl_avm2_"))
        .map(|t| u8::from_str_radix(&t[..2], 16).expect("a template named by its opcode"))
        .collect()
}

fn partial_ids() -> BTreeSet<u8> {
    let text = std::fs::read_to_string(root().join("docs/coverage/flash/notes.tsv"))
        .expect("docs/coverage/flash/notes.tsv is readable");
    let rows: Vec<&str> = text
        .lines()
        .filter(|l| l.starts_with("avm2\tpartial\t"))
        .collect();
    assert_eq!(rows.len(), 1, "one avm2 partial row in notes.tsv");
    rows[0]
        .split('\t')
        .nth(2)
        .expect("an ids column")
        .split_whitespace()
        .map(|id| u8::from_str_radix(id.trim_start_matches("0x"), 16).expect("a hex id"))
        .collect()
}

#[test]
fn opcodes_that_call_a_primitive_are_partial() {
    let text = std::fs::read_to_string(root().join("cpus/avm2/src/lift/generated.rs"))
        .expect("the generated templates are readable");
    let calling = calling_templates(&text);
    assert!(
        calling.contains(&0x66),
        "control: getproperty must call a primitive"
    );
    assert!(
        !calling.contains(&0x24),
        "control: pushbyte is pure Sail and calls no primitive"
    );
    assert_eq!(
        partial_ids(),
        calling,
        "notes.tsv must mark partial exactly the opcodes whose template calls an rl_avm2_* primitive"
    );
}

#[test]
fn no_template_is_still_decode_only() {
    let text = std::fs::read_to_string(root().join("cpus/avm2/src/lift/generated.rs"))
        .expect("the generated templates are readable");
    let templates = text.matches("pub(super) fn Op").count();
    assert!(
        templates >= 167,
        "control: only {templates} templates were read"
    );
    assert!(
        !text.contains("not_yet"),
        "a template still has no semantics, so its coverage mark is false"
    );
}
