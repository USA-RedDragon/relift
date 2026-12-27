//! The spec testsuite's core files through the lifter: every module of a
//! `.wast` file (as wast2json writes it into `RELIFT_WASM_SPEC/<name>/`) is
//! lifted, emitted, built with the wasm layer and a generated `main` that
//! runs the module's `assert_return`, `assert_trap`, `assert_exhaustion` and
//! action commands, and the results are counted per file. `RELIFT_WASM_FILES`
//! picks the files (comma separated); `RELIFT_WASM_TABLE` names a file the
//! pass/fail table is written to. Files in [`MUST_PASS`] fail the test on any
//! failing command. Skipped with a note without `RELIFT_WASM_SPEC`.

mod support;

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_wasm_formats::{ExportKind, ImportKind, Module};
use serde_json::Value;

const DEFAULT_FILES: &str = "i32,i64,f32,f64,conversions,block,loop,br_table,call_indirect,memory,threads-atomic,threads-memory,memory_init,bulk,table_init,table_copy,imports,threads-imports";

/// Files whose every command must pass.
const MUST_PASS: &[&str] = &[
    "i32",
    "i64",
    "f32",
    "f64",
    "conversions",
    "block",
    "loop",
    "br_table",
    "call_indirect",
    "memory",
    "threads-atomic",
    "threads-memory",
    "memory_init",
    "bulk",
    "table_init",
    "table_copy",
    "imports",
    "threads-imports",
];

const MAX_VALS: usize = 16;

#[derive(Default, Clone, Debug)]
struct Tally {
    pass: usize,
    fail: usize,
    skip: usize,
    modules: usize,
    broken: usize,
    notes: Vec<String>,
    simd: BTreeSet<String>,
}

fn value_bits(v: &Value) -> Option<(u8, u64)> {
    let ty = v["type"].as_str()?;
    let s = v["value"].as_str();
    let parse = |s: Option<&str>| s.and_then(|s| s.parse::<u64>().ok());
    match ty {
        "i32" => Some((0, parse(s)? & 0xffff_ffff)),
        "i64" => Some((0, parse(s)?)),
        "f32" | "f64" => {
            let wide = ty == "f64";
            match s? {
                "nan:canonical" => Some((if wide { 3 } else { 1 }, 0)),
                "nan:arithmetic" => Some((if wide { 4 } else { 2 }, 0)),
                x => Some((
                    0,
                    x.parse::<u64>().ok()? & if wide { u64::MAX } else { 0xffff_ffff },
                )),
            }
        }
        _ => None,
    }
}

fn values(v: &Value) -> Option<Vec<(u8, u64)>> {
    let Some(items) = v.as_array() else {
        return Some(Vec::new());
    };
    let mut out = Vec::new();
    for item in items {
        if item["type"] != "v128" {
            out.push(value_bits(item)?);
            continue;
        }
        let (width, float) = match item["lane_type"].as_str()? {
            "i8" => (8, false),
            "i16" => (16, false),
            "i32" => (32, false),
            "i64" => (64, false),
            "f32" => (32, true),
            "f64" => (64, true),
            _ => return None,
        };
        let lanes = item["value"].as_array()?;
        if lanes.len() != 128 / width {
            return None;
        }
        for half in lanes.chunks_exact(64 / width) {
            let mut bits = 0;
            let mut kind = 0;
            for (i, lane) in half.iter().enumerate() {
                match lane.as_str()? {
                    "nan:canonical" if float => kind |= 1 << (i * 2),
                    "nan:arithmetic" if float => kind |= 2 << (i * 2),
                    value => bits |= value.parse::<u64>().ok()? << (i * width),
                }
            }
            if kind != 0 {
                kind = if width == 32 { 16 | kind } else { kind + 2 };
            }
            out.push((kind, bits));
        }
    }
    Some(out)
}

fn export(m: &Module, name: &str, kind: ExportKind) -> Option<u32> {
    m.exports
        .iter()
        .find(|e| e.name == name && e.kind == kind)
        .map(|e| e.index)
}

fn c_str(s: &str) -> String {
    let mut o = String::from("\"");
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || b == b' ' {
            o.push(b as char);
        } else {
            let _ = write!(o, "\\{b:03o}");
        }
    }
    o.push('"');
    o
}

