//! The program file: the tables of `relift-jlink` ([`relift_jlink::c`])
//! with the JVM layer's side of them (`relift/jvm/abi.h`, whose frame ABI
//! the Android guest shares), the lifted functions and the adapters jobj
//! calls (`<clinit>`, the no-argument constructor, `Thread.run`), each
//! lifted method's `rl_j_method_info` (name, descriptor, source file and
//! the line table of its debug info, positions in code units), and the
//! `rl_jvm_image` the runtime starts.

use std::fmt::Write as _;

use relift_jlink::c::{self, Code, c_bytes, class_ref};

use crate::frontend::{Android, info_name};
use crate::link::Program;

impl Code for Android {
    fn symbol(&self, id: u32) -> &str {
        &self.names[id as usize]
    }

    fn clinit(&self, name: &str, id: u32) -> String {
        format!(
            "static void {name}(rl_j_env *e) {{ rl_jvm_invoke(e, {}, NULL, 0); }}",
            self.names[id as usize]
        )
    }

    fn init0(&self, name: &str, id: u32) -> String {
        format!(
            "static void {name}(rl_j_env *e, rl_j_ref o) {{ uint32_t a[1] = {{o}}; rl_jvm_invoke(e, {}, a, 1); }}",
            self.names[id as usize]
        )
    }
}

fn c_str(s: &str) -> String {
    c_bytes(s).0
}

/// The `rl_j_method_info` of every lifted method in `lifted`.
pub fn method_infos(p: &Program, lifted: &[u32]) -> String {
    let mut t = String::new();
    for &id in lifted {
        let m = &p.methods[id as usize];
        let Some((_, cls, dm)) = p.method_def(id) else {
            continue;
        };
        let mut lines: Vec<(u32, u32)> = dm
            .code
            .as_ref()
            .map(|c| c.lines.iter().map(|l| (l.addr, l.line)).collect())
            .unwrap_or_default();
        lines.sort_by_key(|l| l.0);
        let mut uniq: Vec<(u32, u32)> = Vec::with_capacity(lines.len());
        for l in lines {
            match uniq.last_mut() {
                Some(last) if last.0 == l.0 => *last = l,
                _ => uniq.push(l),
            }
        }
        let n = info_name(id);
        let table = if uniq.is_empty() {
            "NULL".to_string()
        } else {
            let _ = writeln!(
                t,
                "static const uint32_t {n}_l[] = {{ {} }};",
                uniq.iter()
                    .map(|(a, l)| format!("{a}u, {l}u"))
                    .collect::<Vec<_>>()
                    .join(", ")
            );
            format!("{n}_l")
        };
        let file = cls
            .source_file
            .as_deref()
            .map_or_else(|| "NULL".to_string(), c_str);
        let _ = writeln!(
            t,
            "const rl_j_method_info {n} = {{ {}, {}, {}, {file}, {table}, {}u }};",
            class_ref(m.class),
            c_str(&m.name),
            c_str(&m.desc),
            uniq.len()
        );
    }
    t
}

/// The C of the program's tables, with `main` the method id of the entry
/// and `lifted` the ids of the lifted methods.
pub fn program_c(p: &Program, fe: &Android, main: u32, lifted: &[u32]) -> String {
    let mut t = String::from("#include <relift/jvm/abi.h>\n\n");
    for name in &fe.names {
        let _ = writeln!(t, "RL_LIFTED({name});");
    }
    t.push_str(&c::statics(p, "rl_jvm_statics"));
    t.push_str(&c::tables(p, fe, "rl_jvm_statics"));
    t.push_str(&method_infos(p, lifted));
    let run_slot = p
        .id("java/lang/Thread")
        .and_then(|c| {
            p.classes[c as usize]
                .vslots
                .get(&("run".to_string(), "()V".to_string()))
                .copied()
        })
        .unwrap_or(0);
    let _ = writeln!(
        t,
        "static void rld_thread_run(rl_j_env *e, rl_j_ref th) {{ rl_jvm_thread_body(e, th, {run_slot}u); }}"
    );
    t.push_str(&c::library(p, "rld_thread_run"));
    t.push_str(&c::program(p));
    t.push_str(&c::static_tables(p));
    let main_class = p.methods[main as usize].class;
    let _ = writeln!(
        t,
        "const rl_jvm_image rl_jvm_program = {{ &rlj_prog, sizeof rl_jvm_statics, rlj_static_strings, {}u, rlj_static_roots, {}u, {}, {}, {}u }};",
        p.static_strings.len(),
        p.static_roots().len(),
        class_ref(main_class),
        fe.names[main as usize],
        fe.slots
    );
    t
}
