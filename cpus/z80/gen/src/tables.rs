//! The data form of the templates: turns the formatted `generated.rs` the
//! `gen` command wrote, one function per template, into one static `Tab`
//! (`cpus/z80/src/lift/tab.rs`) per distinct template and the dispatch to
//! them. Each statement of a template becomes the `Op` that makes the same
//! call with the same operands, so `tab::run` lifts the same IR the code
//! did. A statement of a shape this does not know fails the pass: the
//! templates are all straight runs of the shapes below.

use std::collections::HashMap;
use std::fmt::Write as _;

/// The statements of a template that only set up names the others use.
const PRELUDE: &[&str] = &[
    "constENC:Encoding=",
    "letw=u128::from(word);",
    "letpc=u128::from(b.pc());",
    "Ok(())",
];

/// `text`, the formatted output of `gen`, in the data form.
///
/// # Errors
///
/// A statement the pass does not know, or a number out of range.
pub fn tables(text: &str) -> Result<String, String> {
    let dispatch = text
        .find("/// The template of `code`")
        .ok_or("no dispatch")?;
    let variant = text.contains("\nmod regs {");
    let first = match text[..dispatch].find("\npub(super) fn ") {
        Some(f) => f + 1,
        None if variant => dispatch,
        None => return Err("no template".into()),
    };
    let head = text[..first]
        .replace(
            "use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};\n\nuse super::rt::{self, Kind, LiftError, St, Target};\n",
            "use relift_ir::{BinOp, CmpOp};\n\nuse super::rt::Kind;\nuse super::tab::{Addr, Op, Tab, Tgt};\n",
        );
    let mut ids: HashMap<String, usize> = HashMap::new();
    let mut of_name: HashMap<String, usize> = HashMap::new();
    let mut statics = String::new();
    for (name, body) in templates(&text[first..dispatch])? {
        let tab = tab_of(&name, &body)?;
        let fresh = ids.len();
        let id = *ids.entry(tab.clone()).or_insert(fresh);
        if id == fresh {
            let _ = writeln!(statics, "/// Template {id}.\nstatic T{id}: Tab = {tab};\n");
        }
        of_name.insert(name, id);
    }
    if variant {
        statics = statics.replace("crate::regs::", "regs::");
    }
    let mut out = head;
    out.push_str(&statics);
    for line in text[dispatch..].lines() {
        let line = line.replace("Option<super::GenFn>", "Option<&'static Tab>");
        match line.trim().split_once(" => ") {
            Some((key, name)) if key.starts_with('(') => {
                let name = name.trim_end_matches(',');
                let id = of_name
                    .get(name)
                    .ok_or_else(|| format!("the dispatch names {name}, which has no template"))?;
                let _ = writeln!(out, "        {key} => &T{id},");
            }
            _ => {
                out.push_str(&line);
                out.push('\n');
            }
        }
    }
    Ok(out)
}

/// The templates of `text`: name and statements, whitespace removed.
fn templates(text: &str) -> Result<Vec<(String, Vec<String>)>, String> {
    let mut out = Vec::new();
    let mut lines = text.lines();
    while let Some(line) = lines.next() {
        let Some(rest) = line.strip_prefix("pub(super) fn ") else {
            if line.trim().is_empty() || line.starts_with("///") {
                continue;
            }
            return Err(format!("outside a template: {line}"));
        };
        let name = rest.split('(').next().unwrap_or_default().to_string();
        let mut body = Vec::new();
        let mut cur = String::new();
        for l in lines.by_ref() {
            if l == "}" {
                break;
            }
            cur.extend(l.chars().filter(|c| !c.is_whitespace()));
            if cur.ends_with(';') || cur == "Ok(())" {
                body.push(std::mem::take(&mut cur));
            }
        }
        if !cur.is_empty() {
            return Err(format!("{name}: an unfinished statement {cur}"));
        }
        out.push((name, body));
    }
    Ok(out)
}