/// The `main` that runs `cmds` against module `m`, and how many commands
/// it had to skip.
/// The C of spectest function `name` (the reference interpreter's host
/// module): each prints its arguments as the reference interpreter does.
fn spectest_fn(name: &str) -> Option<&'static str> {
    Some(match name {
        "print" => "",
        "print_i32" => "printf(\"%d : i32\\n\", (int32_t)c->fp[0]);",
        "print_i64" => "printf(\"%lld : i64\\n\", (long long)c->fp[0]);",
        "print_f32" => "printf(\"%g : f32\\n\", (double)rl_wasm_f((uint32_t)c->fp[0]));",
        "print_f64" => "printf(\"%g : f64\\n\", rl_wasm_d(c->fp[0]));",
        "print_i32_f32" => {
            "printf(\"%d : i32\\n%g : f32\\n\", (int32_t)c->fp[0], (double)rl_wasm_f((uint32_t)c->fp[1]));"
        }
        "print_f64_f64" => {
            "printf(\"%g : f64\\n%g : f64\\n\", rl_wasm_d(c->fp[0]), rl_wasm_d(c->fp[1]));"
        }
        _ => return None,
    })
}

/// The modules a script registered before a module, by the name it
/// registered them as: their prefix in the program and their parse.
type Registered<'a> = [(String, String, Module)];

