//! Library mode: the exported functions of a lifted module as plain typed
//! wasm exports of the module that links the lifted code, so other code
//! links against them like against the original library.
//!
//! A gate has the original's name and scalar signature (`i32`, `i64`, `f32`
//! and `f64`; floats cross as themselves), calls the lifted function through
//! the runtime (`runtime/guests/wasm/library.c`) and traps when the lifted
//! code traps. Exports of other types (several results, vectors, references)
//! get no gate and are listed in the manifest with the reason.

use std::fmt::Write;

use relift_wasm_formats::{ExportKind, ValType};

/// A value type that crosses the gate.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Scalar {
    /// `i32`.
    I32,
    /// `i64`.
    I64,
    /// `f32`.
    F32,
    /// `f64`.
    F64,
}

impl Scalar {
    fn from(t: ValType) -> Option<Self> {
        match t {
            ValType::I32 => Some(Self::I32),
            ValType::I64 => Some(Self::I64),
            ValType::F32 => Some(Self::F32),
            ValType::F64 => Some(Self::F64),
            _ => None,
        }
    }

    fn c(self) -> &'static str {
        match self {
            Self::I32 => "uint32_t",
            Self::I64 => "uint64_t",
            Self::F32 => "float",
            Self::F64 => "double",
        }
    }

    fn name(self) -> &'static str {
        match self {
            Self::I32 => "i32",
            Self::I64 => "i64",
            Self::F32 => "f32",
            Self::F64 => "f64",
        }
    }
}

/// An exported function with a gate.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Gate {
    /// The export name.
    pub name: String,
    /// The parameter types.
    pub params: Vec<Scalar>,
    /// The result type, if any.
    pub result: Option<Scalar>,
}

/// What a library module exports.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Surface {
    /// The functions with a gate, in export order.
    pub gates: Vec<Gate>,
    /// Exported functions with no gate and why.
    pub skipped: Vec<(String, String)>,
}

/// The exported functions of `bytes`.
///
/// # Errors
///
/// The module is malformed, or it exports no function a gate can carry.
pub fn surface(bytes: &[u8]) -> Result<Surface, String> {
    let m = relift_wasm_formats::parse(bytes).map_err(|e| format!("{e:?}"))?;
    let mut s = Surface::default();
    for e in &m.exports {
        if e.kind != ExportKind::Func {
            continue;
        }
        let t = m.func_type(e.index);
        let params: Option<Vec<Scalar>> = t.params.iter().map(|p| Scalar::from(*p)).collect();
        let result = match t.results.as_slice() {
            [] => Ok(None),
            [r] => Scalar::from(*r)
                .map(Some)
                .ok_or_else(|| "its result is not a scalar number".to_string()),
            _ => Err("it returns several values".to_string()),
        };
        match (params, result) {
            (Some(params), Ok(result)) => s.gates.push(Gate {
                name: e.name.clone(),
                params,
                result,
            }),
            (None, _) => s
                .skipped
                .push((e.name.clone(), "a parameter is not a scalar number".into())),
            (_, Err(why)) => s.skipped.push((e.name.clone(), why)),
        }
    }
    if s.gates.is_empty() {
        return Err("the module exports no function with a scalar signature".into());
    }
    Ok(s)
}

/// Whether `bytes` is a command (exports `_start`) rather than a library.
///
/// # Errors
///
/// The module is malformed.
pub fn is_command(bytes: &[u8]) -> Result<bool, String> {
    let m = relift_wasm_formats::parse(bytes).map_err(|e| format!("{e:?}"))?;
    Ok(m.exports
        .iter()
        .any(|e| e.kind == ExportKind::Func && e.name == "_start"))
}

fn quote(name: &str) -> String {
    let mut o = String::from("\"");
    for b in name.bytes() {
        match b {
            b'"' => o.push_str("\\\""),
            b'\\' => o.push_str("\\\\"),
            0x20..=0x7E => o.push(char::from(b)),
            _ => {
                let _ = write!(o, "\\{b:03o}");
            }
        }
    }
    o.push('"');
    o
}

