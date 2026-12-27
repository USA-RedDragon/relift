//! The C that goes with a lifted module: call thunks, the function and type
//! tables, instantiation and the export and import lists the runtime reads
//! (`runtime/cpus/wasm/wasm.h`).

use std::fmt::Write as _;

use relift_wasm_formats::{
    ConstExpr, DataMode, ElemMode, ExportKind, FuncType, ImportKind, Module, ValType,
};

use crate::lift::{Callee, Lifted, Site, thunk_addr};

/// The identity of a function type: equal types have equal ids in every
/// module (FNV-1a over its encoding).
pub fn type_id(t: &FuncType) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut put = |b: u8| {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    };
    let code = |v: &ValType| match v {
        ValType::I32 => 1,
        ValType::I64 => 2,
        ValType::F32 => 3,
        ValType::F64 => 4,
        ValType::V128 => 5,
        ValType::FuncRef => 6,
        ValType::ExternRef => 7,
    };
    for p in &t.params {
        put(code(p));
    }
    put(0xff);
    for r in &t.results {
        put(code(r));
    }
    h
}

/// The C name of host import `module`.`name`.
pub fn import_name(module: &str, name: &str) -> String {
    let ident = |s: &str| s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_');
    if ident(module) && ident(name) && !module.ends_with('_') && !module.contains("__") {
        return format!("rlw_{module}__{name}");
    }
    let mut symbol = String::from("rlw0");
    for part in [module, name] {
        symbol.push('_');
        for byte in part.bytes() {
            let _ = write!(symbol, "{byte:02x}");
        }
    }
    symbol
}

/// The C name of defined function `index`.
pub fn func_name(prefix: &str, index: u32) -> String {
    format!("{prefix}_F{index}")
}

/// The C name of the thunk of the call at `pc`.
pub fn thunk_name(prefix: &str, pc: u64) -> String {
    format!("{prefix}_T{pc:x}")
}

fn konst(k: &ConstExpr) -> String {
    match *k {
        ConstExpr::I32(v) => format!("UINT64_C({:#x})", v as u32),
        ConstExpr::I64(v) => format!("UINT64_C({:#x})", v as u64),
        ConstExpr::F32(v) => format!("UINT64_C({v:#x})"),
        ConstExpr::F64(v) => format!("UINT64_C({v:#x})"),
        ConstExpr::V128(v) => format!("UINT64_C({:#x})", v as u64),
        ConstExpr::RefNull => "UINT64_C(0)".into(),
        ConstExpr::RefFunc(f) => format!("UINT64_C({})", u64::from(f) + 1),
        ConstExpr::Global(g) => format!("c->g[{g}]"),
    }
}

fn str_lit(s: &str) -> String {
    let mut o = String::from("\"");
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || b == b'_' || b == b' ' || b == b'.' || b == b'-' {
            o.push(b as char);
        } else {
            let _ = write!(o, "\\{b:03o}");
        }
    }
    o.push('"');
    o
}