/// Slot counts while a template is read.
#[derive(Default)]
struct Slots {
    v: u32,
    s: u32,
}

impl Slots {
    fn v(&mut self, t: &str) -> Result<u16, String> {
        let n = slot(t, 'v')?;
        self.v = self.v.max(u32::from(n) + 1);
        Ok(n)
    }

    fn s(&mut self, t: &str) -> Result<u16, String> {
        let n = slot(t, 's')?;
        self.s = self.s.max(u32::from(n) + 1);
        Ok(n)
    }

    fn g(&mut self, t: &str) -> Result<String, String> {
        if t == "None" {
            return Ok("None".into());
        }
        let v = t
            .strip_prefix("Some(")
            .and_then(|r| r.strip_suffix(')'))
            .ok_or_else(|| format!("not a guard: {t}"))?;
        Ok(format!("Some({})", self.v(v)?))
    }

    fn addr(&mut self, t: &str) -> Result<String, String> {
        if t == "st.pc()" {
            return Ok("Addr::Pc".into());
        }
        Ok(format!("Addr::S({})", self.s(t)?))
    }
}

/// The index of `t`, a slot name of kind `k` (`v12`, `s3`).
fn slot(t: &str, k: char) -> Result<u16, String> {
    t.strip_prefix(k)
        .filter(|n| !n.is_empty() && n.bytes().all(|c| c.is_ascii_digit()))
        .and_then(|n| n.parse().ok())
        .ok_or_else(|| format!("not a {k} slot: {t}"))
}

/// The value of an integer literal (`13`, `0x1u128`, `0xffff`).
fn num(t: &str) -> Result<u128, String> {
    let s = ["u128", "u64", "u32", "u16", "u8"]
        .iter()
        .find_map(|x| t.strip_suffix(x))
        .unwrap_or(t);
    let r = match s.strip_prefix("0x") {
        Some(h) => u128::from_str_radix(h, 16),
        None => s.parse(),
    };
    r.map_err(|_| format!("not a number: {t}"))
}

fn fit<T: TryFrom<u128>>(t: &str) -> Result<T, String> {
    T::try_from(num(t)?).map_err(|_| format!("out of range: {t}"))
}

/// The width of `Width::new(N)` or `Width::WN`, in bits.
fn width(t: &str) -> Result<u8, String> {
    let n = if let Some(n) = t
        .strip_prefix("Width::new(")
        .and_then(|r| r.strip_suffix(')'))
    {
        num(n)?
    } else {
        num(t
            .strip_prefix("Width::W")
            .ok_or_else(|| format!("not a width: {t}"))?)?
    };
    match u8::try_from(n) {
        Ok(w) if (1..=128).contains(&w) => Ok(w),
        _ => Err(format!("not a width: {t}")),
    }
}

/// `t` against `pat`, whose `{}` stand for the captured parts; the parts, or
/// `None` when it does not match.
fn pat<'a>(t: &'a str, pat: &str) -> Option<Vec<&'a str>> {
    let parts: Vec<&str> = pat.split("{}").collect();
    let mut rest = t.strip_prefix(parts[0])?;
    let mut caps = Vec::new();
    for (k, lit) in parts.iter().enumerate().skip(1) {
        let end = if k + 1 == parts.len() {
            rest.len()
                .checked_sub(lit.len())
                .filter(|&e| &rest[e..] == *lit)?
        } else {
            rest.find(lit)?
        };
        caps.push(&rest[..end]);
        rest = &rest[end + lit.len()..];
    }
    rest.is_empty().then_some(caps)
}

/// The `Tab` expression of template `name`.
fn tab_of(name: &str, body: &[String]) -> Result<String, String> {
    let mut sl = Slots::default();
    let mut ops = Vec::new();
    for st in body {
        if PRELUDE.iter().any(|p| st.starts_with(p)) {
            continue;
        }
        ops.push(op_of(st, &mut sl).map_err(|e| format!("{name}: {st}: {e}"))?);
    }
    let v = u16::try_from(sl.v).map_err(|_| format!("{name}: too many values"))?;
    let s = u16::try_from(sl.s).map_err(|_| format!("{name}: too many scalars"))?;
    Ok(format!(
        "Tab {{ v: {v}, s: {s}, ops: &[{}] }}",
        ops.join(", ")
    ))
}

