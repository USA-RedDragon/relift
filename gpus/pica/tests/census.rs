//! The instruction census of `census.tsv`, written by
//! `RELIFT_BLESS=1 cargo test --test census`.
//!
//! An operation of `isa::OPCODES` counts as lifted when a minimal program
//! holding it translates in the KAT form. `RELIFT_CENSUS_WHY=1` prints the
//! translator's reason for each one that does not.

mod common;

use common::*;
use relift_gpu_pica::isa::{self, Format, Op};
use relift_gpu_pica::translate;
use relift_gpu_pica::translate::Options;

fn program(code: u32, op: Op, format: Format) -> Asm {
    let mut a = Asm::default();
    match (op, format) {
        (Op::Mova, _) => {
            a.mova("xy", c(0));
        }
        (Op::Cmp, _) => {
            a.cmp(c(0), 0, 2, r(0));
        }
        (Op::Setemit, _) => {
            a.setemit(0, true, false);
        }
        (_, Format::F1) => {
            a.f1(code, rd(0), "xyzw", c(0), r(1));
        }
        (_, Format::F1i) => {
            a.f1i(code, rd(0), "xyzw", r(1), c(0));
        }
        (_, Format::F1u) => {
            a.f1u(code, rd(0), "xyzw", c(0));
        }
        (_, Format::F5) => {
            a.mad(rd(0), "xyzw", r(1), c(0), r(2));
        }
        (_, Format::F5i) => {
            a.madi(rd(0), "xyzw", r(1), r(2), c(0));
        }
        (Op::Loop, _) => {
            a.f3(code, 0, 1, 0).plain(NOP);
        }
        (_, Format::F2) => {
            a.f3(LOOP, 0, 2, 0);
            a.f2(code, X, 3, 1).plain(NOP);
        }
        (_, Format::F3) => {
            a.f3(code, 0, 2, 1).plain(NOP);
        }
        (Op::Break, _) => {
            a.f3(LOOP, 0, 1, 0).plain(BREAK);
        }
        (_, _) => {
            a.plain(code);
        }
    }
    a.plain(END);
    a
}

#[test]
fn census() {
    let why = std::env::var_os("RELIFT_CENSUS_WHY").is_some();
    let ops = isa::ops();
    let mut have = 0;
    for (code, o) in &ops {
        let a = program(*code, o.op, o.format);
        match translate(&a.program(), &Options::kat(0)) {
            Ok(spv) => {
                spirv_val(&spv);
                have += 1;
            }
            Err(e) if why => eprintln!("{}: {e}", o.name),
            Err(_) => {}
        }
    }
    let total = ops.len();
    let title = "PICA200 shader operations of 3dbrew's opcode table (formats 1, 1i, 1u, 1c, 2, 3, 4, 5, 5i and the operand-free ones), and how many the translator lifts";
    let out = format!("# title: {title}\n# profile\tlifting\tdefined\npica\t{have}\t{total}\n");
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
