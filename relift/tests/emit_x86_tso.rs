//! x86-TSO ordering of the x86 frontends (`ordered(true)`, for weakly
//! ordered hosts): guest loads lower to `rl_ldapr`, stores to `rl_stlr`,
//! wider accesses keep plain moves with fences, string instructions have a
//! full fence on each side; with ordering off the emitted C is the same as
//! the default frontend's, byte for byte.
//!
//! `litmus_c` (ignored) emits the litmus program of `cpus/x86/tests/litmus`
//! both ways for the run on an arm64 host: `RELIFT_LITMUS_FUNCS` holds
//! `name address hexbytes` lines (one function each) and `RELIFT_LITMUS_OUT`
//! names the folder that gets `ordered/` and `plain/` (`-`: each file to
//! standard output after a `=== FILE dir/name` line).

use std::collections::BTreeMap;

use relift_cpu_x86::{X64, X86};
use relift_emit::{Function, Insn, Options, emit};
use relift_guest::Frontend;
use relift_ir::Block;

/// A function's entry, span end and instructions (address, raw bytes, block).
type Lifted = (u64, u64, Vec<(u64, u64, Block)>);

/// The emitted files of the functions `code` (each a run of instructions
/// at its own address), emitted through `fe`, with function `k` named `F_k`
/// unless `names` gives one.
fn files_of(
    fe: &(dyn Frontend + Sync),
    code: &[(u64, Vec<u8>)],
    names: &[String],
) -> Vec<(String, String)> {
    let mut lifted: Vec<Lifted> = Vec::new();
    for (entry, bytes) in code {
        let mut insts = Vec::new();
        let mut off = 0usize;
        while off < bytes.len() {
            let pc = entry + off as u64;
            let b = fe.lift(&bytes[off..], pc).expect("lifts");
            let mut raw = [0u8; 8];
            let n = (bytes.len() - off).min(8);
            raw[..n].copy_from_slice(&bytes[off..off + n]);
            off += b.len as usize;
            insts.push((pc, u64::from_be_bytes(raw), b));
        }
        lifted.push((*entry, bytes.len() as u64, insts));
    }
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .enumerate()
        .map(|(k, (entry, span, insts))| Function {
            entry: *entry,
            name: names.get(k).cloned().unwrap_or_else(|| format!("F_{k}")),
            guest_name: None,
            span: *span,
            insts: insts
                .iter()
                .map(|(pc, raw, block)| (*pc, Insn::Lifted { block, raw: *raw }))
                .collect(),
            tables: BTreeMap::new(),
            pads: Default::default(),
            guesses: Default::default(),
            entries: Default::default(),
        })
        .collect();
    emit(fe, &fns, &[], &Options::default())
        .files
        .into_iter()
        .map(|f| (f.name, f.text))
        .collect()
}

/// [`files_of`] as one text.
fn c_of(fe: &(dyn Frontend + Sync), code: &[(u64, Vec<u8>)], names: &[String]) -> String {
    files_of(fe, code, names)
        .into_iter()
        .map(|(name, text)| format!("// {name}\n{text}"))
        .collect()
}

fn one(fe: &(dyn Frontend + Sync), code: &[u8]) -> String {
    c_of(fe, &[(0x1000, code.to_vec())], &[])
}

/// 32-bit forms: loads, stores, read-modify-write, stack, SSE moves, string
/// instructions, locked and fenced ones.
const FORMS32: &[&[u8]] = &[
    &[0x8b, 0x03],
    &[0x89, 0x03],
    &[0x01, 0x03],
    &[0x58],
    &[0x50],
    &[0xc3],
    &[0x8a, 0x03],
    &[0x66, 0x89, 0x03],
    &[0x0f, 0x10, 0x03],
    &[0x0f, 0x11, 0x03],
    &[0xf3, 0xa5],
    &[0xf3, 0xab],
    &[0xf0, 0x0f, 0xc1, 0x03],
    &[0x87, 0x03],
    &[0x0f, 0xae, 0xf0],
    &[0xdd, 0x03],
];

const FORMS64: &[&[u8]] = &[
    &[0x48, 0x8b, 0x03],
    &[0x48, 0x89, 0x03],
    &[0x8b, 0x05, 0x10, 0, 0, 0],
    &[0x0f, 0x10, 0x03],
    &[0xc5, 0xfc, 0x11, 0x03],
    &[0xf3, 0x48, 0xa5],
    &[0xf0, 0x48, 0x0f, 0xc1, 0x03],
];

