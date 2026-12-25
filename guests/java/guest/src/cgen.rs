//! The program's tables as C data: the class descriptors and their states,
//! vtables, itables and reference maps of `rl_j_program` and
//! `rl_j_library` (`runtime/cpus/jobj/include/relift/jobj.h`), the string
//! and linkage-name tables, the statics, the adapters jobj calls
//! (`<clinit>`, the no-argument constructor, `Thread.run`), the functions
//! of synchronized methods (the monitor held around the body), and the
//! `rl_jvm_image` runtime/cpus/jvm starts.

use std::fmt::Write as _;

use crate::frontend::Java;
use crate::link::{Program, Slot, flag};

/// A C string literal of the bytes of `s` as modified UTF-8.
pub fn c_bytes(s: &str) -> (String, usize) {
    let mut bytes = Vec::new();
    for u in s.encode_utf16() {
        match u {
            1..=0x7f => bytes.push(u as u8),
            0 | 0x80..=0x7ff => {
                bytes.push(0xc0 | (u >> 6) as u8);
                bytes.push(0x80 | (u & 0x3f) as u8);
            }
            _ => {
                bytes.push(0xe0 | (u >> 12) as u8);
                bytes.push(0x80 | ((u >> 6) & 0x3f) as u8);
                bytes.push(0x80 | (u & 0x3f) as u8);
            }
        }
    }
    let mut o = String::from("\"");
    for &b in &bytes {
        if b.is_ascii_alphanumeric() || b" _.,:;/()[]<>$-+".contains(&b) {
            o.push(b as char);
        } else {
            let _ = write!(o, "\\{b:03o}");
        }
    }
    o.push('"');
    (o, bytes.len())
}

fn cls(i: u32) -> String {
    format!("&rlj_c[{i}]")
}

fn list(items: &[String]) -> String {
    if items.is_empty() {
        "0".into()
    } else {
        items.join(", ")
    }
}