/// The module C for `m` lifted as `funcs`, with C names under `prefix`.
pub(crate) fn module_c(
    m: &Module,
    funcs: &[Lifted],
    prefix: &str,
    files: &mut Vec<relift_emit::File>,
    stride: usize,
) -> String {
    let mut t =
        String::from("#include <relift/wasm/abi.h>\n#include <wasm.h>\n#include <stdlib.h>\n\n");
    let nimp = m.imported_funcs();
    let total = nimp + funcs.len() as u32;
    let mut names = Vec::new();
    for i in &m.imports {
        if let ImportKind::Func(_) = i.kind {
            let import = import_name(&i.module, &i.name);
            if stride == 2 {
                let index = names.len();
                let name = format!("{prefix}_I{index}");
                import_wrapper(&mut t, &name, &import, m.func_type(index as u32));
                names.push(name);
            } else {
                names.push(import);
            }
        }
    }
    names.extend(funcs.iter().map(|f| func_name(prefix, f.index)));
    for n in &names {
        let _ = writeln!(t, "RL_LIFTED({n});");
    }
    let frame = |idx: u32| -> u64 {
        if idx < nimp {
            let ty = m.func_type(idx);
            (ty.params.len().max(ty.results.len()) * stride) as u64
        } else {
            u64::from(funcs[(idx - nimp) as usize].frame)
        }
    };
    let _ = writeln!(t, "\nstatic const rl_fn funcs[{}] = {{", total.max(1));
    for n in &names {
        let _ = writeln!(t, "    {n},");
    }
    if total == 0 {
        t.push_str("    0,\n");
    }
    t.push_str("};\n");
    let _ = writeln!(t, "static const uint64_t func_type[{}] = {{", total.max(1));
    for i in 0..total.max(1) {
        let id = if i < total {
            type_id(m.func_type(i))
        } else {
            0
        };
        let _ = writeln!(t, "    UINT64_C({id:#x}),");
    }
    t.push_str("};\n");
    let _ = writeln!(t, "static const uint64_t func_frame[{}] = {{", total.max(1));
    for i in 0..total.max(1) {
        let f = if i < total { frame(i) } else { 0 };
        let _ = writeln!(t, "    {f},");
    }
    t.push_str("};\n");
    let _ = writeln!(
        t,
        "static const uint32_t func_arity[{}][2] = {{",
        total.max(1)
    );
    for i in 0..total.max(1) {
        let (p, r) = if i < total {
            let ty = m.func_type(i);
            (ty.params.len(), ty.results.len())
        } else {
            (0, 0)
        };
        let _ = writeln!(t, "    {{{p}, {r}}},");
    }
    t.push_str("};\n\n");
    if stride == 2 {
        wide_function_types(&mut t, m, total);
    }
    let sites: Vec<_> = funcs
        .iter()
        .flat_map(|f| &f.sites)
        .filter(|s| !crate::direct::defined(m, s))
        .collect();
    if sites.len() <= 4096 {
        for site in sites {
            thunk(&mut t, m, prefix, site, &names, &frame, stride);
        }
    } else {
        for (i, group) in sites.chunks(4096).enumerate() {
            let mut text = String::from("#include <relift/wasm/abi.h>\n#include <wasm.h>\n");
            let mut declared = std::collections::BTreeSet::new();
            for site in group {
                if let Callee::Func(idx) = site.callee
                    && declared.insert(idx)
                {
                    let _ = writeln!(text, "RL_LIFTED({});", names[idx as usize]);
                }
                thunk(&mut text, m, prefix, site, &names, &frame, stride);
            }
            files.push(relift_emit::File {
                name: format!("thunk{i:04}.c"),
                text,
                fns: Vec::new(),
            });
        }
    }
    instantiate(&mut t, m, prefix);
    exports(&mut t, m, prefix, stride);
    t
}

fn wide_function_types(t: &mut String, m: &Module, total: u32) {
    let _ = writeln!(
        t,
        "static const uint8_t *const func_wide[{}][2] = {{",
        total.max(1)
    );
    if total == 0 {
        t.push_str("    {NULL, NULL},\n");
    }
    for i in 0..total {
        let ty = m.func_type(i);
        t.push_str("    {");
        for (j, types) in [&ty.params, &ty.results].into_iter().enumerate() {
            if j != 0 {
                t.push_str(", ");
            }
            if types.contains(&ValType::V128) {
                t.push_str("(const uint8_t[]){");
                for ty in types {
                    let _ = write!(t, "{},", u8::from(*ty == ValType::V128));
                }
                t.push('}');
            } else {
                t.push_str("NULL");
            }
        }
        t.push_str("},\n");
    }
    t.push_str("};\n\n");
}

