//! The spec testsuite's core files through the lifter: every module of a
//! `.wast` file (as wast2json writes it into `RELIFT_WASM_SPEC/<name>/`) is
//! lifted, emitted, built with the wasm layer and a generated `main` that
//! runs the module's `assert_return`, `assert_trap`, `assert_exhaustion` and
//! action commands, and the results are counted per file. `RELIFT_WASM_FILES`
//! picks the files (comma separated); `RELIFT_WASM_TABLE` names a file the
//! pass/fail table is written to. Files in [`MUST_PASS`] fail the test on any
//! failing command. Skipped with a note without `RELIFT_WASM_SPEC`.

mod support;

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use relift_wasm_formats::{ExportKind, ImportKind, Module};
use serde_json::Value;

const DEFAULT_FILES: &str = "i32,i64,f32,f64,conversions,block,loop,br_table,call_indirect,memory,threads-atomic,threads-memory,memory_init";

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
fn main_c(m: &Module, cmds: &[&Value]) -> (String, usize, usize) {
    let mut t = String::from(
        "#include <stdio.h>\n#include <string.h>\n#include <wasm.h>\nextern const rl_wasm_module m_module;\n",
    );
    let mut stubs = std::collections::BTreeSet::new();
    for i in &m.imports {
        if let ImportKind::Func(_) = i.kind
            && i.module != "wasi_snapshot_preview1"
        {
            let name = relift_wasm::cgen::import_name(&i.module, &i.name);
            if !stubs.insert(name.clone()) {
                continue;
            }
            if i.module == "spectest" {
                let _ = writeln!(
                    t,
                    "RL_LIFTED({name}) {{ (void)c; (void)mem; return RL_OK; }}"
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
        let args: Option<Vec<(u8, u64)>> = action["args"]
            .as_array()
            .map(|a| a.iter().map(value_bits).collect())
            .unwrap_or(Some(Vec::new()));
        let exps: Option<Vec<(u8, u64)>> = if kind == 1 {
            Some(Vec::new())
        } else {
            c["expected"]
                .as_array()
                .map(|a| a.iter().map(value_bits).collect())
                .unwrap_or(Some(Vec::new()))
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
    let mut gi = 0;
    let mut inits = String::new();
    for i in &m.imports {
        if let ImportKind::Global(g) = i.kind {
            let v: u64 = match (i.name.as_str(), g.ty) {
                (_, relift_wasm_formats::ValType::F32) => u64::from(666.6f32.to_bits()),
                (_, relift_wasm_formats::ValType::F64) => 666.6f64.to_bits(),
                _ => 666,
            };
            let _ = writeln!(inits, "    c->g[{gi}] = UINT64_C({v:#x});");
            gi += 1;
        }
    }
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

int main(void)
{{
    uint8_t *mem;
    rl_ctx *c = {new_ctx};
    if (!c) {{ printf("BROKEN new\n"); return 1; }}
{inits}    int t = rl_wasm_instantiate(c, mem);
    if (t) {{ printf("BROKEN instantiate %s\n", rl_wasm_trap_message((uint32_t)t)); return 1; }}
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {{
        const cmd *k = &cmds[i];
        if (k->kind < 0)
            continue;
        uint64_t r[{MAX_VALS}] = {{0}};
        if (k->kind == 3) {{
            uint64_t v = c->g[k->idx];
            int ok = k->ek[0] ? nan_ok(k->ek[0], v) : v == k->e[0];
            printf("%s %d get %#llx\n", ok ? "ok" : "FAIL", k->line, (unsigned long long)v);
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
        for (unsigned j = 0; j < k->ne; j++) {{
            uint64_t want = k->e[j];
            uint64_t got = r[j];
            if (k->ek[j])
                ok &= nan_ok(k->ek[j], got);
            else if (want >> 32 == 0 && got >> 32 == 0)
                ok &= got == want;
            else
                ok &= got == want;
        }}
        if (ok)
            printf("ok %d\n", k->line);
        else
            printf("FAIL %d got %#llx want %#llx\n", k->line, (unsigned long long)r[0], (unsigned long long)k->e[0]);
    }}
    return 0;
}}
"#
    );
    (t, skipped, n)
}

fn run_module(dir: &Path, wasm: &[u8], cmds: &[&Value], tally: &Mutex<Tally>, file: &str) {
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
    let (main, skipped, n) = main_c(&m, cmds);
    tally.lock().unwrap_or_else(|e| e.into_inner()).skip += skipped;
    let exe = match std::panic::catch_unwind(|| support::build(dir, &built, &main)) {
        Ok(e) => e,
        Err(_) => return fail_all(format!("{file}: C did not compile ({})", dir.display()), n),
    };
    let out = relift_proc::command(&exe).output().expect("runs");
    let text = String::from_utf8_lossy(&out.stdout).to_string();
    let mut t = tally.lock().unwrap_or_else(|e| e.into_inner());
    let (mut pass, mut fail) = (0, 0);
    for l in text.lines() {
        if l.starts_with("ok ") {
            pass += 1;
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
    t.pass += pass;
    t.fail += fail;
    let _ = std::fs::remove_dir_all(dir);
}

fn run_file(spec: &Path, name: &str, scratch: &Path) -> Tally {
    let folder = spec.join(name);
    let text =
        std::fs::read_to_string(folder.join(format!("{name}.json"))).expect("reads the json");
    let doc: Value = serde_json::from_str(&text).expect("parses the json");
    let cmds = doc["commands"].as_array().expect("commands");
    let mut groups: Vec<(PathBuf, Vec<&Value>)> = Vec::new();
    let tally = Mutex::new(Tally::default());
    for c in cmds {
        match c["type"].as_str() {
            Some("module") => {
                let f = c["filename"].as_str().unwrap_or("");
                groups.push((folder.join(f), Vec::new()));
            }
            Some("assert_return" | "assert_trap" | "assert_exhaustion" | "action") => {
                match groups.last_mut() {
                    Some(g) => g.1.push(c),
                    None => tally.lock().unwrap_or_else(|e| e.into_inner()).skip += 1,
                }
            }
            Some("assert_uninstantiable" | "assert_unlinkable" | "register") => {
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
                    let Some((wasm, cmds)) = groups.get(i) else {
                        break;
                    };
                    let bytes = std::fs::read(wasm).expect("reads the module");
                    let dir = scratch.join(format!("{name}-{i}"));
                    let _ = std::fs::create_dir_all(&dir);
                    run_module(&dir, &bytes, cmds, &tally, name);
                }
            });
        }
    });
    tally.into_inner().unwrap_or_else(|e| e.into_inner())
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
    for name in MUST_PASS {
        if let Some(t) = results.get(*name) {
            assert_eq!(t.fail, 0, "{name}: {:?}", t.notes);
        }
    }
    assert!(p > 0, "nothing passed");
}
