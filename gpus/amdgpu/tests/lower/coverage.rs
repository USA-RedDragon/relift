//! What lowers: every row of the disassembler's known answers
//! (`tests/kat/gfx1030.tsv`) that decodes, alone and followed by
//! S_ENDPGM, either lowers or answers `Unsupported` naming the
//! instruction; the instructions that lower are counted by encoding.
//!
//! The same survey keeps the PS5 coverage current: the `ps5/isa` row of
//! `docs/coverage/marks.tsv` lists the instructions that lower (by spec id,
//! `<encoding>:<opcode>`), and the `isa` partial row of
//! `docs/coverage/ps5/notes.tsv` lists those of them the graphics form runs
//! on a one-lane wave only: a lane mask result (compares, carries) or a
//! lane read or write. `RELIFT_BLESS=1` rewrites both rows.

use crate::common::options;
use relift_gpu_amdgpu::lower::Lower;
use relift_gpu_amdgpu::lower::LowerError;
use relift_gpu_amdgpu::{Decode, Inst, Isa};
use std::collections::{BTreeMap, BTreeSet};

struct Survey {
    lowered: BTreeMap<String, BTreeSet<String>>,
    forms: BTreeSet<(&'static str, u16)>,
    refused: BTreeSet<String>,
    ids: BTreeSet<String>,
    lane_bound: BTreeSet<String>,
}

fn spec_id(inst: &Inst) -> String {
    row_id(inst.encoding().name, inst.op().opcode)
}

fn row_id(enc: &str, opcode: u16) -> String {
    let base = match enc {
        "ENC_FLAT_GLBL" => "global".to_string(),
        "ENC_FLAT_SCRATCH" => "scratch".to_string(),
        _ if enc.starts_with("ENC_") => enc[4..].to_lowercase(),
        _ if enc.starts_with("MIMG_NSA") => "mimg".to_string(),
        _ => enc.split('_').next().unwrap_or(enc).to_lowercase(),
    };
    format!("{base}:{opcode:#04x}")
}

fn lane_bound(inst: &Inst) -> bool {
    let name = inst.name();
    if relift_gpu_amdgpu::lower::ps5_zero_ballot(inst).is_some()
        || name.starts_with("V_CMPX_") && crate::cmpx::TRUE.contains(&u32::from(inst.op().opcode))
    {
        return false;
    }
    matches!(
        name,
        "V_READFIRSTLANE_B32" | "V_READLANE_B32" | "V_WRITELANE_B32"
    ) || (name.starts_with("V_")
        && inst
            .op()
            .operands
            .iter()
            .any(|o| o.output && o.format == "NUM_M64"))
}

fn survey() -> Survey {
    let path = format!("{}/tests/kat/gfx1030.tsv", env!("CARGO_MANIFEST_DIR"));
    let text = std::fs::read_to_string(path).expect("known answers");
    let mut s = Survey {
        lowered: BTreeMap::new(),
        forms: BTreeSet::new(),
        refused: BTreeSet::new(),
        ids: BTreeSet::new(),
        lane_bound: BTreeSet::new(),
    };
    let extra = [
        "3e020702",
        "3e1406ea 05397702",
        "3e1606fa ff041b02",
        "3e0c06ff 40400000",
        "d51f0007 000206ff 40400000",
        "d5410008 041206ff 40400000",
        "d51f0001 02020702",
        "d5410001 04120702",
        "40020702 40400000",
        "42020702 40400000",
    ];
    for encoded in text
        .lines()
        .skip(1)
        .map(|line| line.split('\t').nth(4).expect("words"))
        .chain(extra)
    {
        let mut words: Vec<u32> = encoded
            .split(' ')
            .map(|w| u32::from_str_radix(w, 16).expect("word"))
            .collect();
        let Ok(inst) = Isa::Ps5.decode(&words) else {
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
        let p = Isa::Ps5.decode_all(&words).expect("PS5 program");
        let mut o = options();
        if matches!(name.as_str(), "V_RCP_IFLAG_F32" | "V_EXP_F32" | "V_LOG_F32") {
            o.float_mode = 0xc0;
            o.ieee = false;
        }
        let lowered = if matches!(name.as_str(), "V_RSQ_F32" | "V_COS_F32")
            && inst.encoding().name == "ENC_VOP1"
        {
            let mut o = relift_gpu_amdgpu::lower::Options::compute_wave(0, [64, 1, 1], 0, 0);
            o.wave64 = true;
            o.float_mode = 0xc0;
            o.ieee = false;
            relift_gpu_amdgpu::lower::lower_ps5_live_v2(&p, &o)
        } else {
            Isa::Ps5.lower(&p, &o)
        };
        match lowered {
            Ok(_) => {
                s.lowered
                    .entry(inst.encoding().name.to_string())
                    .or_default()
                    .insert(name);
                s.forms.insert((inst.encoding().name, inst.op().opcode));
                let id = spec_id(&inst);
                if lane_bound(&inst) {
                    s.lane_bound.insert(id.clone());
                }
                s.ids.insert(id);
            }
            Err(LowerError::Unsupported(why)) => {
                assert!(why.starts_with(&name), "{name}: {why}");
                s.refused.insert(name);
            }
        }
    }
    s
}

#[test]
fn every_instruction_lowers_or_names_itself() {
    let s = survey();
    let names: BTreeSet<&String> = s.lowered.values().flatten().collect();
    for (enc, ops) in &s.lowered {
        eprintln!("lowered {enc}: {}", ops.len());
    }
    eprintln!(
        "lowered {} instructions; {} refused at least one form",
        names.len(),
        s.refused.len()
    );
    assert_eq!(names.len(), LOWERED, "lowered instruction count");
}

const MARKS: &str = "docs/coverage/marks.tsv";
const MARK_ROW: &str = "gpus/amdgpu/src/lower.rs\tcoverage\tps5/isa\t";
const NOTES: &str = "docs/coverage/ps5/notes.tsv";
const NOTE_ROW: &str = "isa\tpartial\t";
const NOTE: &str = "Lane-local predicate uses can project individual lanes; observing guest placement still requires a native launch map and stops where unproven. Dense single-instance non-indexed VS can run packed wave32/64 with full POS0, PARAM0 and PARAM1. Indexed or instanced packing, NGG and general pixel waves remain unproven.";

const EXTREMA_NOTE: &str = "FP64 MIN/MAX compute readback is verified; wave64 uniform sources stop after optimized RADV disagreed with native output, and graphics readback remains unverified.";

fn row(path: &str, head: &str, ids: &BTreeSet<String>, tail: &str) {
    let full = format!("{}/../../{path}", env!("CARGO_MANIFEST_DIR"));
    let text = std::fs::read_to_string(&full).expect(path);
    let want = format!(
        "{head}{}{tail}",
        ids.iter().cloned().collect::<Vec<_>>().join(" ")
    );
    let owned = |line: &str| line.starts_with(head) && line.ends_with(tail);
    let have = text.lines().find(|l| owned(l));
    if have == Some(want.as_str()) {
        return;
    }
    if std::env::var_os("RELIFT_BLESS").is_some() {
        let mut lines: Vec<String> = text
            .lines()
            .filter(|l| !owned(l))
            .map(str::to_string)
            .collect();
        lines.push(want);
        relift_cache::write_if_changed(
            std::path::Path::new(&full),
            (lines.join("\n") + "\n").as_bytes(),
        )
        .expect(path);
        return;
    }
    panic!("{path}: the row starting {head:?} is stale; rerun with RELIFT_BLESS=1");
}

/// Require an accepted vector for each encoding, not each modifier
/// combination. AMD RDNA 1.0 ISA §6.2.5 Table 21 excludes OPSEL on
/// the 32-bit arithmetic and compare literals in the survey; the plain
/// literal encoding must still decode and lower. Also pin compute DPP
/// forms before graphics lane ordering makes their rows whole.
#[test]
fn whole_rows_lower_every_declared_encoding() {
    let s = survey();
    let path = format!("{}/../../{NOTES}", env!("CARGO_MANIFEST_DIR"));
    let notes = std::fs::read_to_string(path).expect(NOTES);
    let path = format!("{}/../../{MARKS}", env!("CARGO_MANIFEST_DIR"));
    let marks = std::fs::read_to_string(path).expect(MARKS);
    let mut required: BTreeSet<_> = marks
        .lines()
        .filter_map(|line| line.strip_prefix(MARK_ROW))
        .flat_map(str::split_whitespace)
        .collect();
    for line in notes.lines().filter_map(|line| line.strip_prefix(NOTE_ROW)) {
        let (ids, _) = line.split_once('\t').unwrap();
        for id in ids.split_whitespace() {
            required.remove(id);
        }
    }
    assert!(!required.is_empty());
    let table = Isa::Ps5.table();
    let mut declared = BTreeSet::new();
    let mut missing = Vec::new();
    for enc in table.encodings {
        for &(opcode, index) in enc.ops {
            let id = row_id(enc.name, opcode);
            let name = table.ops[usize::from(index)].name;
            let dpp = enc.name.contains("DPP");
            if matches!(id.as_str(), "vop1:0x2e" | "vop1:0x36") && dpp {
                assert!(
                    !required.contains(id.as_str()),
                    "{name} DPP must stay partial"
                );
                assert!(
                    !s.forms.contains(&(enc.name, opcode)),
                    "unexpected {name} DPP"
                );
                continue;
            }
            let compute_form = dpp && s.ids.contains(&id) && !s.lane_bound.contains(&id);
            let compare = name.starts_with("V_CMP")
                && matches!(name.rsplit('_').next(), Some("F16" | "I16" | "U16" | "F64"));
            if !required.contains(id.as_str()) && !compute_form && !compare {
                continue;
            }
            if !s.forms.contains(&(enc.name, opcode)) {
                missing.push(format!("{id} {name} {}", enc.name));
            }
            declared.insert(id);
        }
    }
    for id in required {
        assert!(declared.contains(id), "no declared encoding for {id}");
    }
    assert!(missing.is_empty(), "missing forms: {missing:#?}");
}

#[test]
fn the_ps5_coverage_rows_are_current() {
    let s = survey();
    assert!(s.lane_bound.is_subset(&s.ids));
    assert!(s.lane_bound.contains("vop3:0x360"), "V_READLANE_B32");
    row(MARKS, MARK_ROW, &s.ids, "");
    row(NOTES, NOTE_ROW, &s.lane_bound, &format!("\t{NOTE}"));
    let extrema = BTreeSet::from([String::from("vop3:0x166"), String::from("vop3:0x167")]);
    assert!(s.ids.is_superset(&extrema));
    row(NOTES, NOTE_ROW, &extrema, &format!("\t{EXTREMA_NOTE}"));
}

/// The instructions (by name) of which at least one form lowers.
const LOWERED: usize = 636;
