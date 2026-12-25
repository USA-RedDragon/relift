//! The program's tables as C data: the class descriptors and their states,
//! vtables, itables and reference maps of `rl_j_program` and
//! `rl_j_library` (`runtime/cpus/jobj/include/relift/jobj.h`), the string
//! and linkage-name tables and the statics. What calls the code (the
//! method symbols and the adapters jobj calls for `<clinit>` and the
//! no-argument constructor) comes from the CPU layer through [`Code`].

use std::fmt::Write as _;

use crate::{Program, Slot, flag};

/// The CPU layer's side of the tables.
pub trait Code {
    /// The C function of method `id`.
    fn symbol(&self, id: u32) -> &str;
    /// The definition of `void name(rl_j_env *)`, which runs `<clinit>`
    /// method `id`.
    fn clinit(&self, name: &str, id: u32) -> String;
    /// The definition of `void name(rl_j_env *, rl_j_ref)`, which runs
    /// no-argument constructor `id` on the object.
    fn init0(&self, name: &str, id: u32) -> String;
}

/// A C string literal of the bytes of `s` as modified UTF-8, and their
/// count.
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

/// The C expression of class `i` of the table.
pub fn class_ref(i: u32) -> String {
    format!("&rlj_c[{i}]")
}

fn list(items: &[String]) -> String {
    if items.is_empty() {
        "0".into()
    } else {
        items.join(", ")
    }
}

fn slot(code: &dyn Code, s: Slot) -> String {
    match s {
        Slot::Method(m) => format!("(rl_j_code){}", code.symbol(m)),
        Slot::Abstract => "NULL".into(),
    }
}

/// The definition of the program's statics, `uint8_t name[]` with their
/// initial bytes, after an empty line.
pub fn statics(p: &Program, name: &str) -> String {
    format!(
        "\nuint8_t {name}[{}] __attribute__((aligned(8))) = {{{}}};\n",
        p.statics_size,
        list(
            &p.statics_init
                .iter()
                .map(|b| b.to_string())
                .collect::<Vec<_>>()
        )
    )
}

/// The class table `rl_j_classes` with every class descriptor and its
/// state, interfaces, reference maps, vtable, itables and adapters, the
/// linkage-name table `rl_j_link_names` and the string table, with
/// `statics` the C name of the program's statics.
pub fn tables(p: &Program, code: &dyn Code, statics: &str) -> String {
    let n = p.classes.len();
    let cls = class_ref;
    let mut t = String::new();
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
                    .map(|s| slot(code, *s))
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
                            .map(|s| slot(code, *s))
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
            let _ = writeln!(t, "{}", code.clinit(&format!("rlj_ci_{id}"), m));
        }
        if let Some(m) = c.init0 {
            let _ = writeln!(t, "{}", code.init0(&format!("rlj_i0_{id}"), m));
        }
    }
    let _ = writeln!(t, "static const rl_j_class rlj_c[{n}] = {{");
    for (id, c) in p.classes.iter().enumerate() {
        let opt = |o: Option<u32>| o.map_or("NULL".into(), cls);
        let has_it = c.flags & flag::INTERFACE == 0 && !c.interfaces.is_empty();
        let _ = writeln!(
            t,
            "    {{ {name}, {id}u, {flags}u, {sup}, {ifs}, {nif}u, {size}u, {elem}, {esize}u, {refs}, {nrefs}u, {statics} + {soff}, {ssize}u, {srefs}, {nsrefs}u, {vt}, {nvt}u, {its}, {ci}, {i0}, &rlj_st[{id}] }},",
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
    t
}

/// The fields of `rl_j_library` and the classes that fill them.
pub const LIBRARY: [(&str, &str); 34] = [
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

/// `static const rl_j_library rlj_lib`, with `thread_run` the C function
/// that runs a thread's `run()`.
pub fn library(p: &Program, thread_run: &str) -> String {
    let mut t = String::from("static const rl_j_library rlj_lib = {\n");
    for (f, name) in LIBRARY {
        let _ = writeln!(
            t,
            "    .{f} = {},",
            p.id(name).map_or("NULL".into(), class_ref)
        );
    }
    let off = |c: &str, f: &str| p.field_offset(c, f);
    let _ = writeln!(
        t,
        "    .string_value = {}u,\n    .string_offset = {}u,\n    .string_count = {}u,\n    .string_hash = {}u,\n    .throwable_message = {}u,\n    .reference_referent = {}u,\n    .thread_handle = {}u,\n    .thread_run = {thread_run},\n}};",
        off("java/lang/String", "value"),
        off("java/lang/String", "offset"),
        off("java/lang/String", "count"),
        off("java/lang/String", "hash"),
        off("java/lang/Throwable", "detailMessage"),
        off("java/lang/ref/Reference", "referent"),
        off("java/lang/Thread", "handle"),
    );
    t
}

/// `static const rl_j_program rlj_prog` over the tables of [`tables`] and
/// [`library`].
pub fn program(p: &Program) -> String {
    format!(
        "static const rl_j_program rlj_prog = {{ rl_j_classes, {}u, rlj_strings, rlj_string_lengths, {}u, &rlj_lib }};\n",
        p.classes.len(),
        p.strings.len()
    )
}

/// `rlj_static_strings`, the static slots that start as a string constant
/// (offset, string id), and `rlj_static_roots`, the offsets of every
/// reference static ([`Program::static_roots`]).
pub fn static_tables(p: &Program) -> String {
    let mut t = String::new();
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
    let roots: Vec<String> = p.static_roots().iter().map(u32::to_string).collect();
    let _ = writeln!(
        t,
        "static const uint32_t rlj_static_roots[{}] = {{{}}};",
        roots.len().max(1),
        list(&roots)
    );
    t
}