fn main_c(m: &Module, regs: &Registered<'_>, cmds: &[&Value]) -> (String, usize, usize) {
    let mut t = String::from(
        "#include <stdio.h>\n#include <string.h>\n#include <wasm.h>\nextern const rl_wasm_module m_module;\n",
    );
    for (_, prefix, _) in regs {
        let _ = writeln!(
            t,
            "extern const rl_wasm_module {prefix}_module;\nstatic rl_ctx *{prefix}_c;\nstatic uint8_t *{prefix}_mem;"
        );
    }
    let mut stubs = std::collections::BTreeSet::new();
    let imports = std::iter::once(m)
        .chain(regs.iter().map(|r| &r.2))
        .flat_map(|x| x.imports.iter());
    for i in imports {
        if let ImportKind::Func(_) = i.kind
            && i.module != "wasi_snapshot_preview1"
        {
            let name = relift_wasm::cgen::import_name(&i.module, &i.name);
            if !stubs.insert(name.clone()) {
                continue;
            }
            let reg = regs.iter().find(|r| r.0 == i.module);
            let forward = reg.and_then(|(_, prefix, rm)| {
                export(rm, &i.name, ExportKind::Func).map(|ix| (prefix, ix))
            });
            if i.module == "spectest"
                && let Some(body) = spectest_fn(&i.name)
            {
                let _ = writeln!(
                    t,
                    "RL_LIFTED({name}) {{ (void)mem; {body} fflush(stdout); return RL_OK; }}"
                );
            } else if let Some((prefix, ix)) = forward {
                let _ = writeln!(
                    t,
                    "RL_LIFTED({name}) {{ int t_ = rl_wasm_call({prefix}_c, {prefix}_mem, {ix}u, c->fp, c->fp); return t_ ? (uint64_t)rl_wasm_trap(c, mem, (uint32_t)t_, 0) : RL_OK; }}"
                );
            } else {
                let _ = writeln!(
                    t,
                    "RL_LIFTED({name}) {{ return (uint64_t)rl_wasm_trap(c, mem, RL_WASM_TRAP_UNSUPPORTED, 0); }}"
                );
            }
        }
    }
    let _ = writeln!(
        t,
        "typedef struct {{ int kind, line; int64_t idx; unsigned na, ne; uint64_t a[{MAX_VALS}]; uint8_t ek[{MAX_VALS}]; uint64_t e[{MAX_VALS}]; const char *text; }} cmd;\nstatic const cmd cmds[] = {{"
    );
    let mut skipped = 0;
    let mut n = 0;
    for c in cmds {
        let ty = c["type"].as_str().unwrap_or("");
        let line = c["line"].as_i64().unwrap_or(0);
        let action = &c["action"];
        if action["module"].is_string() {
            skipped += 1;
            continue;
        }
        let field = action["field"].as_str().unwrap_or("");
        let get = action["type"].as_str() == Some("get");
        let kind = match (ty, get) {
            ("assert_return", false) => 0,
            ("assert_return", true) => 3,
            ("assert_trap" | "assert_exhaustion", _) => 1,
            ("action", false) => 2,
            _ => {
                skipped += 1;
                continue;
            }
        };
        let idx = if get {
            export(m, field, ExportKind::Global)
        } else {
            export(m, field, ExportKind::Func)
        };
        let args = values(&action["args"]);
        let exps = if kind == 1 {
            Some(Vec::new())
        } else {
            values(&c["expected"])
        };
        let (Some(idx), Some(args), Some(exps)) = (idx, args, exps) else {
            skipped += 1;
            continue;
        };
        if args.len() > MAX_VALS || exps.len() > MAX_VALS {
            skipped += 1;
            continue;
        }
        let list = |v: &[u64]| -> String {
            if v.is_empty() {
                "0".into()
            } else {
                v.iter()
                    .map(|x| format!("UINT64_C({x:#x})"))
                    .collect::<Vec<_>>()
                    .join(",")
            }
        };
        let a: Vec<u64> = args.iter().map(|x| x.1).collect();
        let e: Vec<u64> = exps.iter().map(|x| x.1).collect();
        let ek: Vec<String> = exps.iter().map(|x| x.0.to_string()).collect();
        let text = c["text"].as_str().unwrap_or("");
        let _ = writeln!(
            t,
            "    {{{kind}, {line}, {idx}, {}, {}, {{{}}}, {{{}}}, {{{}}}, {}}},",
            a.len(),
            e.len(),
            list(&a),
            if ek.is_empty() {
                "0".into()
            } else {
                ek.join(",")
            },
            list(&e),
            c_str(text)
        );
        n += 1;
    }
    if n == 0 {
        t.push_str("    {-1, 0, 0, 0, 0, {0}, {0}, {0}, \"\"},\n");
    }
    t.push_str("};\n");
    let spectest_memory = m
        .imports
        .iter()
        .any(|i| i.module == "spectest" && matches!(i.kind, ImportKind::Memory(_)));
    let new_ctx = if spectest_memory {
        "rl_wasm_new_import(&m_module, 1, 2, &mem)"
    } else {
        "rl_wasm_new(&m_module, &mem)"
    };
    let mut inits = String::new();
    for (_, prefix, rm) in regs {
        let new = if rm
            .imports
            .iter()
            .any(|i| i.module == "spectest" && matches!(i.kind, ImportKind::Memory(_)))
        {
            format!("rl_wasm_new_import(&{prefix}_module, 1, 2, &{prefix}_mem)")
        } else {
            format!("rl_wasm_new(&{prefix}_module, &{prefix}_mem)")
        };
        let _ = writeln!(
            inits,
            "    {prefix}_c = {new};\n    if (!{prefix}_c) {{ printf(\"BROKEN new {prefix}\\n\"); return 1; }}\n{}    if (rl_wasm_instantiate({prefix}_c, {prefix}_mem)) {{ printf(\"BROKEN instantiate {prefix}\\n\"); return 1; }}",
            spectest_globals(rm, &format!("{prefix}_c"))
        );
    }
    inits.push_str(
        "    rl_ctx *c = NEWCTX;\n    if (!c) { printf(\"BROKEN new\\n\"); return 1; }\n",
    );
    inits.push_str(&spectest_globals(m, "c"));
    let _ = write!(
        t,
        r#"
static int nan_ok(uint8_t k, uint64_t v)
{{
    switch (k) {{
    case 1: return (v & 0x7fffffffu) == 0x7fc00000u;
    case 2: return (v & 0x7fc00000u) == 0x7fc00000u;
    case 3: return (v & 0x7fffffffffffffffull) == 0x7ff8000000000000ull;
    case 4: return (v & 0x7ff8000000000000ull) == 0x7ff8000000000000ull;
    default: return 0;
    }}
}}

static int matches(uint8_t k, uint64_t got, uint64_t want)
{{
    if (!(k & 16))
        return k ? nan_ok(k, got) : got == want;
    for (unsigned i = 0; i < 2; i++) {{
        uint8_t lane = (k >> (i * 2)) & 3;
        uint32_t a = (uint32_t)(got >> (i * 32));
        uint32_t b = (uint32_t)(want >> (i * 32));
        if (!(lane ? nan_ok(lane, a) : a == b))
            return 0;
    }}
    return 1;
}}

int main(void)
{{
    uint8_t *mem;
{inits}    int t = rl_wasm_instantiate(c, mem);
    if (t) {{ printf("BROKEN instantiate %s\n", rl_wasm_trap_message((uint32_t)t)); return 1; }}
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {{
        const cmd *k = &cmds[i];
        if (k->kind < 0)
            continue;
        uint64_t r[{MAX_VALS}] = {{0}};
        if (k->kind == 3) {{
            int ok = matches(k->ek[0], c->g[k->idx], k->e[0]);
            if (k->ne == 2)
                ok &= matches(k->ek[1], c->g[m_module.nglobals + k->idx], k->e[1]);
            printf("%s %d get %#llx\n", ok ? "ok" : "FAIL", k->line, (unsigned long long)c->g[k->idx]);
            continue;
        }}
        t = rl_wasm_call(c, mem, (uint32_t)k->idx, k->a, r);
        if (k->kind == 1) {{
            const char *msg = t ? rl_wasm_trap_message((uint32_t)t) : "no trap";
            int ok = t && strncmp(k->text, msg, strlen(msg)) == 0;
            printf("%s %d trap %s / %s\n", ok ? "ok" : "FAIL", k->line, msg, k->text);
            continue;
        }}
        if (t) {{
            printf("FAIL %d trapped %s at %#llx\n", k->line, rl_wasm_trap_message((uint32_t)t), (unsigned long long)c->trap_pc);
            continue;
        }}
        int ok = 1;
        for (unsigned j = 0; j < k->ne; j++)
            ok &= matches(k->ek[j], r[j], k->e[j]);
        if (ok)
            printf("ok %d\n", k->line);
        else
            printf("FAIL %d got %#llx want %#llx\n", k->line, (unsigned long long)r[0], (unsigned long long)k->e[0]);
    }}
    return 0;
}}
"#
    );
    (t.replace("NEWCTX", new_ctx), skipped, n)
}

