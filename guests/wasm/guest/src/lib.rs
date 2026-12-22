//! The WebAssembly guest: a validated module lifted ahead of time, one IR
//! block per instruction at its module offset, emitted as C by
//! `relift-emit`, with the module C ([`cgen`]) the runtime instantiates
//! (`runtime/cpus/wasm`). See `.work/design/022-wasm-guest.md`.

pub mod bindgen;
pub mod cgen;
mod direct;
pub mod frontend;
pub mod library;
pub mod lift;
pub mod wasi;

use std::collections::BTreeMap;

use relift_emit::{Function, Insn, Options, Override, emit};

pub const NATIVE_RUNTIME_SOURCES: &str =
    include_str!("../../../../runtime/cpus/wasm/native-sources.txt");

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
    if let Some(index) = m
        .global_types()
        .iter()
        .position(|g| g.ty == relift_wasm_formats::ValType::V128)
    {
        return Err(format!(
            "v128 global {index} is not supported by the AOT ABI"
        ));
    }
    let (mut fe, lifted) = lift::lift_module(&m, bytes)?;
    fe.abi = Some(direct::Abi::new(&m, &lifted, prefix));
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
        .filter(|s| !direct::defined(&m, s))
        .map(|s| Override {
            entry: lift::thunk_addr(s.pc),
            host_fn: cgen::thunk_name(prefix, s.pc),
            may_unwind: true,
            resume_point: false,
            declare: true,
            lifted_code: false,
        })
        .collect();
    let mut out = emit(
        &fe,
        &fns,
        &overrides,
        &Options {
            unit_name: prefix.into(),
            unit_symbol: format!("{prefix}_unit"),
            shard_bytes: 1 << 20,
            piece_bytes: 256 << 10,
            ..Options::default()
        },
    );
    if let Some(abi) = &fe.abi {
        abi.result_types(&mut out.files);
    }
    let module_c = cgen::module_c(&m, &lifted, prefix, &mut out.files);
    Ok(Built {
        files: out.files,
        module_c,
        undefined: out.undefined,
        failed,
    })
}
#[cfg(test)]
mod gpu_tests {
    #[test]
    fn device_methods_are_resolved_from_the_native_schema() {
        let mappings = super::bindgen::gpu_methods();
        assert_eq!(
            mappings
                .get(&("GPUDevice".into(), "createBuffer".into()))
                .map(String::as_str),
            Some("wgpuDeviceCreateBuffer")
        );
        assert_eq!(
            mappings
                .get(&("GPU".into(), "requestAdapter".into()))
                .map(String::as_str),
            Some("wgpuInstanceRequestAdapter")
        );
        assert!(!mappings.contains_key(&("GPUQueue".into(), "createBuffer".into())));
        let generated = mappings
            .iter()
            .map(|((class, method), symbol)| {
                format!("RLW_GPU_METHOD(\"{class}\", \"{method}\", {symbol})\n")
            })
            .collect::<String>();
        assert_eq!(
            generated,
            include_str!("../../../../runtime/guests/wasm/webgpu.inc")
        );
    }
}