fn slot(fe: &Java, s: Slot) -> String {
    match s {
        Slot::Method(m) => format!("(rl_j_code){}", fe.names[m as usize]),
        Slot::Abstract => "NULL".into(),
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
    let n = p.classes.len();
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
        let lock = if m.access & crate::link::ACC_STATIC != 0 {
            format!("rl_j_class_object(e, rl_j_classes[{}])", m.class)
        } else {
            "c->fp[0]".into()
        };
        synchronized(&mut t, &fe.names[id], body, &lock);
    }
    let _ = writeln!(
        t,
        "\nuint8_t rl_jvm_statics[{}] __attribute__((aligned(8))) = {{{}}};",
        p.statics_size,
        list(
            &p.statics_init
                .iter()
                .map(|b| b.to_string())
                .collect::<Vec<_>>()
        )
    );
    let _ = writeln!(t, "static rl_j_class_state rlj_st[{n}];");
    let _ = writeln!(t, "static const rl_j_class rlj_c[{n}];");
    let _ = writeln!(t, "const rl_j_class *const rl_j_classes[{n}] = {{");
    for i in 0..n as u32 {
        let _ = writeln!(t, "    {},", cls(i));
    }
    t.push_str("};\n");
    let names = p.link_names();
    let _ = writeln!(
        t,
        "const char *const rl_j_link_names[{}] = {{",
        names.len().max(1)
    );
    for s in &names {
        let _ = writeln!(t, "    {},", c_bytes(s).0);
    }
    if names.is_empty() {
        t.push_str("    0,\n");
    }
    t.push_str("};\n");
    let ns = p.strings.len().max(1);
    let _ = writeln!(t, "static const char *const rlj_strings[{ns}] = {{");
    let mut lens = Vec::new();
    for s in &p.strings {
        let (lit, len) = c_bytes(s);
        let _ = writeln!(t, "    {lit},");
        lens.push(len.to_string());
    }
    if p.strings.is_empty() {
        t.push_str("    0,\n");
    }
    let _ = writeln!(
        t,
        "}};\nstatic const uint32_t rlj_string_lengths[{ns}] = {{{}}};",
        list(&lens)
    );
    for (id, c) in p.classes.iter().enumerate() {
        if !c.interfaces.is_empty() {
            let _ = writeln!(
                t,
                "static const rl_j_class *const rlj_if_{id}[] = {{{}}};",
                c.interfaces
                    .iter()
                    .map(|i| cls(*i))
                    .collect::<Vec<_>>()
                    .join(", ")
            );
        }
        if !c.refs.is_empty() {
            let _ = writeln!(
                t,
                "static const uint32_t rlj_refs_{id}[] = {{{}}};",
                list(&c.refs.iter().map(u32::to_string).collect::<Vec<_>>())
            );
        }
        if !c.static_refs.is_empty() {
            let _ = writeln!(
                t,
                "static const uint32_t rlj_srefs_{id}[] = {{{}}};",
                list(&c.static_refs.iter().map(u32::to_string).collect::<Vec<_>>())
            );
        }
        if !c.vtable.is_empty() {
            let _ = writeln!(
                t,
                "static const rl_j_code rlj_vt_{id}[] = {{{}}};",
                c.vtable
                    .iter()
                    .map(|s| slot(fe, *s))
                    .collect::<Vec<_>>()
                    .join(", ")
            );
        }
        if c.flags & flag::INTERFACE == 0 && !c.interfaces.is_empty() {
            for (k, it) in c.itables.iter().enumerate() {
                let _ = writeln!(
                    t,
                    "static const rl_j_code rlj_it_{id}_{k}[] = {{{}}};",
                    if it.is_empty() {
                        "NULL".into()
                    } else {
                        it.iter()
                            .map(|s| slot(fe, *s))
                            .collect::<Vec<_>>()
                            .join(", ")
                    }
                );
            }
            let _ = writeln!(
                t,
                "static const rl_j_itable rlj_its_{id}[] = {{{}}};",
                c.interfaces
                    .iter()
                    .enumerate()
                    .map(|(k, i)| format!("{{{}, rlj_it_{id}_{k}}}", cls(*i)))
                    .collect::<Vec<_>>()
                    .join(", ")
            );
        }
        if let Some(m) = c.clinit {
            let _ = writeln!(
                t,
                "static void rlj_ci_{id}(rl_j_env *e) {{ rl_jvm_invoke(e, {}, NULL, 0); }}",
                fe.names[m as usize]
            );
        }
        if let Some(m) = c.init0 {
            let _ = writeln!(
                t,
                "static void rlj_i0_{id}(rl_j_env *e, rl_j_ref o) {{ uint32_t a[1] = {{o}}; rl_jvm_invoke(e, {}, a, 1); }}",
                fe.names[m as usize]
            );
        }
    }
    let _ = writeln!(t, "static const rl_j_class rlj_c[{n}] = {{");
    for (id, c) in p.classes.iter().enumerate() {
        let opt = |o: Option<u32>| o.map_or("NULL".into(), cls);
        let has_it = c.flags & flag::INTERFACE == 0 && !c.interfaces.is_empty();
        let _ = writeln!(
            t,
            "    {{ {name}, {id}u, {flags}u, {sup}, {ifs}, {nif}u, {size}u, {elem}, {esize}u, {refs}, {nrefs}u, rl_jvm_statics + {soff}, {ssize}u, {srefs}, {nsrefs}u, {vt}, {nvt}u, {its}, {ci}, {i0}, &rlj_st[{id}] }},",
            name = c_bytes(&c.name).0,
            flags = c.flags,
            sup = opt(c.super_),
            ifs = if c.interfaces.is_empty() {
                "NULL".into()
            } else {
                format!("rlj_if_{id}")
            },
            nif = c.interfaces.len(),
            size = if c.flags & (flag::ARRAY | flag::INTERFACE | flag::PRIMITIVE) != 0 {
                0
            } else {
                c.size
            },
            elem = opt(c.element),
            esize = c.element_size,
            refs = if c.refs.is_empty() {
                "NULL".into()
            } else {
                format!("rlj_refs_{id}")
            },
            nrefs = c.refs.len(),
            soff = c.statics_off,
            ssize = c.statics_size,
            srefs = if c.static_refs.is_empty() {
                "NULL".into()
            } else {
                format!("rlj_srefs_{id}")
            },
            nsrefs = c.static_refs.len(),
            vt = if c.vtable.is_empty() {
                "NULL".into()
            } else {
                format!("rlj_vt_{id}")
            },
            nvt = c.vtable.len(),
            its = if has_it {
                format!("rlj_its_{id}")
            } else {
                "NULL".into()
            },
            ci = if c.clinit.is_some() {
                format!("rlj_ci_{id}")
            } else {
                "NULL".into()
            },
            i0 = if c.init0.is_some() {
                format!("rlj_i0_{id}")
            } else {
                "NULL".into()
            },
        );
    }
    t.push_str("};\n");
    let id = |name: &str| p.id(name).map_or("NULL".into(), cls);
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
    let lib = [
        ("object", "java/lang/Object"),
        ("string", "java/lang/String"),
        ("klass", "java/lang/Class"),
        ("thread", "java/lang/Thread"),
        ("throwable", "java/lang/Throwable"),
        ("weak_reference", "java/lang/ref/WeakReference"),
        ("array_z", "[Z"),
        ("array_b", "[B"),
        ("array_c", "[C"),
        ("array_s", "[S"),
        ("array_i", "[I"),
        ("array_j", "[J"),
        ("array_f", "[F"),
        ("array_d", "[D"),
        ("null_pointer", "java/lang/NullPointerException"),
        ("arithmetic", "java/lang/ArithmeticException"),
        ("array_index", "java/lang/ArrayIndexOutOfBoundsException"),
        ("array_store", "java/lang/ArrayStoreException"),
        ("class_cast", "java/lang/ClassCastException"),
        ("negative_size", "java/lang/NegativeArraySizeException"),
        ("out_of_memory", "java/lang/OutOfMemoryError"),
        (
            "illegal_monitor_state",
            "java/lang/IllegalMonitorStateException",
        ),
        ("interrupted", "java/lang/InterruptedException"),
        (
            "illegal_thread_state",
            "java/lang/IllegalThreadStateException",
        ),
        ("class_not_found", "java/lang/ClassNotFoundException"),
        ("no_class_def_found", "java/lang/NoClassDefFoundError"),
        ("no_such_field", "java/lang/NoSuchFieldError"),
        ("no_such_method", "java/lang/NoSuchMethodError"),
        ("abstract_method", "java/lang/AbstractMethodError"),
        (
            "incompatible_class_change",
            "java/lang/IncompatibleClassChangeError",
        ),
        ("illegal_access", "java/lang/IllegalAccessError"),
        ("instantiation", "java/lang/InstantiationError"),
        (
            "exception_in_initializer",
            "java/lang/ExceptionInInitializerError",
        ),
        ("stack_overflow", "java/lang/StackOverflowError"),
    ];
    t.push_str("static const rl_j_library rlj_lib = {\n");
    for (f, name) in lib {
        let _ = writeln!(t, "    .{f} = {},", id(name));
    }
    let off = |c: &str, f: &str| p.field_offset(c, f);
    let _ = writeln!(
        t,
        "    .string_value = {}u,\n    .string_offset = {}u,\n    .string_count = {}u,\n    .string_hash = {}u,\n    .throwable_message = {}u,\n    .reference_referent = {}u,\n    .thread_handle = {}u,\n    .thread_run = rlj_thread_run,\n}};",
        off("java/lang/String", "value"),
        off("java/lang/String", "offset"),
        off("java/lang/String", "count"),
        off("java/lang/String", "hash"),
        off("java/lang/Throwable", "detailMessage"),
        off("java/lang/ref/Reference", "referent"),
        off("java/lang/Thread", "handle"),
    );
    let _ = writeln!(
        t,
        "static const rl_j_program rlj_prog = {{ rl_j_classes, {n}u, rlj_strings, rlj_string_lengths, {}u, &rlj_lib }};",
        p.strings.len()
    );
    let ss = &p.static_strings;
    let _ = writeln!(
        t,
        "static const uint32_t rlj_static_strings[{}][2] = {{{}}};",
        ss.len().max(1),
        if ss.is_empty() {
            "{0, 0}".into()
        } else {
            ss.iter()
                .map(|(o, s)| format!("{{{o}u, {s}u}}"))
                .collect::<Vec<_>>()
                .join(", ")
        }
    );
    let mut roots = Vec::new();
    for c in &p.classes {
        for r in &c.static_refs {
            roots.push((c.statics_off + r).to_string());
        }
    }
    let _ = writeln!(
        t,
        "static const uint32_t rlj_static_roots[{}] = {{{}}};",
        roots.len().max(1),
        list(&roots)
    );
    let main_class = p.methods[main as usize].class;
    let _ = writeln!(
        t,
        "const rl_jvm_image rl_jvm_program = {{ &rlj_prog, sizeof rl_jvm_statics, rlj_static_strings, {}u, rlj_static_roots, {}u, {}, {}, {}u }};",
        ss.len(),
        roots.len(),
        cls(main_class),
        fe.names[main as usize],
        fe.slots
    );
    t
}
