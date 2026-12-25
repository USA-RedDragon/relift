//! The program file: the tables of `relift-jlink` ([`relift_jlink::c`])
//! with the JVM layer's side of them, the lifted functions, the functions
//! of synchronized methods (the monitor held around the body), the
//! adapters jobj calls (`<clinit>`, the no-argument constructor,
//! `Thread.run`), and the `rl_jvm_image` runtime/cpus/jvm starts.

use std::fmt::Write as _;

pub use relift_jlink::c::c_bytes;
use relift_jlink::c::{self, Code, class_ref};

use crate::frontend::Java;
use crate::link::Program;

impl Code for Java {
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

/// The function of a synchronized method: it enters the monitor of the
/// receiver (`this`, the class's `java.lang.Class` for a static method),
/// runs `body` and exits the monitor whether the body returned or threw;
/// an `IllegalMonitorStateException` of the exit replaces the body's
/// exception, as the JVM specifies.
fn synchronized(t: &mut String, name: &str, body: &str, lock: &str) {
    let _ = writeln!(
        t,
        "RL_LIFTED({name})\n{{\n    rl_j_env *e = c->env;\n    rl_j_ref o = {lock};\n    if (e->exc)\n        return RL_OK;\n    rl_j_monitor_enter(e, o);\n    if (e->exc)\n        return RL_OK;\n    uint64_t r = {body}(c, mem);\n    rl_j_ref x = rl_j_exception_take(e);\n    rl_j_monitor_exit(e, o);\n    if (!e->exc)\n        e->exc = x;\n    return r;\n}}"
    );
}

/// The C of the program's tables, with `main` the method id of the entry
/// and `bodies` the body of each synchronized method.
pub fn program_c(p: &Program, fe: &Java, bodies: &[Option<String>], main: u32) -> String {
    let mut t = String::from("#include <relift/jvm/abi.h>\n\n");
    for name in &fe.names {
        let _ = writeln!(t, "RL_LIFTED({name});");
    }
    for body in bodies.iter().flatten() {
        let _ = writeln!(t, "RL_LIFTED({body});");
    }
    for (id, body) in bodies.iter().enumerate() {
        let Some(body) = body else { continue };
        let m = &p.methods[id];
        let lock = if m.access.has(crate::link::Access::STATIC) {
            format!("rl_j_class_object(e, rl_j_classes[{}])", m.class)
        } else {
            "c->fp[0]".into()
        };
        synchronized(&mut t, &fe.names[id], body, &lock);
    }
    t.push_str(&c::statics(p, "rl_jvm_statics"));
    t.push_str(&c::tables(p, fe, "rl_jvm_statics"));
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
        "static void rlj_thread_run(rl_j_env *e, rl_j_ref th) {{ rl_jvm_thread_body(e, th, {run_slot}u); }}"
    );
    t.push_str(&c::library(p, "rlj_thread_run"));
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
