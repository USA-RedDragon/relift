//! Reads the Khronos OpenGL registry (gl.xml) and writes the selected
//! interface as a C header, which then goes through the same clang front end
//! as any library's headers. The registry's `len` attributes that name
//! another parameter become element counts of the pointer parameters.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

use roxmltree::{Document, Node};

use crate::Error;

/// The selected interface.
#[derive(Clone, Debug, Default)]
pub struct GlApi {
    /// The C header text.
    pub header: String,
    /// The command names, in registry order.
    pub commands: Vec<String>,
    /// Element counts from the registry: command, parameter, count
    /// parameter.
    pub lens: Vec<(String, String, String)>,
}

/// The Linux definitions of KHR/khrplatform.h for the types gl.xml uses,
/// so the header needs nothing outside the registry and the C library.
const KHR: &str = "#include <stdint.h>
typedef int32_t khronos_int32_t;
typedef uint32_t khronos_uint32_t;
typedef int64_t khronos_int64_t;
typedef uint64_t khronos_uint64_t;
typedef signed char khronos_int8_t;
typedef unsigned char khronos_uint8_t;
typedef signed short int khronos_int16_t;
typedef unsigned short int khronos_uint16_t;
typedef signed long int khronos_intptr_t;
typedef unsigned long int khronos_uintptr_t;
typedef signed long int khronos_ssize_t;
typedef unsigned long int khronos_usize_t;
typedef float khronos_float_t;
";

/// The C text of a node: its text and its children's, with `<apientry/>`
/// dropped.
fn text(n: Node<'_, '_>) -> String {
    let mut s = String::new();
    for c in n.descendants() {
        if c.is_text() {
            s.push_str(c.text().unwrap_or(""));
        }
    }
    s
}

fn child<'a, 'i>(n: Node<'a, 'i>, tag: &str) -> Option<Node<'a, 'i>> {
    n.children().find(|c| c.has_tag_name(tag))
}

/// Selects the commands the named features (`GL_VERSION_1_0` ...) require
/// for API `api` and writes them as a header.
pub fn select(xml: &str, api: &str, features: &[String]) -> Result<GlApi, Error> {
    let doc = Document::parse(xml).map_err(|e| Error(format!("gl.xml: {e}")))?;
    let root = doc.root_element();
    let mut wanted = BTreeSet::new();
    for f in root.children().filter(|n| n.has_tag_name("feature")) {
        if f.attribute("api") != Some(api)
            || !features
                .iter()
                .any(|x| Some(x.as_str()) == f.attribute("name"))
        {
            continue;
        }
        for r in f.children().filter(|n| n.has_tag_name("require")) {
            for c in r.children().filter(|n| n.has_tag_name("command")) {
                if let Some(n) = c.attribute("name") {
                    wanted.insert(n.to_string());
                }
            }
        }
    }
    for f in features {
        let found = root
            .children()
            .any(|n| n.has_tag_name("feature") && n.attribute("name") == Some(f.as_str()));
        if !found {
            return Err(Error(format!("gl.xml has no feature {f}")));
        }
    }
    let mut out = GlApi::default();
    let mut h = String::from("#ifndef RELIFT_THUNKGEN_GL_H\n#define RELIFT_THUNKGEN_GL_H\n");
    h.push_str(KHR);
    let types = child(root, "types").ok_or_else(|| Error("gl.xml has no types".into()))?;
    for t in types.children().filter(|n| n.has_tag_name("type")) {
        if t.attribute("name") == Some("khrplatform") {
            continue;
        }
        if t.attribute("api").is_some_and(|a| a != api) {
            continue;
        }
        let s = text(t);
        if s.trim().is_empty() {
            continue;
        }
        writeln!(h, "{s}").ok();
    }
    let cmds = child(root, "commands").ok_or_else(|| Error("gl.xml has no commands".into()))?;
    let mut seen = BTreeMap::new();
    for c in cmds.children().filter(|n| n.has_tag_name("command")) {
        let Some(proto) = child(c, "proto") else {
            continue;
        };
        let name = child(proto, "name").map(text).unwrap_or_default();
        if !wanted.contains(&name) || seen.contains_key(&name) {
            continue;
        }
        seen.insert(name.clone(), ());
        let params: Vec<Node<'_, '_>> = c.children().filter(|n| n.has_tag_name("param")).collect();
        let pnames: Vec<String> = params
            .iter()
            .map(|p| child(*p, "name").map(text).unwrap_or_default())
            .collect();
        for (p, pn) in params.iter().zip(&pnames) {
            if let Some(l) = p.attribute("len")
                && pnames.iter().any(|x| x == l)
            {
                out.lens.push((name.clone(), pn.clone(), l.to_string()));
            }
        }
        let ps: Vec<String> = params.iter().map(|p| text(*p)).collect();
        writeln!(
            h,
            "{}({});",
            text(proto),
            if ps.is_empty() {
                "void".to_string()
            } else {
                ps.join(", ")
            }
        )
        .ok();
        out.commands.push(name);
    }
    let missing: Vec<&String> = wanted.iter().filter(|w| !seen.contains_key(*w)).collect();
    if !missing.is_empty() {
        return Err(Error(format!("gl.xml lacks commands {missing:?}")));
    }
    h.push_str("#endif\n");
    out.header = h;
    Ok(out)
}