/// The `Op` of the compact statement `t`.
fn op_of(t: &str, sl: &mut Slots) -> Result<String, String> {
    if let Some(c) = pat(t, "st.set(b,regs::{},{},{});") {
        return Ok(format!(
            "Op::Set(crate::regs::{}, {}, {})",
            reg(c[0])?,
            sl.v(c[1])?,
            sl.g(c[2])?
        ));
    }
    if let Some(c) = pat(t, "st.fetched({},{},None);") {
        return Ok(format!(
            "Op::Fetched({}, {})",
            sl.addr(c[0])?,
            fit::<u32>(c[1])?
        ));
    }
    if let Some(c) = pat(t, "st.cycles(b,{},{});") {
        return Ok(format!(
            "Op::Cycles({}, {})",
            fit::<u32>(c[0])?,
            sl.g(c[1])?
        ));
    }
    if let Some(c) = pat(t, "st.write(b,{},{},{},{});") {
        return Ok(format!(
            "Op::Write({}, {}, {}, {})",
            sl.v(c[0])?,
            sl.v(c[1])?,
            fit::<u32>(c[2])?,
            sl.g(c[3])?
        ));
    }
    if let Some(c) = pat(t, "st.port_out(b,{},{},{},None);") {
        return Ok(format!(
            "Op::PortOut({}, {}, {})",
            sl.v(c[0])?,
            sl.v(c[1])?,
            fit::<u32>(c[2])?
        ));
    }
    if t == "st.halt(b,None);" {
        return Ok("Op::Halt".into());
    }
    if let Some(c) = pat(t, "st.branch(b,Target::{},Kind::{},{});") {
        let tgt = if let Some(a) = pat(c[0], "Const(({})asu16)") {
            if a[0] == "st.pc()" {
                "Tgt::Pc".to_string()
            } else if a[0].starts_with('s') {
                format!("Tgt::S({})", sl.s(a[0])?)
            } else {
                format!("Tgt::N({})", num(a[0])? as u16)
            }
        } else if let Some(a) = pat(c[0], "Dynamic({})") {
            format!("Tgt::Dyn({})", sl.v(a[0])?)
        } else {
            return Err(format!("not a target: {}", c[0]));
        };
        let k = match c[1] {
            "Jump" | "Call" | "Return" => c[1],
            k => return Err(format!("not a kind: {k}")),
        };
        return Ok(format!("Op::Branch({tgt}, Kind::{k}, {})", sl.g(c[2])?));
    }
    if let Some(c) = pat(t, "let{}:u128={};") {
        let d = sl.s(c[0])?;
        let e = c[1];
        if let Some(a) = pat(e, "st.pc().wrapping_add({})&{}") {
            return Ok(format!(
                "Op::PcAdd({d}, {}, {})",
                fit::<u32>(a[0])?,
                fit::<u32>(a[1])?
            ));
        }
        if let Some(a) = pat(e, "(st.pc()>>{})&{}") {
            return Ok(format!(
                "Op::PcShr({d}, {}, {})",
                fit::<u8>(a[0])?,
                fit::<u32>(a[1])?
            ));
        }
        if let Some(a) = pat(e, "st.fetch({})") {
            return Ok(format!("Op::Fetch({d}, {})", sl.s(a[0])?));
        }
        if let Some(a) = pat(e, "rt::sext({},{},{})") {
            return Ok(format!(
                "Op::SSext({d}, {}, {}, {})",
                sl.s(a[0])?,
                fit::<u8>(a[1])?,
                fit::<u8>(a[2])?
            ));
        }
        if let Some(a) = pat(e, "{}.wrapping_add({})&{}") {
            let x = sl.s(a[0])?;
            return Ok(if a[1].starts_with('s') {
                format!("Op::AddS({d}, {x}, {}, {})", sl.s(a[1])?, fit::<u32>(a[2])?)
            } else {
                format!(
                    "Op::AddK({d}, {x}, {}, {})",
                    fit::<u32>(a[1])?,
                    fit::<u32>(a[2])?
                )
            });
        }
        if let Some(a) = pat(e, "({}>>{})&{}") {
            return Ok(format!(
                "Op::Shr({d}, {}, {}, {})",
                sl.s(a[0])?,
                fit::<u8>(a[1])?,
                fit::<u32>(a[2])?
            ));
        }
        if let Some(a) = pat(e, "({}<<{})|{}") {
            return Ok(format!(
                "Op::ShlOr({d}, {}, {}, {})",
                sl.s(a[0])?,
                fit::<u8>(a[1])?,
                sl.s(a[2])?
            ));
        }
        return Err("an unknown scalar expression".into());
    }
    let c = pat(t, "let{}={};").ok_or("an unknown statement")?;
    let d = sl.v(c[0])?;
    let e = c[1];
    if let Some(a) = pat(e, "st.get(b,regs::{})") {
        return Ok(format!("Op::Get({d}, crate::regs::{})", reg(a[0])?));
    }
    if let Some(a) = pat(e, "b.konst({},{})") {
        let w = width(a[0])?;
        return Ok(if a[1].starts_with('s') {
            format!("Op::KonstS({d}, {w}, {})", sl.s(a[1])?)
        } else {
            format!("Op::Konst({d}, {w}, {:#x})", fit::<u64>(a[1])?)
        });
    }
    if let Some(a) = pat(e, "b.extract({},{},{})") {
        return Ok(format!(
            "Op::Extract({d}, {}, {}, {})",
            sl.v(a[0])?,
            fit::<u8>(a[1])?,
            width(a[2])?
        ));
    }
    if let Some(a) = pat(e, "b.bin(BinOp::{},{},{})") {
        return Ok(format!(
            "Op::Bin({d}, BinOp::{}, {}, {})",
            name(a[0])?,
            sl.v(a[1])?,
            sl.v(a[2])?
        ));
    }
    if let Some(a) = pat(e, "b.cmp(CmpOp::{},{},{})") {
        return Ok(format!(
            "Op::Cmp({d}, CmpOp::{}, {}, {})",
            name(a[0])?,
            sl.v(a[1])?,
            sl.v(a[2])?
        ));
    }
    if let Some(a) = pat(e, "b.select({},{},{})") {
        return Ok(format!(
            "Op::Select({d}, {}, {}, {})",
            sl.v(a[0])?,
            sl.v(a[1])?,
            sl.v(a[2])?
        ));
    }
    for (call, op) in [("concat", "Concat"), ("and", "And"), ("or", "Or")] {
        if let Some(a) = pat(e, &format!("b.{call}({{}},{{}})")) {
            return Ok(format!("Op::{op}({d}, {}, {})", sl.v(a[0])?, sl.v(a[1])?));
        }
    }
    for (call, op) in [("sext", "Sext"), ("zext", "Zext")] {
        if let Some(a) = pat(e, &format!("b.{call}({{}},{{}})")) {
            return Ok(format!("Op::{op}({d}, {}, {})", sl.v(a[0])?, width(a[1])?));
        }
    }
    if let Some(a) = pat(e, "b.not({})") {
        return Ok(format!("Op::Not({d}, {})", sl.v(a[0])?));
    }
    if let Some(a) = pat(e, "st.operand(b,{},{},None)") {
        return Ok(format!(
            "Op::Operand({d}, {}, {})",
            sl.addr(a[0])?,
            fit::<u32>(a[1])?
        ));
    }
    if let Some(a) = pat(e, "st.read(b,{},{},{})") {
        return Ok(format!(
            "Op::Read({d}, {}, {}, {})",
            sl.v(a[0])?,
            fit::<u32>(a[1])?,
            sl.g(a[2])?
        ));
    }
    if let Some(a) = pat(e, "st.decide(b,{})") {
        return Ok(format!("Op::Decide({d}, {})", sl.v(a[0])?));
    }
    if let Some(a) = pat(e, "st.port_in(b,{},{},None)") {
        return Ok(format!(
            "Op::PortIn({d}, {}, {})",
            sl.v(a[0])?,
            fit::<u32>(a[1])?
        ));
    }
    if e == "st.ret(b)" {
        return Ok(format!("Op::Ret({d})"));
    }
    Err("an unknown value expression".into())
}