/// Sets the spectest globals module `m` imports in context `c`.
fn spectest_globals(m: &Module, c: &str) -> String {
    let mut out = String::new();
    let mut gi = 0;
    for i in &m.imports {
        if let ImportKind::Global(g) = i.kind {
            let v: u64 = match g.ty {
                relift_wasm_formats::ValType::F32 => u64::from(666.6f32.to_bits()),
                relift_wasm_formats::ValType::F64 => 666.6f64.to_bits(),
                _ => 666,
            };
            let _ = writeln!(out, "    {c}->g[{gi}] = UINT64_C({v:#x});");
            gi += 1;
        }
    }
    out
}

fn simd_coverage_seed() -> BTreeSet<&'static str> {
    macro_rules! include_simd {
        (simd, $op:ident, $set:ident) => {{
            $set.insert(stringify!($op));
        }};
        ($other:ident, $op:ident, $set:ident) => {};
    }
    macro_rules! roster {
        ($( @$proposal:ident $op:ident $({ $($arg:ident: $ty:ty),* })? => $visit:ident ($($ann:tt)*) )*) => {{
            let mut out = BTreeSet::new();
            $(include_simd!($proposal, $op, out);)*
            out
        }};
    }
    wasmparser::for_each_operator!(roster)
}

fn collect_simd(covered: &mut BTreeSet<String>, bytes: &[u8], m: &Module, func: u32) {
    use wasmparser::{BinaryReader, Operator as O, OperatorsReader};
    let Some(i) = func.checked_sub(m.imported_funcs()) else {
        return;
    };
    let range = m.funcs[i as usize].body.ops.clone();
    let mut ops = OperatorsReader::new(BinaryReader::new(&bytes[range], 0));
    let roster = simd_coverage_seed();
    while let Ok(op) = ops.read() {
        if matches!(
            op,
            O::If { .. }
                | O::Loop { .. }
                | O::Block { .. }
                | O::Else
                | O::End
                | O::Br { .. }
                | O::BrIf { .. }
                | O::BrTable { .. }
                | O::Return
                | O::Call { .. }
                | O::CallIndirect { .. }
                | O::Unreachable
        ) {
            break;
        }
        let dbg = format!("{op:?}");
        let name = dbg.split([' ', '{']).next().unwrap_or("");
        if roster.contains(name) {
            covered.insert(name.to_string());
        }
    }
}