fn import_wrapper(t: &mut String, name: &str, import: &str, ty: &FuncType) {
    let _ = writeln!(t, "RL_LIFTED({import});\nRL_LIFTED({name})\n{{");
    if ty.params.is_empty() && ty.results.is_empty() {
        let _ = writeln!(t, "    return {import}(c, mem);\n}}\n");
        return;
    }
    t.push_str("    uint64_t *fp = c->fp;\n    (void)fp;\n");
    let mut packed = 0;
    for (i, ty) in ty.params.iter().enumerate() {
        let lo = 2 * i;
        if packed != lo {
            let _ = writeln!(t, "    fp[{packed}] = fp[{lo}];");
        }
        packed += 1;
        if *ty == ValType::V128 {
            if packed != lo + 1 {
                let _ = writeln!(t, "    fp[{packed}] = fp[{}];", lo + 1);
            }
            packed += 1;
        }
    }
    let _ = writeln!(t, "    uint64_t rc = {import}(c, mem);");
    if !ty.results.is_empty() {
        t.push_str("    if (rc == RL_OK) {\n");
        let mut packed =
            ty.results.len() + ty.results.iter().filter(|ty| **ty == ValType::V128).count();
        for (i, ty) in ty.results.iter().enumerate().rev() {
            let hi = 2 * i + 1;
            if *ty == ValType::V128 {
                packed -= 1;
                if packed != hi {
                    let _ = writeln!(t, "        fp[{hi}] = fp[{packed}];");
                }
            } else {
                let _ = writeln!(t, "        fp[{hi}] = 0;");
            }
            packed -= 1;
            let lo = 2 * i;
            if packed != lo {
                let _ = writeln!(t, "        fp[{lo}] = fp[{packed}];");
            }
        }
        t.push_str("    }\n");
    }
    t.push_str("    return rc;\n}\n\n");
}

fn thunk(
    t: &mut String,
    m: &Module,
    prefix: &str,
    s: &Site,
    names: &[String],
    frame: &dyn Fn(u32) -> u64,
    stride: usize,
) {
    let name = thunk_name(prefix, s.pc);
    let pc = s.pc;
    let k = s.shift;
    let _ = writeln!(t, "RL_LIFTED({name})\n{{\n    uint64_t *fp = c->fp;");
    let callee = match s.callee {
        Callee::Func(f) => {
            let _ = writeln!(
                t,
                "    if (RL_UNLIKELY(c->depth >= c->depth_max || fp + {k} + {} > c->fp_hi))\n        return rl_wasm_trap(c, mem, RL_WASM_TRAP_STACK, UINT64_C({pc:#x}));",
                frame(f)
            );
            names[f as usize].clone()
        }
        Callee::Indirect { table, ty } => {
            let n = m.types[ty as usize].params.len() * stride;
            let id = type_id(&m.types[ty as usize]);
            let _ = writeln!(
                t,
                "    uint32_t i = (uint32_t)fp[{}];\n    rl_wasm_table *tb = &c->tables[{table}];\n    if (RL_UNLIKELY(i >= tb->size))\n        return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNDEFINED_ELEMENT, UINT64_C({pc:#x}));\n    rl_wasm_elem *e = &tb->e[i];\n    if (RL_UNLIKELY(!e->fn))\n        return rl_wasm_trap(c, mem, RL_WASM_TRAP_UNINITIALIZED_ELEMENT, UINT64_C({pc:#x}));\n    if (RL_UNLIKELY(e->type != UINT64_C({id:#x})))\n        return rl_wasm_trap(c, mem, RL_WASM_TRAP_SIGNATURE, UINT64_C({pc:#x}));\n    if (RL_UNLIKELY(c->depth >= c->depth_max || fp + {k} + e->frame > c->fp_hi))\n        return rl_wasm_trap(c, mem, RL_WASM_TRAP_STACK, UINT64_C({pc:#x}));",
                u64::from(k) + n as u64
            );
            "e->fn".into()
        }
    };
    let _ = writeln!(
        t,
        "    c->depth++;\n    c->fp = fp + {k};\n    uint64_t r = {callee}(c, mem);\n    c->fp = fp;\n    c->depth--;\n    return r;\n}}\n"
    );
    let _ = thunk_addr;
}

fn data(t: &mut String, m: &Module) {
    for (si, d) in m.data.iter().enumerate() {
        let _ = writeln!(
            t,
            "static const uint8_t seg{si}[{}] =",
            d.bytes.len().max(1)
        );
        if d.bytes.is_empty() {
            t.push_str("\"\"");
        }
        for chunk in d.bytes.chunks(512) {
            t.push('"');
            for b in chunk {
                let _ = write!(t, "\\{b:03o}");
            }
            t.push_str("\"\n");
        }
        t.push_str(";\n");
    }
    let names: Vec<String> = (0..m.data.len()).map(|i| format!("seg{i}")).collect();
    let lens: Vec<String> = m.data.iter().map(|d| d.bytes.len().to_string()).collect();
    let _ = writeln!(
        t,
        "static const uint8_t *const data_seg[{}] = {{{}}};\nstatic const uint32_t data_len[{}] = {{{}}};\n",
        m.data.len().max(1),
        if names.is_empty() {
            "0".into()
        } else {
            names.join(", ")
        },
        m.data.len().max(1),
        if lens.is_empty() {
            "0".into()
        } else {
            lens.join(", ")
        }
    );
}

