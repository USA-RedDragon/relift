//! The native methods runtime/cpus/jvm implements, from one table:
//! `cpus/jvm/natives.tsv` (class, name, descriptor, C symbol), shared by
//! every guest whose lifted code runs on runtime/cpus/jvm (the Java ME and
//! Android guests). The build binds a native method by it ([`symbol`]); the
//! `relift-jvm-natives` tool of `cpus/jvm/gen` writes
//! the C prototypes and dispatch table from it ([`header_c`],
//! [`table_c`]) into `runtime/cpus/jvm/natives_gen.{h,c}`, which
//! `scripts/ci/generated.sh` checks are current. The bodies are in
//! `runtime/cpus/jvm/natives.c`, one function per symbol.

/// The table's text: a header line, then one native per line.
pub const TABLE: &str = include_str!("../natives.tsv");

/// The generated C files, by name in `runtime/cpus/jvm`.
pub const C_HEADER: &str = "natives_gen.h";
/// See [`C_HEADER`].
pub const C_TABLE: &str = "natives_gen.c";

/// One native method of the table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Native {
    /// The class's binary name with slashes.
    pub class: &'static str,
    /// The method's name.
    pub name: &'static str,
    /// The method's descriptor.
    pub desc: &'static str,
    /// The C function that implements it.
    pub symbol: &'static str,
}

/// A line of the table that is not four tab-separated fields.
#[derive(Debug, PartialEq, Eq)]
pub struct BadLine {
    /// The line number, from 1.
    pub line: usize,
}

/// Every native of the table, in table order.
///
/// # Errors
///
/// A line other than the header does not have four non-empty fields.
pub fn all() -> Result<Vec<Native>, BadLine> {
    let mut out = Vec::new();
    for (i, l) in TABLE.lines().enumerate().skip(1) {
        let f: Vec<&'static str> = l.split('\t').collect();
        match f[..] {
            [class, name, desc, symbol] if f.iter().all(|s| !s.is_empty()) => out.push(Native {
                class,
                name,
                desc,
                symbol,
            }),
            _ => return Err(BadLine { line: i + 1 }),
        }
    }
    Ok(out)
}

/// The C function of native `class.name desc`, `None` when the table has
/// no entry for it (or the table is malformed, which its test rules out).
pub fn symbol(class: &str, name: &str, desc: &str) -> Option<&'static str> {
    all()
        .ok()?
        .into_iter()
        .find(|n| n.class == class && n.name == name && n.desc == desc)
        .map(|n| n.symbol)
}

fn file_doc(name: &str, what: &str) -> String {
    format!(
        "/**\n * @file {name}\n * @brief {what}\n *\n * Generated from cpus/jvm/natives.tsv by\n * `cargo run -p relift-cpu-jvm-gen --bin relift-jvm-natives -- runtime/cpus/jvm`; do not edit.\n */\n"
    )
}

/// `natives_gen.h`: the prototype of every native and the dispatch table's
/// type.
///
/// # Errors
///
/// The table is malformed.
pub fn header_c() -> Result<String, BadLine> {
    let mut t = file_doc(
        C_HEADER,
        "The native methods of the class libraries that run on runtime/cpus/jvm: their prototypes and the dispatch table.",
    );
    t.push_str("#ifndef RELIFT_JVM_NATIVES_GEN_H\n#define RELIFT_JVM_NATIVES_GEN_H\n\n#include <relift/jvm/abi.h>\n\n");
    t.push_str("/** @brief One native method: its class, name and descriptor, and its code. */\ntypedef struct rl_jvm_native {\n    const char *cls;\n    const char *name;\n    const char *desc;\n    rl_fn fn;\n} rl_jvm_native;\n\n");
    let all = all()?;
    t.push_str(&format!(
        "/** @brief Every native method, in table order. */\nextern const rl_jvm_native rl_jvm_natives[{}];\n\n",
        all.len()
    ));
    for n in &all {
        t.push_str(&format!("RL_LIFTED({});\n", n.symbol));
    }
    t.push_str("\n#endif\n");
    Ok(t)
}

/// `natives_gen.c`: the dispatch table.
///
/// # Errors
///
/// The table is malformed.
pub fn table_c() -> Result<String, BadLine> {
    let mut t = file_doc(C_TABLE, "The dispatch table of the native methods.");
    t.push_str("#include \"natives_gen.h\"\n\n");
    let all = all()?;
    t.push_str(&format!(
        "const rl_jvm_native rl_jvm_natives[{}] = {{\n",
        all.len()
    ));
    for n in &all {
        t.push_str(&format!(
            "    {{ \"{}\", \"{}\", \"{}\", {} }},\n",
            n.class, n.name, n.desc, n.symbol
        ));
    }
    t.push_str("};\n");
    Ok(t)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_table_is_well_formed_and_unique() {
        let all = all().expect("four fields on every line");
        assert_eq!(
            TABLE.lines().next(),
            Some("class\tname\tdescriptor\tsymbol")
        );
        let mut keys: Vec<_> = all.iter().map(|n| (n.class, n.name, n.desc)).collect();
        keys.sort_unstable();
        keys.dedup();
        assert_eq!(keys.len(), all.len(), "a native listed twice");
        let mut syms: Vec<_> = all.iter().map(|n| n.symbol).collect();
        syms.sort_unstable();
        syms.dedup();
        assert_eq!(syms.len(), all.len(), "a symbol used twice");
        for n in &all {
            assert!(
                n.symbol.starts_with("rljn_")
                    && n.symbol
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b == b'_'),
                "{}",
                n.symbol
            );
            assert!(n.desc.starts_with('('), "{}", n.desc);
        }
    }

    #[test]
    fn a_native_binds_by_class_name_and_descriptor() {
        assert_eq!(
            symbol("java/lang/Math", "max", "(FF)F"),
            Some("rljn_Math_max_FF")
        );
        assert_eq!(symbol("java/lang/Math", "max", "(II)I"), None);
    }

    #[test]
    fn the_c_names_every_native() {
        let h = header_c().expect("header");
        let c = table_c().expect("table");
        for n in all().expect("table") {
            assert!(h.contains(&format!("RL_LIFTED({});", n.symbol)));
            assert!(c.contains(&format!(", {} }},", n.symbol)));
        }
    }
}
