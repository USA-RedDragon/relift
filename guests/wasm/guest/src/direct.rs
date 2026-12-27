//! Private ABI for validated direct calls. Each value travels as its exact
//! bits, including signaling NaNs. Only host and table entries need rl_fn.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_wasm_formats::Module;

use crate::cgen::{func_name, thunk_name};
use crate::lift::{Callee, Lifted, Site, thunk_addr};

#[derive(Debug)]
struct Function {
    name: String,
    params: usize,
    results: usize,
    frame: u32,
    local: bool,
}

#[derive(Debug)]
pub(crate) struct Abi {
    functions: BTreeMap<u64, Function>,
    sites: BTreeMap<u64, Call>,
}

#[derive(Debug)]
struct Call {
    site: Site,
    entry: Option<u64>,
    inputs: usize,
    results: usize,
    thunk: String,
}

pub(crate) fn defined(m: &Module, site: &Site) -> bool {
    matches!(site.callee, Callee::Func(i) if i >= m.imported_funcs())
}

fn args(base: &str, shift: usize, n: usize) -> String {
    let mut s = String::new();
    for i in shift..shift + n {
        let _ = write!(s, ", {base}[{i}]");
    }
    s
}

impl Function {
    fn signature(&self) -> String {
        let mut s = format!(
            "rlw_result_{} {}_direct(rl_ctx *c, uint8_t *mem",
            self.results, self.name
        );
        for i in 0..self.params {
            let _ = write!(s, ", uint64_t a{i}");
        }
        s.push(')');
        s
    }

    fn adapter(&self, local: bool) -> String {
        let name = &self.name;
        let n = self.results;
        let mut s = format!("\nRL_TEXT {}\n{{\n", self.signature());
        if local {
            let _ = writeln!(s, "    uint64_t slots[{}] = {{0}};", self.frame.max(1));
        } else {
            s.push_str("    uint64_t *slots = c->fp;\n");
        }
        for i in 0..self.params {
            let _ = writeln!(s, "    slots[{i}] = a{i};");
        }
        let _ = writeln!(s, "    rlw_result_{n} out = {{0}};");
        if local {
            let _ = writeln!(s, "    out.status = {name}_body(c, mem, slots);");
        } else {
            let _ = writeln!(s, "    out.status = {name}(c, mem);");
        }
        if n != 0 {
            s.push_str("    if (!out.status) {\n");
            for i in 0..n {
                let _ = writeln!(s, "        out.values[{i}] = slots[{i}];");
            }
            s.push_str("    }\n");
        }
        s.push_str("    return out;\n}\n");
        if local {
            let a = args("c->fp", 0, self.params);
            let _ = writeln!(
                s,
                "RL_TEXT RL_LIFTED({name})\n{{\n    rlw_result_{n} out = {name}_direct(c, mem{a});"
            );
            for i in 0..n {
                let _ = writeln!(s, "    c->fp[{i}] = out.values[{i}];");
            }
            s.push_str("    return out.status;\n}\n");
        }
        s
    }
}

impl Abi {
    pub(crate) fn new(m: &Module, funcs: &[Lifted], prefix: &str, stride: usize) -> Self {
        let mut functions = BTreeMap::new();
        let mut sites = BTreeMap::new();
        let imports = m.imported_funcs();
        for f in funcs {
            let ty = m.func_type(f.index);
            functions.insert(
                f.entry,
                Function {
                    name: func_name(prefix, f.index),
                    params: ty.params.len() * stride,
                    results: ty.results.len() * stride,
                    frame: f.frame,
                    // Computed transfers use the tail-call ABI; keep very wide windows off the native stack.
                    local: f.tables.is_empty() && f.frame <= 128,
                },
            );
            for &site in &f.sites {
                let (entry, ty, extra) = match site.callee {
                    Callee::Func(i) => (
                        i.checked_sub(imports).map(|k| funcs[k as usize].entry),
                        m.func_type(i),
                        0,
                    ),
                    Callee::Indirect { ty, .. } => (None, &m.types[ty as usize], 1),
                };
                sites.insert(
                    thunk_addr(site.pc),
                    Call {
                        site,
                        entry,
                        inputs: (ty.params.len() + extra) * stride,
                        results: ty.results.len() * stride,
                        thunk: thunk_name(prefix, site.pc),
                    },
                );
            }
        }
        Self { functions, sites }
    }