fn elems(t: &mut String, m: &Module) {
    for (si, e) in m.elems.iter().enumerate() {
        let mut line = String::new();
        for (k, it) in e.items.iter().enumerate() {
            let v = match it {
                ConstExpr::RefFunc(f) => u64::from(*f) + 1,
                _ => 0,
            };
            let _ = write!(line, "{v},");
            if k % 32 == 31 {
                line.push('\n');
            }
        }
        if e.items.is_empty() {
            line.push('0');
        }
        let _ = writeln!(
            t,
            "static const uint64_t elem{si}[{}] = {{{line}}};",
            e.items.len().max(1)
        );
    }
    let names: Vec<String> = (0..m.elems.len()).map(|i| format!("elem{i}")).collect();
    let lens: Vec<String> = m.elems.iter().map(|e| e.items.len().to_string()).collect();
    let _ = writeln!(
        t,
        "static const uint64_t *const elem_seg[{}] = {{{}}};\nstatic const uint32_t elem_len[{}] = {{{}}};\n",
        m.elems.len().max(1),
        if names.is_empty() {
            "0".into()
        } else {
            names.join(", ")
        },
        m.elems.len().max(1),
        if lens.is_empty() {
            "0".into()
        } else {
            lens.join(", ")
        }
    );
}

fn instantiate(t: &mut String, m: &Module, prefix: &str) {
    data(t, m);
    elems(t, m);
    let ng = m.global_types().len();
    let gi = ng - m.globals.len();
    let _ = writeln!(
        t,
        "static int {prefix}_instantiate(rl_ctx *c, uint8_t *mem)\n{{\n    (void)mem;"
    );
    for (i, g) in m.globals.iter().enumerate() {
        let _ = writeln!(t, "    c->g[{}] = {};", gi + i, konst(&g.init));
        if g.ty == ValType::V128 {
            let hi = match g.init {
                ConstExpr::V128(v) => format!("UINT64_C({:#x})", (v >> 64) as u64),
                ConstExpr::Global(j) => format!("c->g[{}]", ng + j as usize),
                _ => unreachable!("validated v128 global initializer"),
            };
            let _ = writeln!(t, "    c->g[{}] = {hi};", ng + gi + i);
        }
    }
    for (si, e) in m.elems.iter().enumerate() {
        let ElemMode::Active { table, offset } = e.mode else {
            if e.mode == ElemMode::Declared {
                let _ = writeln!(t, "    c->elem_dropped[{si}] = 1;");
            }
            continue;
        };
        let n = e.items.len();
        let _ = writeln!(
            t,
            "    {{\n        uint64_t off = (uint32_t){};\n        rl_wasm_table *tb = &c->tables[{table}];\n        if (off + {n} > tb->size)\n            return rl_wasm_trap(c, mem, RL_WASM_TRAP_TABLE, {si});",
            konst(&offset)
        );
        for (k, it) in e.items.iter().enumerate() {
            let v = match it {
                ConstExpr::RefFunc(f) => format!("UINT64_C({})", u64::from(*f) + 1),
                other => konst(other),
            };
            let _ = writeln!(t, "        rl_wasm_set_elem(c, tb, off + {k}, {v});");
        }
        let _ = writeln!(t, "        c->elem_dropped[{si}] = 1;");
        t.push_str("    }\n");
    }
    for (si, d) in m.data.iter().enumerate() {
        let DataMode::Active { offset, .. } = d.mode else {
            continue;
        };
        let n = d.bytes.len();
        let _ = writeln!(
            t,
            "    {{\n        uint64_t off = (uint32_t){};\n        if (off + {n} > rl_wasm_size(c))\n            return rl_wasm_trap(c, mem, RL_WASM_TRAP_MEMORY, {si});\n        memcpy(mem + off, seg{si}, {n});\n        c->dropped[{si}] = 1;\n    }}",
            konst(&offset)
        );
    }
    t.push_str("    return RL_OK;\n}\n\n");
}