fn run_module(
    dir: &Path,
    wasm: &[u8],
    regs: &[(String, PathBuf)],
    cmds: &[&Value],
    tally: &Mutex<Tally>,
    file: &str,
) {
    let fail_all = |note: String, n: usize| {
        let mut t = tally.lock().unwrap_or_else(|e| e.into_inner());
        t.broken += 1;
        t.fail += n;
        t.notes.push(note);
    };
    let counted: usize = cmds
        .iter()
        .filter(|c| {
            matches!(
                c["type"].as_str(),
                Some("assert_return" | "assert_trap" | "assert_exhaustion" | "action")
            )
        })
        .count();
    let m = match relift_wasm_formats::parse(wasm) {
        Ok(m) => m,
        Err(e) => return fail_all(format!("{file}: parse {e:?}"), counted),
    };
    let built = match relift_wasm::build(wasm, "m") {
        Ok(b) => b,
        Err(e) => return fail_all(format!("{file}: lift {e}"), counted),
    };
    {
        let mut t = tally.lock().unwrap_or_else(|e| e.into_inner());
        t.modules += 1;
        for (pc, why) in built.failed.iter().take(3) {
            t.notes
                .push(format!("{file}: not lifted at {pc:#x}: {why}"));
        }
    }
    let mut reg_mods = Vec::new();
    let mut reg_built = Vec::new();
    for (k, (name, path)) in regs.iter().enumerate() {
        if !m.imports.iter().any(|i| &i.module == name) {
            continue;
        }
        let bytes = std::fs::read(path).expect("reads the registered module");
        let prefix = format!("r{k}");
        let (Ok(rm), Ok(rb)) = (
            relift_wasm_formats::parse(&bytes),
            relift_wasm::build(&bytes, &prefix),
        ) else {
            return fail_all(format!("{file}: registered {name} does not lift"), counted);
        };
        reg_mods.push((name.clone(), prefix.clone(), rm));
        reg_built.push((prefix, rb));
    }
    let (main, skipped, n) = main_c(&m, &reg_mods, cmds);
    tally.lock().unwrap_or_else(|e| e.into_inner()).skip += skipped;
    let extra: Vec<(&str, &relift_wasm::Built)> =
        reg_built.iter().map(|(p, b)| (p.as_str(), b)).collect();
    let exe = match std::panic::catch_unwind(|| {
        if extra.is_empty() {
            support::build(dir, &built, &main)
        } else {
            support::build_with(dir, &built, &extra, &main)
        }
    }) {
        Ok(e) => e,
        Err(_) => return fail_all(format!("{file}: C did not compile ({})", dir.display()), n),
    };
    let out = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&out.stdout).to_string();
    let mut t = tally.lock().unwrap_or_else(|e| e.into_inner());
    let (mut pass, mut fail) = (0, 0);
    let mut passed = BTreeSet::new();
    for l in text.lines() {
        if let Some(ok) = l.strip_prefix("ok ") {
            pass += 1;
            if let Some(line) = ok
                .split_whitespace()
                .next()
                .and_then(|v| v.parse::<i64>().ok())
            {
                passed.insert(line);
            }
        } else if l.starts_with("FAIL") {
            fail += 1;
            if t.notes.len() < 40 {
                t.notes.push(format!("{file}: {l}"));
            }
        } else if l.starts_with("BROKEN") {
            t.notes.push(format!("{file}: {l}"));
        }
    }
    if pass + fail < n {
        t.notes.push(format!(
            "{file}: program ended after {} of {n} commands (status {:?})",
            pass + fail,
            out.status.code()
        ));
        fail = n - pass;
    }
    if file.starts_with("simd_") {
        let mut invocations = BTreeMap::new();
        for cmd in cmds {
            let line = cmd["line"].as_i64().unwrap_or(0);
            let field = cmd["action"]["field"].as_str().unwrap_or("");
            let f = (cmd["type"] == "assert_return" && cmd["action"]["type"] == "invoke")
                .then(|| export(&m, field, ExportKind::Func))
                .flatten();
            invocations
                .entry(line)
                .and_modify(|v| *v = None)
                .or_insert(f);
        }
        for line in passed {
            if let Some(Some(f)) = invocations.get(&line) {
                collect_simd(&mut t.simd, wasm, &m, *f);
            }
        }
    }
    t.pass += pass;
    t.fail += fail;
    let _ = std::fs::remove_dir_all(dir);
}

