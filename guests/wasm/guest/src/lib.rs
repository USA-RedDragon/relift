//! The WebAssembly guest: a validated module lifted ahead of time, one IR
//! block per instruction at its module offset, emitted as C by
//! `relift-emit`, with the module C ([`cgen`]) the runtime instantiates
//! (`runtime/cpus/wasm`). See `.work/design/022-wasm-guest.md`.

pub mod bindgen;
pub mod cgen;
pub mod frontend;
pub mod lift;

use std::collections::BTreeMap;

use relift_emit::{Function, Insn, Options, Override, emit};

/// What [`build`] makes.
#[derive(Debug)]
pub struct Built {
    /// The emitted shards and unit table.
    pub files: Vec<relift_emit::File>,
    /// The module C (`<prefix>_module`).
    pub module_c: String,
    /// Instructions that report themselves as undefined at run time.
    pub undefined: usize,
    /// The instructions stage 1 could not lift, by module offset.
    pub failed: Vec<(u64, String)>,
}

/// Parses, validates and lifts the module `bytes`, naming its C under
/// `prefix`.
///
/// # Errors
///
/// The module is malformed or invalid, or a body has an operator with no
/// shape in stage 1.
pub fn build(bytes: &[u8], prefix: &str) -> Result<Built, String> {
    let m = relift_wasm_formats::parse(bytes).map_err(|e| format!("{e:?}"))?;
    let (fe, lifted) = lift::lift_module(&m, bytes)?;
    let mut failed = Vec::new();
    for f in &lifted {
        for (pc, b) in &f.blocks {
            if let Err(e) = b {
                failed.push((*pc, e.message.clone()));
            }
        }
    }
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .map(|f| Function {
            entry: f.entry,
            name: cgen::func_name(prefix, f.index),
            guest_name: None,
            span: f.span,
            insts: f
                .blocks
                .iter()
                .map(|(pc, b)| {
                    (
                        *pc,
                        match b {
                            Ok(block) => Insn::Lifted { block, raw: 0 },
                            Err(e) => Insn::Failed(e),
                        },
                    )
                })
                .collect(),
            tables: f.tables.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
            pads: Default::default(),
        })
        .collect();
    let overrides: Vec<Override> = lifted
        .iter()
        .flat_map(|f| f.sites.iter())
        .map(|s| Override {
            entry: lift::thunk_addr(s.pc),
            host_fn: cgen::thunk_name(prefix, s.pc),
            may_unwind: true,
            resume_point: false,
            declare: true,
            lifted_code: false,
        })
        .collect();
    let out = emit(
        &fe,
        &fns,
        &overrides,
        &Options {
            unit_name: prefix.into(),
            unit_symbol: format!("{prefix}_unit"),
            ..Options::default()
        },
    );
    Ok(Built {
        files: out.files,
        module_c: cgen::module_c(&m, &lifted, prefix),
        undefined: out.undefined,
        failed,
    })
}
