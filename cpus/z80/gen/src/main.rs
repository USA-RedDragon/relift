//! Generates the Z80 lifting templates in `cpus/z80/src/lift/generated.rs`
//! from the Sail model in `cpus/z80/sail/z80.sail`: one template per opcode
//! of every page, one per interrupt entry and one for a lone prefix. Run it
//! only to regenerate; normal builds use the committed output.
//!
//! ```text
//! relift-cpu-z80-gen gen SAIL_LIB MODEL [--variant NAME] > OUT
//! relift-cpu-z80-gen try SAIL_LIB MODEL [--variant NAME] OPCODE...
//! relift-cpu-z80-gen tables FILE
//! ```
//!
//! With `--variant NAME` the model is `MODEL` and then the overlay
//! `NAME.sail` beside it (`--overlay FILE` names another file): an overlay
//! clause wins over the model's clause for the same opcodes (the ED
//! catch-all included), a redefined function or `val` replaces the
//! model's, and a `register` adds a register (a slot after the base slots).
//! An overlay may give the DD, FD, DDCB and FDCB pages clauses of their own
//! (`__DecodeZ80_DD`, `__DecodeZ80_FD`, `__DecodeZ80_DDCB`,
//! `__DecodeZ80_FDCB`), which win over the clause those pages take from the
//! base or CB page. `gen` then writes only the templates that differ from
//! the model's (`src/lift/generated_NAME.rs`).
//!
//! `tables` rewrites the formatted output of `gen` in place in the data form
//! the lifter runs (`tables.rs`).
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL` is
//! `cpus/z80/sail/z80.sail`.
//!
//! `OPCODE` is a hex byte with an optional group prefix: `3c`, `cb7e`,
//! `ed b0`, `dd34`, `fd21`, `ddcb06`, `fdcbfe`, `irq0` to `irq3` or
//! `lonedd`.

mod cut;
mod tables;

use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use relift_cpu_z80::Group;
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::{EXTRA, GROUP, LIVE, Z80};

/// Every group, in the order of their numbers.
const ALL: [Group; 9] = [
    Group::Base,
    Group::Cb,
    Group::Ed,
    Group::Dd,
    Group::Fd,
    Group::Ddcb,
    Group::Fdcb,
    Group::Accept,
    Group::Lone,
];

/// The name prefix of a group's templates.
fn name(g: Group) -> &'static str {
    match g {
        Group::Base => "Op",
        Group::Cb => "Cb",
        Group::Ed => "Ed",
        Group::Dd => "Dd",
        Group::Fd => "Fd",
        Group::Ddcb => "Ddcb",
        Group::Fdcb => "Fdcb",
        Group::Accept => "Irq",
        Group::Lone => "Lone",
    }
}

/// The prefix `try` reads.
fn prefix(g: Group) -> &'static str {
    match g {
        Group::Base => "",
        Group::Accept => "irq",
        Group::Lone => "lone",
        g => name(g),
    }
}

/// The Sail decode function.
fn decoder(g: Group) -> &'static str {
    match g {
        Group::Base | Group::Dd | Group::Fd => "__DecodeZ80",
        Group::Cb | Group::Ddcb | Group::Fdcb => "__DecodeZ80_CB",
        Group::Ed => "__DecodeZ80_ED",
        Group::Accept => "__Z80_Accept",
        Group::Lone => "__Z80_Lone",
    }
}

/// The decode function an overlay may give a prefixed page of its own.
fn own_decoder(g: Group) -> Option<&'static str> {
    match g {
        Group::Dd => Some("__DecodeZ80_DD"),
        Group::Fd => Some("__DecodeZ80_FD"),
        Group::Ddcb => Some("__DecodeZ80_DDCB"),
        Group::Fdcb => Some("__DecodeZ80_FDCB"),
        _ => None,
    }
}

/// The decode function whose clause `code` of `g` runs in `m`: the page's
/// own when `m` has one with a clause for `code`, else the shared one.
fn decoder_in(m: &Model, g: Group, code: u8) -> &'static str {
    own_decoder(g)
        .filter(|f| {
            stage::clauses(m, f, 8)
                .iter()
                .any(|c| (u64::from(code) ^ c.value) & c.mask == 0)
        })
        .unwrap_or_else(|| decoder(g))
}

/// The model's `Page`.
pub fn page(g: Group) -> u8 {
    match g {
        Group::Base | Group::Lone => 0,
        Group::Cb => 1,
        Group::Ed => 2,
        Group::Dd => 3,
        Group::Fd => 4,
        Group::Ddcb => 5,
        Group::Fdcb => 6,
        Group::Accept => 7,
    }
}

/// The codes of a group.
fn codes(g: Group) -> Vec<u8> {
    match g {
        Group::Base | Group::Dd | Group::Fd => (0..=255u8)
            .filter(|c| !matches!(c, 0xCB | 0xDD | 0xED | 0xFD))
            .collect(),
        Group::Accept => (0..4).collect(),
        Group::Lone => vec![0xDD, 0xFD],
        _ => (0..=255u8).collect(),
    }
}

/// One template: its group, code and the decode function it runs.
#[derive(Clone, Copy)]
struct Op {
    group: Group,
    code: u8,
    dec: &'static str,
}

impl Op {
    fn all() -> Vec<Op> {
        ALL.iter()
            .flat_map(|&group| {
                codes(group).into_iter().map(move |code| Op {
                    group,
                    code,
                    dec: decoder(group),
                })
            })
            .collect()
    }

    /// The same template, with the decode function it runs in `m`.
    fn on(self, m: &Model) -> Op {
        Op {
            dec: decoder_in(m, self.group, self.code),
            ..self
        }
    }

    fn parse(s: &str) -> Option<Op> {
        let s = s.replace(' ', "").to_ascii_lowercase();
        let group = ALL
            .iter()
            .filter(|g| s.starts_with(&prefix(**g).to_ascii_lowercase()))
            .max_by_key(|g| prefix(**g).len())?;
        let code = u8::from_str_radix(&s[prefix(*group).len()..], 16).ok()?;
        codes(*group).contains(&code).then_some(Op {
            group: *group,
            code,
            dec: decoder(*group),
        })
    }
}

impl Form for Op {
    fn name(&self) -> String {
        format!("{}{:02X}", name(self.group), self.code)
    }

    fn mask(&self) -> u64 {
        if self.group == Group::Accept {
            0x3
        } else {
            0xFF
        }
    }

    fn value(&self) -> u64 {
        u64::from(self.code)
    }

    fn word_bits(&self) -> u32 {
        if self.group == Group::Accept { 2 } else { 8 }
    }

    fn group(&self) -> Option<&'static str> {
        Some(self.dec)
    }

    fn reachable(&self, _known: u64, _value: u64) -> bool {
        true
    }
}

fn load(lib: &str, path: &str) -> Result<Model, String> {
    let model = Path::new(path);
    let dir = model.parent().unwrap_or(Path::new("."));
    let file = model
        .file_name()
        .and_then(|f| f.to_str())
        .ok_or_else(|| format!("{path}: not a file"))?;
    Model::load(Path::new(lib), dir, &[file]).map_err(|e| format!("{path}: {e}"))
}

/// A model and the registers its overlay added (name and width).
struct Loaded {
    m: Model,
    extra: Vec<(String, u32)>,
}

/// `path` and then the overlay `overlay`.
fn load_variant(lib: &str, path: &str, overlay: &Path) -> Result<Loaded, String> {
    let mut m = load(lib, path)?;
    let before: std::collections::HashSet<String> = m.registers.keys().cloned().collect();
    let text =
        std::fs::read_to_string(overlay).map_err(|e| format!("{}: {e}", overlay.display()))?;
    m.overlay_text(&text);
    let extra = overlay_registers(&text)
        .into_iter()
        .filter(|r| !before.contains(r))
        .map(|r| {
            let ty = &m.registers[&r].0;
            ty.strip_prefix("bits(")
                .and_then(|w| w.strip_suffix(')'))
                .and_then(|w| w.trim().parse().ok())
                .map(|w| (r.clone(), w))
                .ok_or_else(|| format!("{}: register {r}: not bits(N): {ty}", overlay.display()))
        })
        .collect::<Result<_, _>>()?;
    Ok(Loaded { m, extra })
}

/// The names of the registers `text` declares, in order.
fn overlay_registers(text: &str) -> Vec<String> {
    text.lines()
        .filter_map(|l| l.strip_prefix("register "))
        .filter_map(|r| r.split(':').next())
        .map(|r| r.trim().to_string())
        .collect()
}

fn one(m: &Model, o: &Op) -> Result<stage::Template, String> {
    let o = o.on(m);
    GROUP.with(|g| g.set(o.group));
    LIVE.with(|l| l.set(false));
    stage::template::<Z80>(m, &o)
}

/// The live form of `o`'s template (operands read when it runs), named
/// with an `L` suffix; `None` when the template reads no operand.
fn one_live(m: &Model, o: &Op, fixed: &stage::Template) -> Result<Option<String>, String> {
    if !fixed.code.contains("st.fetch(") {
        return Ok(None);
    }
    let o = o.on(m);
    GROUP.with(|g| g.set(o.group));
    LIVE.with(|l| l.set(true));
    let t = stage::template::<Z80>(m, &o);
    LIVE.with(|l| l.set(false));
    let name = o.name();
    Ok(Some(t?.code.replacen(
        &format!("fn {name}("),
        &format!("fn {name}L("),
        1,
    )))
}

const HEADER: &str = "\
//! Generated by relift-cpu-z80-gen from `cpus/z80/sail/z80.sail`: one
//! lifting template per opcode of every page, per interrupt entry and for
//! a lone prefix. Do not edit; see `cpus/z80/gen/README.md` to regenerate.

#![allow(non_snake_case, unused, clippy::all)]

use relift_ir::{BinOp, Builder, CmpOp, UnOp, Width};

use super::rt::{self, Kind, LiftError, St, Target};
use crate::regs;

";

/// One template's code and its live form's.
struct Made {
    op: Op,
    code: String,
    live: Option<String>,
}

/// Every template of `m`.
fn make(m: &Model) -> Result<Vec<Made>, String> {
    let ops = Op::all();
    let mut made = Vec::new();
    let mut failed = Vec::new();
    for o in &ops {
        match one(m, o) {
            Ok(t) => {
                let live = match one_live(m, o, &t) {
                    Ok(l) => l,
                    Err(e) => {
                        failed.push(format!("{} (live): {e}", o.name()));
                        None
                    }
                };
                made.push(Made {
                    op: *o,
                    code: t.code,
                    live,
                });
            }
            Err(e) => failed.push(format!("{}: {e}", o.name())),
        }
    }
    for g in ALL {
        let n = ops.iter().filter(|o| o.group == g).count();
        eprintln!("{}: {n} templates", name(g));
    }
    eprintln!(
        "{} templates generated, {} live, {} failed",
        ops.len() - failed.len(),
        made.iter().filter(|t| t.live.is_some()).count(),
        failed.len()
    );
    if !failed.is_empty() {
        return Err(failed.join("\n"));
    }
    Ok(made)
}

/// The generated file: `header`, the templates `made` and their dispatch,
/// then `tail`.
fn render(header: &str, made: &[Made], tail: &str) -> String {
    let mut out = String::from(header);
    let mut body = String::new();
    for t in made {
        body.push_str(&t.code);
        body.push('\n');
        if let Some(code) = &t.live {
            body.push_str(code);
            body.push('\n');
        }
    }
    out.push_str(
        "/// The templates.\n#[derive(Clone, Copy, Debug, PartialEq, Eq)]\npub enum Encoding {\n",
    );
    for t in made {
        let _ = writeln!(out, "    /// `{}`.\n    {},", t.op.name(), t.op.name());
    }
    out.push_str("}\n\n");
    out.push_str(&body);
    out.push_str("/// The template of `code` in group `group` (0 base, 1 CB, 2 ED, 3 DD, 4 FD, 5 DDCB, 6 FDCB, 7 interrupt entry, 8 lone prefix).\n");
    out.push_str(
        "pub(super) fn template(group: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (group, code) {\n",
    );
    for t in made {
        let o = t.op;
        let _ = writeln!(
            out,
            "        ({}, {:#04x}) => {},",
            o.group as u8,
            o.code,
            o.name()
        );
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    out.push_str("/// The live template of `code` in group `group` (operands read when it runs), for the templates that read operands.\n");
    out.push_str(
        "pub(super) fn template_live(group: u8, code: u8) -> Option<super::GenFn> {\n    Some(match (group, code) {\n",
    );
    for t in made.iter().filter(|t| t.live.is_some()) {
        let o = t.op;
        let _ = writeln!(
            out,
            "        ({}, {:#04x}) => {}L,",
            o.group as u8,
            o.code,
            o.name()
        );
    }
    out.push_str("        _ => return None,\n    })\n}\n");
    out.push_str(tail);
    out
}

fn generate(m: &Model) -> Result<String, String> {
    Ok(render(HEADER, &make(m)?, ""))
}

/// The file of variant `variant` (overlay `overlay`): the templates of
/// `var` that differ from those of `base`, and the registers it adds.
fn generate_variant(
    base: &Model,
    var: &Loaded,
    variant: &str,
    overlay: &str,
) -> Result<String, String> {
    EXTRA.with(|x| x.borrow_mut().clear());
    let old = make(base)?;
    EXTRA.with(|x| *x.borrow_mut() = var.extra.clone());
    let new = make(&var.m);
    EXTRA.with(|x| x.borrow_mut().clear());
    let differ: Vec<Made> = new?
        .into_iter()
        .zip(&old)
        .filter(|(n, o)| n.code != o.code || n.live != o.live)
        .map(|(n, _)| n)
        .collect();
    eprintln!("{variant}: {} templates differ from the base", differ.len());
    let header = format!(
        "\
//! Generated by relift-cpu-z80-gen from `cpus/z80/sail/z80.sail` and the\n\
//! {variant} overlay `{overlay}`: the templates that differ from\n\
//! the base model's. Do not edit; see `cpus/z80/gen/README.md` to\n\
//! regenerate.\n\
\n\
#![allow(non_snake_case, unused, clippy::all)]\n\
\n\
use relift_ir::{{BinOp, Builder, CmpOp, UnOp, Width}};\n\
\n\
use super::rt::{{self, Kind, LiftError, St, Target}};\n\
\n"
    );
    let mut tail = String::from(
        "/// The registers the overlay adds, in slots after the base model's.\npub(super) static EXTRA: [relift_ir::RegDecl; ",
    );
    let _ = writeln!(tail, "{}] = [", var.extra.len());
    for (r, w) in &var.extra {
        let _ = writeln!(
            tail,
            "    relift_ir::RegDecl {{\n        name: \"{}\",\n        width: relift_ir::Width::new({w}),\n    }},",
            r.to_ascii_lowercase()
        );
    }
    tail.push_str("];\n\n/// The base registers and the overlay's.\nmod regs {\n    pub(super) use crate::regs::*;\n");
    for (k, (r, _)) in var.extra.iter().enumerate() {
        let _ = writeln!(
            tail,
            "    /// `{}`.\n    pub(super) const {}: relift_ir::Reg = relift_ir::Reg(crate::regs::DECLS.len() as u16 + {k});",
            r.to_ascii_lowercase(),
            r.to_ascii_uppercase()
        );
    }
    tail.push_str("}\n");
    Ok(render(&header, &differ, &tail))
}

/// The `--variant NAME` and `--overlay FILE` options of `args`, removed
/// from it: the variant's name and overlay file, when given.
fn variant_of(args: &mut Vec<String>) -> Result<Option<(String, PathBuf)>, String> {
    let mut take = |flag: &str| -> Result<Option<String>, String> {
        match args.iter().position(|a| a == flag) {
            Some(i) if i + 1 < args.len() => {
                let v = args.remove(i + 1);
                args.remove(i);
                Ok(Some(v))
            }
            Some(_) => Err(format!("{flag} needs a value")),
            None => Ok(None),
        }
    };
    let variant = take("--variant")?;
    let overlay = take("--overlay")?;
    Ok(match (variant, overlay) {
        (None, None) => None,
        (v, o) => {
            let model = args.get(3).ok_or("no MODEL")?;
            let dir = Path::new(model).parent().unwrap_or(Path::new("."));
            let v = v.unwrap_or_else(|| "overlay".into());
            let o = o.map_or_else(|| dir.join(format!("{v}.sail")), PathBuf::from);
            Some((v, o))
        }
    })
}

fn main() -> ExitCode {
    let mut args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-z80-gen gen SAIL_LIB MODEL [--variant NAME] [--overlay FILE] | try SAIL_LIB MODEL [--variant NAME] [--overlay FILE] OPCODE... | tables FILE"
        );
        ExitCode::from(2)
    };
    if let (Some("tables"), Some(path)) = (args.get(1).map(String::as_str), args.get(2)) {
        let done = std::fs::read_to_string(path)
            .map_err(|e| e.to_string())
            .and_then(|t| tables::tables(&t))
            .and_then(|t| {
                relift_cache::write_if_changed(Path::new(path), t.as_bytes())
                    .map_err(|e| e.to_string())
            });
        return match done {
            Ok(_) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{path}: {e}");
                ExitCode::FAILURE
            }
        };
    }
    let variant = match variant_of(&mut args) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("{e}");
            return usage();
        }
    };
    if args.len() < 4 {
        return usage();
    }
    let m = match load(&args[2], &args[3]) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    let var = match &variant {
        Some((_, overlay)) => match load_variant(&args[2], &args[3], overlay) {
            Ok(v) => Some(v),
            Err(e) => {
                eprintln!("{e}");
                return ExitCode::FAILURE;
            }
        },
        None => None,
    };
    match args[1].as_str() {
        "gen" => {
            let text = match (&variant, &var) {
                (Some((name, overlay)), Some(v)) => {
                    let shown = overlay
                        .strip_prefix(std::env::current_dir().unwrap_or_default())
                        .unwrap_or(overlay);
                    generate_variant(&m, v, name, &shown.display().to_string())
                }
                _ => generate(&m),
            };
            match text {
                Ok(text) => {
                    print!("{text}");
                    ExitCode::SUCCESS
                }
                Err(e) => {
                    eprintln!("{e}");
                    ExitCode::FAILURE
                }
            }
        }
        "try" => {
            if let Some(v) = &var {
                EXTRA.with(|x| *x.borrow_mut() = v.extra.clone());
            }
            let m = var.as_ref().map_or(&m, |v| &v.m);
            for a in &args[4..] {
                let Some(o) = Op::parse(a) else {
                    println!("{a}: not an opcode");
                    continue;
                };
                match one(m, &o) {
                    Ok(t) => println!("{}", t.code),
                    Err(e) => println!("{}: {e}", o.name()),
                }
            }
            ExitCode::SUCCESS
        }
        _ => usage(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MODEL: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../sail/z80.sail");
    const FIXTURE: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/testdata/overlay.sail");

    /// The Sail library (`cpus/arm64/gen/fetch-sail.sh DIR` gives `DIR/lib`),
    /// from `RELIFT_SAIL_LIB`; `None` skips the test.
    fn lib() -> Option<String> {
        let lib = std::env::var("RELIFT_SAIL_LIB").ok();
        if lib.is_none() {
            eprintln!("skipped: RELIFT_SAIL_LIB is not set");
        }
        lib
    }

    fn code(m: &Model, op: &str) -> String {
        one(m, &Op::parse(op).expect(op)).expect(op).code
    }

    fn var_code(v: &Loaded, op: &str) -> String {
        EXTRA.with(|x| *x.borrow_mut() = v.extra.clone());
        let c = code(&v.m, op);
        EXTRA.with(|x| x.borrow_mut().clear());
        c
    }

    #[test]
    fn overlay_clauses_and_hooks_change_only_the_variant() {
        let Some(lib) = lib() else { return };
        let base = load(&lib, MODEL).expect("model");
        let var = load_variant(&lib, MODEL, Path::new(FIXTURE)).expect("overlay");
        assert_eq!(var.extra, vec![("ZB".to_string(), 8)]);

        assert!(code(&base, "00").contains("st.cycles(b, 4,"));
        assert!(var_code(&var, "00").contains("st.cycles(b, 9,"));

        assert!(code(&base, "ed77").contains("st.cycles(b, 8,"));
        assert!(var_code(&var, "ed77").contains("st.cycles(b, 13,"));
        assert_eq!(code(&base, "ed76"), var_code(&var, "ed76"));

        assert_ne!(code(&base, "dd09"), var_code(&var, "dd09"));
        assert!(var_code(&var, "dd09").contains("st.cycles(b, 13,"));
        assert_eq!(code(&base, "fd09"), var_code(&var, "fd09"));
        assert_eq!(code(&base, "09"), var_code(&var, "09"));

        let ld = var_code(&var, "7e");
        assert!(ld.contains("regs::ZB"), "{ld}");
        assert!(
            ld.contains("Width::new(24)") || ld.contains("Width::W24") || ld.contains("concat"),
            "{ld}"
        );
        assert!(!code(&base, "7e").contains("regs::ZB"));
        assert!(var_code(&var, "c5").contains("regs::ZB"));
        assert_eq!(code(&base, "3c"), var_code(&var, "3c"));

        let fresh = load(&lib, MODEL).expect("model");
        for op in ["00", "7e", "c5", "ed77", "dd09", "irq3", "lonedd"] {
            assert_eq!(code(&base, op), code(&fresh, op), "{op}");
        }
    }

    #[test]
    fn a_variant_file_holds_only_the_templates_that_differ() {
        let Some(lib) = lib() else { return };
        let base = load(&lib, MODEL).expect("model");
        let var = load_variant(&lib, MODEL, Path::new(FIXTURE)).expect("overlay");
        let text = generate_variant(&base, &var, "fixture", "overlay.sail").expect("gen");
        assert!(text.contains("pub(super) fn Op00("));
        assert!(text.contains("pub(super) fn Ed77("));
        assert!(text.contains("pub(super) fn Dd09("));
        assert!(text.contains("pub(super) fn Op7E("));
        assert!(!text.contains("pub(super) fn Op3C("));
        assert!(!text.contains("pub(super) fn Fd09("));
        assert!(text.contains("name: \"zb\""));
        let data = tables::tables(&text).expect("tables");
        assert!(data.contains("Op::Get(") && data.contains(", regs::ZB)"));
        assert!(data.contains("pub(super) const ZB: relift_ir::Reg"));
        assert!(!data.contains("crate::regs::ZB"));
    }

    #[test]
    fn an_empty_overlay_gives_an_empty_variant() {
        let Some(lib) = lib() else { return };
        let base = load(&lib, MODEL).expect("model");
        let r800 = concat!(env!("CARGO_MANIFEST_DIR"), "/../sail/r800.sail");
        let var = load_variant(&lib, MODEL, Path::new(r800)).expect("overlay");
        let text = generate_variant(&base, &var, "r800", "cpus/z80/sail/r800.sail").expect("gen");
        assert!(!text.contains("-> Result<(), LiftError>"));
        let data = tables::tables(&text).expect("tables");
        assert!(data.contains("pub(super) static EXTRA: [relift_ir::RegDecl; 0]"));
    }
}
