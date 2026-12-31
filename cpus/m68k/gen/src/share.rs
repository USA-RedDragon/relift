//! Share complete table-lowered bodies within one opcode line. Only literal
//! operands may vary: the value slots, table references and order of effects
//! are part of the key. Each form keeps its own function and encoding ID.

use std::collections::HashMap;
use std::fmt::Write as _;
use std::rc::Rc;

use relift_sail::ir::{self, Ex};

#[derive(Hash, PartialEq, Eq)]
enum Part {
    Text(Rc<str>),
    Operand(&'static str),
}

struct Form<'a> {
    index: usize,
    head: &'a str,
    encoding: &'a str,
    args: Vec<Rc<str>>,
}

/// The cut writes register numbers as `u32`, the evaluator writes bit
/// literals as `u128`, and Builder::konst takes a bare hex literal as u128.
fn operand(token: &str, before: &str) -> Option<&'static str> {
    if let Some(n) = token.strip_suffix("u32")
        && n.parse::<u32>().is_ok()
    {
        return Some("u32");
    }
    let hex = token.strip_prefix("0x")?;
    let digits = match hex.strip_suffix("u128") {
        Some(digits) => digits,
        None => {
            let (_, width) = before
                .strip_suffix("), ")?
                .rsplit_once("b.konst(Width::new(")?;
            width.parse::<u32>().ok()?;
            hex
        }
    };
    u128::from_str_radix(digits, 16).ok().map(|_| "u128")
}

fn split(index: usize, code: &str) -> Option<(Vec<Part>, Form<'_>)> {
    let (head, body) = code.split_once("{\n")?;
    if !head.ends_with("(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> ")
        || ir::idents(body).any(|s| {
            s.strip_prefix('k')
                .is_some_and(|n| n.parse::<usize>().is_ok())
        })
    {
        return None;
    }
    let (slots, rest) = body.split_once("const ENC: Encoding = ")?;
    let (encoding, tail) = rest.split_once(";\n")?;
    let body = format!("{slots}{tail}");
    let Ex::Seq(parts) = ir::subst_text(&body.into(), &|token| {
        (token.starts_with("0x") || token.ends_with("u32")).then(|| ir::atom(token))
    }) else {
        return None;
    };
    let mut key = Vec::new();
    let mut args = Vec::new();
    for part in parts {
        match part {
            Ex::Text(t) => key.push(Part::Text(t)),
            Ex::Atom(a) => {
                let before = match key.last() {
                    Some(Part::Text(t)) => t.as_ref(),
                    _ => "",
                };
                if let Some(ty) = operand(&a, before) {
                    key.push(Part::Operand(ty));
                    args.push(a);
                } else {
                    key.push(Part::Text(a));
                }
            }
            _ => unreachable!(),
        }
    }
    Some((
        key,
        Form {
            index,
            head,
            encoding,
            args,
        },
    ))
}

/// Emit the helper at the first form in each group, never in hash order.
pub fn render(templates: &[String]) -> String {
    let mut groups: HashMap<Vec<Part>, Vec<Form<'_>>> = HashMap::new();
    for (index, code) in templates.iter().enumerate() {
        if let Some((key, form)) = split(index, code) {
            groups.entry(key).or_default().push(form);
        }
    }
    let mut bodies = templates.to_vec();
    for (key, forms) in groups {
        let [first, _, ..] = forms.as_slice() else {
            continue;
        };
        let name = format!("shared_{}", first.index);
        let mut params = String::new();
        let mut body = String::new();
        let mut varying = Vec::new();
        let mut i = 0;
        for part in key {
            match part {
                Part::Text(text) => body.push_str(&text),
                Part::Operand(ty) => {
                    let value = &first.args[i];
                    if forms.iter().all(|f| f.args[i] == *value) {
                        body.push_str(value);
                    } else {
                        let n = varying.len();
                        let _ = write!(params, ", k{n}: {ty}");
                        let _ = write!(body, "k{n}");
                        varying.push(i);
                    }
                    i += 1;
                }
            }
        }
        for f in &forms {
            let mut call = format!("{}{{\n{name}(word, b, st, {}", f.head, f.encoding);
            for &j in &varying {
                let _ = write!(call, ", {}", f.args[j]);
            }
            call.push_str(")\n}\n");
            bodies[f.index] = call;
        }
        let _ = write!(
            bodies[first.index],
            "\nfn {name}(word: u32, b: &mut Builder, st: &mut St, ENC: Encoding{params}) -> Result<(), LiftError> {{\n{body}"
        );
    }
    bodies.join("\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_differing_operands_become_arguments() {
        let template = |n, slot| {
            format!(
                "pub(super) fn F{n}(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {{\n\
                 const ENC: Encoding = Encoding({n});\n\
                 v[{slot}] = b.konst(Width::new(16), 0x{n});\n\
                 let s1: u128 = pc.wrapping_add(0x{n}u128) & 0xffff;\n\
                 st.set_d(b, {n}u32, v[1], None);\n\
                 return Err(LiftError::Undefined(ENC));\n}}\n"
            )
        };
        let distinct = template(3, 2);
        let text = render(&[template(1, 1), distinct.clone(), template(2, 1)]);
        assert_eq!(text.matches("b.konst(").count(), 2);
        assert!(text.contains(&distinct));
        assert!(text.contains("shared_0(word, b, st, Encoding(1), 0x1, 0x1u128, 1u32)"));
        assert!(text.contains("shared_0(word, b, st, Encoding(2), 0x2, 0x2u128, 2u32)"));
        assert!(text.contains("ENC: Encoding, k0: u128, k1: u128, k2: u32"));
        assert!(text.contains("b.konst(Width::new(16), k0)"));
        assert!(text.contains("pc.wrapping_add(k1) & 0xffff"));
        assert!(text.contains("st.set_d(b, k2, v[1], None)"));
    }
}