/// A register constant's name.
fn reg(t: &str) -> Result<&str, String> {
    (!t.is_empty()
        && t.bytes()
            .all(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == b'_'))
    .then_some(t)
    .ok_or_else(|| format!("not a register: {t}"))
}

/// An operator variant's name.
fn name(t: &str) -> Result<&str, String> {
    (!t.is_empty() && t.bytes().all(|c| c.is_ascii_alphanumeric()))
        .then_some(t)
        .ok_or_else(|| format!("not an operator: {t}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn statements_become_ops_with_their_slots() {
        let mut sl = Slots::default();
        assert_eq!(
            op_of("letv7=b.extract(v6,7,Width::new(1));", &mut sl).as_deref(),
            Ok("Op::Extract(7, 6, 7, 1)")
        );
        assert_eq!(
            op_of("lets12:u128=st.pc().wrapping_add(0x1u128)&0xffff;", &mut sl).as_deref(),
            Ok("Op::PcAdd(12, 1, 65535)")
        );
        assert_eq!(
            op_of("st.set(b,regs::WZ,v23,Some(v20));", &mut sl).as_deref(),
            Ok("Op::Set(crate::regs::WZ, 23, Some(20))")
        );
        assert_eq!(
            op_of(
                "st.branch(b,Target::Const((s22)asu16),Kind::Jump,Some(v20));",
                &mut sl
            )
            .as_deref(),
            Ok("Op::Branch(Tgt::S(22), Kind::Jump, Some(20))")
        );
        assert_eq!(
            op_of("letv3=b.zext(v2,Width::W128);", &mut sl).as_deref(),
            Ok("Op::Zext(3, 2, 128)")
        );
        assert_eq!((sl.v, sl.s), (24, 23));
    }

    #[test]
    fn an_unknown_statement_fails() {
        let mut sl = Slots::default();
        assert!(op_of("letv1=b.mystery(v0);", &mut sl).is_err());
        assert!(op_of("letv1=b.konst(Width::new(8),s2+1);", &mut sl).is_err());
    }

    #[test]
    fn equal_templates_share_one_table_and_the_dispatch_points_at_it() {
        let text = "//! h\n\nuse relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};\n\nuse super::rt::{self, Kind, LiftError, St, Target};\nuse crate::regs;\n\npub(super) fn Op00(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {\n    let v1 = st.get(b, regs::A);\n    Ok(())\n}\n\npub(super) fn Op01(word: u32, b: &mut Builder, st: &mut St) -> Result<(), LiftError> {\n    let v1 = st.get(b, regs::A);\n    Ok(())\n}\n/// The template of `code` in group `group`.\npub(super) fn template(group: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (group, code) {\n        (0, 0x00) => Op00,\n        (0, 0x01) => Op01,\n        _ => return None,\n    })\n}\n";
        let out = tables(text).expect("tables");
        assert!(
            out.contains(
                "static T0: Tab = Tab { v: 2, s: 0, ops: &[Op::Get(1, crate::regs::A)] };"
            )
        );
        assert!(!out.contains("T1"));
        assert!(out.contains("(0, 0x00) => &T0,\n        (0, 0x01) => &T0,"));
        assert!(out.contains("-> Option<&'static Tab>"));
    }
}