    pub(crate) fn result_types(&self, files: &mut [relift_emit::File]) {
        let arities: BTreeSet<_> = self.functions.values().map(|f| f.results).collect();
        for file in files.iter_mut().filter(|f| {
            f.name.ends_with(".c") && (f.name.starts_with("shard") || f.name.starts_with("hot"))
        }) {
            let mut types = String::from("#include <stdint.h>\n");
            for &n in &arities {
                let _ = writeln!(
                    types,
                    "typedef struct rlw_result_{n} {{ uint64_t status; uint64_t values[{}]; }} rlw_result_{n};",
                    n.max(1)
                );
            }
            file.text.insert_str(0, &types);
        }
    }

    /// Whether slot `slot` of the function at `entry` is one a caller reads
    /// after the return: its results are, the rest of the frame is not.
    pub(crate) fn reads_after_return(&self, entry: u64, slot: usize) -> bool {
        self.functions.get(&entry).is_none_or(|f| slot < f.results)
    }

    pub(crate) fn frame(&self, entry: u64, name: &str, piece: Option<usize>) -> (String, String) {
        let f = &self.functions[&entry];
        if piece.is_none() && f.local {
            let start = format!(
                "\nstatic inline __attribute__((always_inline)) uint64_t {name}_body(rl_ctx *c, uint8_t *mem, uint64_t *slots)\n{{\n"
            );
            return (start, format!("}}\n{}", f.adapter(true)));
        }
        let start = format!("\nRL_TEXT RL_LIFTED({name})\n{{\n    uint64_t *slots = c->fp;\n");
        let mut end = String::from("}\n");
        if piece.unwrap_or_default() == 0 {
            end.push_str(&f.adapter(false));
        }
        (start, end)
    }

    pub(crate) fn call(&self, target: u64) -> String {
        let call = &self.sites[&target];
        let k = call.site.shift as usize;
        let mut s = String::from("    {\n");
        if let Some(entry) = call.entry {
            let f = &self.functions[&entry];
            let a = args("slots", k, f.params);
            let _ = writeln!(
                s,
                "        extern {};\n        uint64_t *fp = c->fp;\n        if (RL_UNLIKELY(c->depth >= c->depth_max || (size_t)(c->fp_hi - fp) < {}))\n            return rl_wasm_trap(c, mem, RL_WASM_TRAP_STACK, UINT64_C({:#x}));\n        c->depth++;\n        c->fp = fp + {k};\n        rlw_result_{} out = {}_direct(c, mem{a});\n        c->fp = fp;\n        c->depth--;\n        rc = out.status;",
                f.signature(),
                k + f.frame as usize,
                call.site.pc,
                f.results,
                f.name
            );
            for i in 0..f.results {
                let _ = writeln!(s, "        slots[{}] = out.values[{i}];", k + i);
            }
        } else {
            for i in k..k + call.inputs {
                let _ = writeln!(s, "        c->fp[{i}] = slots[{i}];");
            }
            let _ = writeln!(s, "        rc = {}(c, mem);", call.thunk);
            for i in k..k + call.results {
                let _ = writeln!(s, "        slots[{i}] = c->fp[{i}];");
            }
        }
        s.push_str("    }");
        s
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn emits_result_types_in_hot_shards() {
        let abi = Abi {
            functions: BTreeMap::from([(
                0,
                Function {
                    name: "wasm_test".into(),
                    params: 0,
                    results: 2,
                    frame: 2,
                    local: true,
                },
            )]),
            sites: BTreeMap::new(),
        };
        let mut files =
            ["hot0000_1.c", "shard0000.c", "hot-not-c.h", "unit.c"].map(|name| relift_emit::File {
                name: name.into(),
                text: "/* body */\n".into(),
                fns: Vec::new(),
            });

        abi.result_types(&mut files);

        for file in &files[..2] {
            assert!(
                file.text.contains("typedef struct rlw_result_2"),
                "{} is missing its direct-call result type",
                file.name
            );
            assert!(file.text.ends_with("/* body */\n"));
        }
        for file in &files[2..] {
            assert_eq!(
                file.text, "/* body */\n",
                "unexpected typedef in {}",
                file.name
            );
        }
    }
}