/// A module of a script: its file, the modules registered before it, and
/// its commands.
type Group<'a> = (PathBuf, Vec<(String, PathBuf)>, Vec<&'a Value>);

fn run_file(spec: &Path, name: &str, scratch: &Path) -> Tally {
    let folder = spec.join(name);
    let text =
        std::fs::read_to_string(folder.join(format!("{name}.json"))).expect("reads the json");
    let doc: Value = serde_json::from_str(&text).expect("parses the json");
    let cmds = doc["commands"].as_array().expect("commands");
    let mut groups: Vec<Group<'_>> = Vec::new();
    let mut regs: Vec<(String, PathBuf)> = Vec::new();
    let tally = Mutex::new(Tally::default());
    for c in cmds {
        match c["type"].as_str() {
            Some("module") => {
                let f = c["filename"].as_str().unwrap_or("");
                groups.push((folder.join(f), regs.clone(), Vec::new()));
            }
            Some("assert_return" | "assert_trap" | "assert_exhaustion" | "action") => {
                match groups.last_mut() {
                    Some(g) => g.2.push(c),
                    None => tally.lock().unwrap_or_else(|e| e.into_inner()).skip += 1,
                }
            }
            Some("register") => match (c["as"].as_str(), groups.last()) {
                (Some(name), Some(g)) if c["name"].is_null() => {
                    regs.retain(|r| r.0 != name);
                    regs.push((name.to_string(), g.0.clone()));
                }
                _ => tally.lock().unwrap_or_else(|e| e.into_inner()).skip += 1,
            },
            Some("assert_uninstantiable" | "assert_unlinkable") => {
                tally.lock().unwrap_or_else(|e| e.into_inner()).skip += 1
            }
            _ => {}
        }
    }
    let next = std::sync::atomic::AtomicUsize::new(0);
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get().min(8));
    std::thread::scope(|s| {
        for _ in 0..threads {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some((wasm, regs, cmds)) = groups.get(i) else {
                        break;
                    };
                    let bytes = std::fs::read(wasm).expect("reads the module");
                    let dir = scratch.join(format!("{name}-{i}"));
                    let _ = std::fs::create_dir_all(&dir);
                    run_module(&dir, &bytes, regs, cmds, &tally, name);
                }
            });
        }
    });
    tally.into_inner().unwrap_or_else(|e| e.into_inner())
}

#[test]
fn vector_splat_runs_as_emitted_c() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let wasm = [
        0, 97, 115, 109, 1, 0, 0, 0, 1, 6, 1, 0x60, 1, 0x7f, 1, 0x7b, 3, 2, 1, 0, 7, 9, 1, 5, b's',
        b'p', b'l', b'a', b't', 0, 0, 10, 8, 1, 6, 0, 0x20, 0, 0xfd, 0x0f, 0x0b,
    ];
    let cmd = serde_json::json!({
        "type": "assert_return", "line": 1,
        "action": {"type": "invoke", "field": "splat", "args": [{"type": "i32", "value": "4294967295"}]},
        "expected": [{"type": "v128", "lane_type": "i64", "value": ["18446744073709551615", "18446744073709551615"]}]
    });
    let tally = Mutex::new(Tally::default());
    run_module(
        &support::scratch("wasm-vector-splat"),
        &wasm,
        &[],
        &[&cmd],
        &tally,
        "splat",
    );
    let tally = tally.into_inner().unwrap_or_else(|e| e.into_inner());
    assert_eq!((tally.pass, tally.fail, tally.skip), (1, 0, 0), "{tally:?}");
}