#[test]
fn ordered_loads_are_acquire_and_stores_release() {
    let fe = X86.ordered(true);
    let load = one(&fe, &[0x8b, 0x03]);
    assert!(load.contains("rl_ldapr(mem, "), "{load}");
    assert!(!load.contains("rl_stlr("), "{load}");
    let store = one(&fe, &[0x89, 0x03]);
    assert!(store.contains("rl_stlr(mem, "), "{store}");
    assert!(!store.contains("rl_ldapr("), "{store}");
    let plain = one(&X86, &[0x8b, 0x03]);
    assert!(
        !plain.contains("rl_ldapr(") && !plain.contains("rl_dmb_"),
        "{plain}"
    );
    let q = one(&X64.ordered(true), &[0x48, 0x8b, 0x03]);
    assert!(q.contains("rl_ldapr(mem, "), "{q}");
    let s = one(&X86::system().ordered(true), &[0x89, 0x03]);
    assert!(s.contains("rl_stlr(mem, "), "{s}");
}

#[test]
fn wide_accesses_and_strings_are_fenced() {
    let fe = X86.ordered(true);
    let ld = one(&fe, &[0x0f, 0x10, 0x03]);
    assert!(ld.contains("rl_dmb_ld()"), "{ld}");
    let st = one(&fe, &[0x0f, 0x11, 0x03]);
    assert!(st.contains("rl_dmb_st()"), "{st}");
    let rep = one(&fe, &[0xf3, 0xa5]);
    assert_eq!(rep.matches("rl_dmb_full()").count(), 2, "{rep}");
    let mfence = one(&fe, &[0x0f, 0xae, 0xf0]);
    assert_eq!(mfence, one(&X86, &[0x0f, 0xae, 0xf0]));
}

#[test]
fn pop_has_one_ordered_load() {
    let pop = one(&X86.ordered(true), &[0x58]);
    assert_eq!(pop.matches("rl_ldapr(").count(), 1, "{pop}");
}

#[test]
fn unordered_output_is_the_default_frontends() {
    for f in FORMS32 {
        assert_eq!(one(&X86.ordered(false), f), one(&X86, f), "{f:02x?}");
        if X86::system().lift(f, 0x1000).is_ok() {
            assert_eq!(
                one(&X86::system().ordered(false), f),
                one(&X86::system(), f),
                "{f:02x?}"
            );
        }
    }
    for f in FORMS64 {
        assert_eq!(one(&X64.ordered(false), f), one(&X64, f), "{f:02x?}");
        assert_eq!(
            one(&X64::WIN64.ordered(false), f),
            one(&X64::WIN64, f),
            "{f:02x?}"
        );
    }
}

#[test]
fn ordered_output_differs_only_where_memory_is_touched() {
    for f in [&[0x01u8, 0xd8][..], &[0x8d, 0x04, 0x18]] {
        assert_eq!(one(&X86.ordered(true), f), one(&X86, f), "{f:02x?}");
    }
}

#[test]
#[ignore = "needs RELIFT_LITMUS_FUNCS and RELIFT_LITMUS_OUT"]
fn litmus_c() {
    let text = std::env::var("RELIFT_LITMUS_FUNCS").expect("RELIFT_LITMUS_FUNCS");
    let out = std::path::PathBuf::from(std::env::var("RELIFT_LITMUS_OUT").expect("out"));
    let mut names = Vec::new();
    let mut code = Vec::new();
    for l in text.lines() {
        let w: Vec<&str> = l.split_whitespace().collect();
        let addr = u64::from_str_radix(w[1], 16).expect("addr");
        let bytes = (0..w[2].len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&w[2][i..i + 2], 16).expect("hex"))
            .collect();
        names.push(format!("linux_{addr:x}"));
        code.push((addr, bytes));
    }
    for (dir, fe) in [("ordered", X86.ordered(true)), ("plain", X86)] {
        for (name, text) in files_of(&fe, &code, &names) {
            if out.as_os_str() == "-" {
                println!("=== FILE {dir}/{name}\n{text}");
                continue;
            }
            let p = out.join(dir).join(name);
            std::fs::create_dir_all(p.parent().expect("parent")).expect("dir");
            relift_cache::write_if_changed(&p, text.as_bytes()).expect("write");
        }
    }
    let default = c_of(&X86, &code, &names);
    let off = c_of(&X86.ordered(false), &code, &names);
    assert_eq!(default, off);
}