/// The C file of the gates. `module` is the lifted module's C symbol.
#[must_use]
pub fn gates_c(module: &str, s: &Surface) -> String {
    let mut c = String::from("#include <stdint.h>\n#include <string.h>\n#include <wasm.h>\n\n");
    let _ = writeln!(c, "extern const rl_wasm_module {module};");
    c.push_str("extern int relift_lib_call(int64_t *index, const char *name, const uint64_t *args, uint64_t *results);\n\n");
    for (i, g) in s.gates.iter().enumerate() {
        let params: Vec<String> = g
            .params
            .iter()
            .enumerate()
            .map(|(k, p)| format!("{} a{k}", p.c()))
            .collect();
        let ret = g.result.map_or("void", Scalar::c);
        let _ = writeln!(
            c,
            "__attribute__((export_name({}))) {ret} relift_gate_{i}({})\n{{",
            quote(&g.name),
            if params.is_empty() {
                "void".to_string()
            } else {
                params.join(", ")
            }
        );
        let _ = writeln!(c, "    static int64_t index = -2;");
        let _ = writeln!(
            c,
            "    uint64_t args[{}] = {{0}}, results[1] = {{0}};",
            g.params.len().max(1)
        );
        for (k, p) in g.params.iter().enumerate() {
            match p {
                Scalar::I32 | Scalar::I64 => {
                    let _ = writeln!(c, "    args[{k}] = a{k};");
                }
                Scalar::F32 => {
                    let _ = writeln!(
                        c,
                        "    {{ uint32_t b; memcpy(&b, &a{k}, 4); args[{k}] = b; }}"
                    );
                }
                Scalar::F64 => {
                    let _ = writeln!(c, "    memcpy(&args[{k}], &a{k}, 8);");
                }
            }
        }
        let _ = writeln!(
            c,
            "    if (relift_lib_call(&index, {}, args, results))\n        __builtin_trap();",
            quote(&g.name)
        );
        match g.result {
            None => {}
            Some(Scalar::I32) => c.push_str("    return (uint32_t)results[0];\n"),
            Some(Scalar::I64) => c.push_str("    return results[0];\n"),
            Some(Scalar::F32) => c.push_str(
                "    { uint32_t b = (uint32_t)results[0]; float f; memcpy(&f, &b, 4); return f; }\n",
            ),
            Some(Scalar::F64) => {
                c.push_str("    { double f; memcpy(&f, &results[0], 8); return f; }\n");
            }
        }
        c.push_str("}\n\n");
    }
    c
}

/// The manifest: one line per export, `name (types) -> type`, then the
/// functions left without a gate.
#[must_use]
pub fn manifest(s: &Surface) -> String {
    let mut m = String::new();
    for g in &s.gates {
        let params: Vec<&str> = g.params.iter().map(|p| p.name()).collect();
        let _ = writeln!(
            m,
            "{} ({}) -> {}",
            g.name,
            params.join(", "),
            g.result.map_or("()", Scalar::name)
        );
    }
    for (name, why) in &s.skipped {
        let _ = writeln!(m, "{name}: no gate, {why}");
    }
    m
}

#[cfg(test)]
mod tests {
    use super::*;

    /// `(func (export "add") (param i32 i32) (result i32) ...)`,
    /// `(func (export "half") (param f64) (result f64) ...)`.
    const MODULE: &[u8] = &[
        0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, //
        1, 0x0c, 2, 0x60, 2, 0x7f, 0x7f, 1, 0x7f, 0x60, 1, 0x7c, 1, 0x7c, //
        3, 3, 2, 0, 1, //
        7, 0x0e, 2, 3, b'a', b'd', b'd', 0, 0, 4, b'h', b'a', b'l', b'f', 0, 1, //
        10, 0x18, 2, 7, 0, 0x20, 0, 0x20, 1, 0x6a, 0x0b, //
        0x0e, 0, 0x20, 0, 0x44, 0, 0, 0, 0, 0, 0, 0xe0, 0x3f, 0xa2, 0x0b,
    ];

    #[test]
    fn exported_scalar_functions_get_gates_in_export_order() {
        let s = surface(MODULE).expect("a library");
        assert_eq!(
            s.gates,
            [
                Gate {
                    name: "add".into(),
                    params: vec![Scalar::I32, Scalar::I32],
                    result: Some(Scalar::I32)
                },
                Gate {
                    name: "half".into(),
                    params: vec![Scalar::F64],
                    result: Some(Scalar::F64)
                },
            ]
        );
        assert!(s.skipped.is_empty());
    }

    #[test]
    fn a_gate_has_the_exports_name_and_types_and_calls_the_runtime() {
        let c = gates_c("library_module", &surface(MODULE).expect("a library"));
        assert!(
            c.contains("export_name(\"add\"))) uint32_t relift_gate_0(uint32_t a0, uint32_t a1)"),
            "{c}"
        );
        assert!(
            c.contains("export_name(\"half\"))) double relift_gate_1(double a0)"),
            "{c}"
        );
        assert!(c.contains("memcpy(&args[0], &a0, 8);"), "{c}");
        assert!(c.contains("relift_lib_call(&index, \"half\""), "{c}");
    }

    #[test]
    fn the_manifest_lists_every_export_with_its_signature() {
        let m = manifest(&surface(MODULE).expect("a library"));
        assert_eq!(m, "add (i32, i32) -> i32\nhalf (f64) -> f64\n");
    }

    #[test]
    fn a_module_without_start_is_a_library() {
        assert_eq!(is_command(MODULE), Ok(false));
    }

    #[test]
    fn a_module_with_no_function_exports_is_not_a_library() {
        let bytes = [0, 0x61, 0x73, 0x6d, 1, 0, 0, 0];
        assert!(surface(&bytes).is_err());
    }
}