#[test]
fn untyped_select_preserves_both_vector_words() {
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let wasm = [
        0, 97, 115, 109, 1, 0, 0, 0, 1, 8, 1, 0x60, 3, 0x7b, 0x7b, 0x7f, 1, 0x7b, 3, 2, 1, 0, 7,
        10, 1, 6, b's', b'e', b'l', b'e', b'c', b't', 0, 0, 10, 11, 1, 9, 0, 0x20, 0, 0x20, 1,
        0x20, 2, 0x1b, 0x0b,
    ];
    let one = serde_json::json!({"type": "v128", "lane_type": "i64", "value": ["1", "18446744073709551615"]});
    let two = serde_json::json!({"type": "v128", "lane_type": "i64", "value": ["2", "9223372036854775808"]});
    let yes = serde_json::json!({
        "type": "assert_return", "line": 1,
        "action": {"type": "invoke", "field": "select", "args": [one, two, {"type": "i32", "value": "1"}]},
        "expected": [one]
    });
    let no = serde_json::json!({
        "type": "assert_return", "line": 2,
        "action": {"type": "invoke", "field": "select", "args": [one, two, {"type": "i32", "value": "0"}]},
        "expected": [two]
    });
    let tally = Mutex::new(Tally::default());
    run_module(
        &support::scratch("wasm-vector-select"),
        &wasm,
        &[],
        &[&yes, &no],
        &tally,
        "select",
    );
    let tally = tally.into_inner().unwrap_or_else(|e| e.into_inner());
    assert_eq!((tally.pass, tally.fail, tally.skip), (2, 0, 0), "{tally:?}");
}

#[test]
fn the_spec_core_files_run_as_emitted_c() {
    let Some(spec) = std::env::var_os("RELIFT_WASM_SPEC").map(PathBuf::from) else {
        eprintln!("skipped: RELIFT_WASM_SPEC is not set");
        return;
    };
    if !support::have_clang() {
        eprintln!("skipped: no clang");
        return;
    }
    let files = std::env::var("RELIFT_WASM_FILES").unwrap_or_else(|_| DEFAULT_FILES.into());
    let scratch = support::scratch("wasm-spec");
    let mut table = String::from(
        "| file | modules | pass | fail | skipped | not built |\n|---|---|---|---|---|---|\n",
    );
    let mut results: BTreeMap<String, Tally> = BTreeMap::new();
    for name in files.split(',').filter(|s| !s.is_empty()) {
        let t = run_file(&spec, name, &scratch);
        let _ = writeln!(
            table,
            "| {name} | {} | {} | {} | {} | {} |",
            t.modules, t.pass, t.fail, t.skip, t.broken
        );
        results.insert(name.to_string(), t);
    }
    let (p, f, s): (usize, usize, usize) = results
        .values()
        .fold((0, 0, 0), |a, t| (a.0 + t.pass, a.1 + t.fail, a.2 + t.skip));
    let _ = writeln!(table, "| total | | {p} | {f} | {s} | |");
    eprintln!("{table}");
    for t in results.values() {
        for n in t.notes.iter().take(12) {
            eprintln!("  {n}");
        }
    }
    if let Some(out) = std::env::var_os("RELIFT_WASM_TABLE") {
        relift_cache::write_if_changed(Path::new(&out), table.as_bytes())
            .expect("writes the table");
    }
    let _ = std::fs::remove_dir_all(&scratch);
    for (name, t) in &results {
        if MUST_PASS.contains(&name.as_str()) || name.starts_with("simd_") {
            assert_eq!(t.fail, 0, "{name}: {:?}", t.notes);
        }
    }
    if std::env::var_os("RELIFT_WASM_SIMD_COVERAGE").is_some() {
        let covered: BTreeSet<_> = results
            .values()
            .flat_map(|t| t.simd.iter().map(String::as_str))
            .collect();
        let roster = simd_coverage_seed();
        let missing: Vec<_> = roster.difference(&covered).collect();
        eprintln!("SIMD exercised: {} / {}", covered.len(), roster.len());
        assert!(
            missing.is_empty(),
            "SIMD operators without a passing straight-line case: {missing:?}"
        );
    }
    assert!(p > 0, "nothing passed");
}