fn exports(t: &mut String, m: &Module, prefix: &str, stride: usize) {
    let _ = writeln!(
        t,
        "static const rl_wasm_export exports[{}] = {{",
        m.exports.len().max(1)
    );
    for e in &m.exports {
        let kind = match e.kind {
            ExportKind::Func => "RL_WASM_FUNC",
            ExportKind::Table => "RL_WASM_TABLE",
            ExportKind::Memory => "RL_WASM_MEMORY",
            ExportKind::Global => "RL_WASM_GLOBAL",
        };
        let _ = writeln!(t, "    {{{}, {kind}, {}}},", str_lit(&e.name), e.index);
    }
    if m.exports.is_empty() {
        t.push_str("    {0, 0, 0},\n");
    }
    t.push_str("};\n");
    let _ = writeln!(
        t,
        "static const rl_wasm_import imports[{}] = {{",
        m.imports.len().max(1)
    );
    let mut gi = 0;
    let mut ti = 0;
    for i in &m.imports {
        let (kind, idx, a, b) = match i.kind {
            ImportKind::Func(ty) => ("RL_WASM_FUNC", 0, type_id(&m.types[ty as usize]), 0),
            ImportKind::Global(_) => {
                gi += 1;
                ("RL_WASM_GLOBAL", gi - 1, 0, 0)
            }
            ImportKind::Table(tt) => {
                ti += 1;
                (
                    "RL_WASM_TABLE",
                    ti - 1,
                    tt.min,
                    tt.max.unwrap_or(u64::from(u32::MAX)),
                )
            }
            ImportKind::Memory(mt) => ("RL_WASM_MEMORY", 0, mt.min, mt.max.unwrap_or(65536)),
        };
        let _ = writeln!(
            t,
            "    {{{}, {}, {kind}, {idx}, UINT64_C({a:#x}), UINT64_C({b:#x})}},",
            str_lit(&i.module),
            str_lit(&i.name)
        );
    }
    if m.imports.is_empty() {
        t.push_str("    {0, 0, 0, 0, 0, 0},\n");
    }
    t.push_str("};\n");
    let tables = m.table_types();
    let _ = writeln!(
        t,
        "static const uint32_t table_lim[{}][2] = {{",
        tables.len().max(1)
    );
    for tb in &tables {
        let _ = writeln!(
            t,
            "    {{{}, {}}},",
            tb.min,
            tb.max.unwrap_or(u64::from(u32::MAX))
        );
    }
    if tables.is_empty() {
        t.push_str("    {0, 0},\n");
    }
    t.push_str("};\n");
    let mems = m.memory_types();
    let (has, min, max, shared) = match mems.first() {
        Some(mt) => (1, mt.min, mt.max.unwrap_or(65536), u8::from(mt.shared)),
        None => (0, 0, 0, 0),
    };
    let total = m.imported_funcs() as usize + m.funcs.len();
    let start = m.start.map_or(-1i64, i64::from);
    let wide = if stride == 2 { "func_wide" } else { "NULL" };
    let _ = writeln!(
        t,
        "const rl_wasm_module {prefix}_module = {{\n    .nfuncs = {total},\n    .funcs = funcs,\n    .func_type = func_type,\n    .func_frame = func_frame,\n    .func_arity = func_arity,\n    .func_wide = {wide},\n    .nglobals = {},\n    .ntables = {},\n    .table_lim = table_lim,\n    .has_memory = {has},\n    .mem_min = {min},\n    .mem_max = {max},\n    .mem_shared = {shared},\n    .ndata = {},\n    .data = data_seg,\n    .data_len = data_len,\n    .nelems = {},\n    .elem = elem_seg,\n    .elem_len = elem_len,\n    .nexports = {},\n    .exports = exports,\n    .nimports = {},\n    .imports = imports,\n    .start = {start},\n    .instantiate = {prefix}_instantiate,\n}};",
        m.global_types().len(),
        tables.len(),
        m.data.len(),
        m.elems.len(),
        m.exports.len(),
        m.imports.len()
    );
}
