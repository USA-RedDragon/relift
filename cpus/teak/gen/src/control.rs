use relift_sail::{
    ast::Expr,
    eval::{Cpu, Gen, R},
    model::Model,
    stage::{self, Form, Line, Stage},
    value::V,
};
use std::fmt::Write;

#[derive(Default)]
struct Teak;

impl Cpu for Teak {
    fn cut(g: &mut Gen<'_, Self>, name: &str, args: &[V], _: Option<u32>) -> R<Option<V>> {
        if name != "Branch" {
            return Ok(None);
        }
        let [
            address,
            relative,
            cc,
            V::Bits(_, lo),
            V::Bits(_, hi),
            V::Bits(_, invert),
        ] = args
        else {
            panic!("branch arguments")
        };
        g.used_cut.insert("Branch");
        let addr = g.sx(address)?;
        let rel = g.sx(relative)?;
        let code = g.sx(cc)?;
        g.effect(format!("let table = [{lo:#x}u128, {hi:#x}u128];"));
        g.effect(format!(
            "let mask = table[({code} >> 3) as usize] >> (12 * ({code} & 7)) & 0xfff;"
        ));
        g.effect(format!("let clear = {invert:#x}u128 >> {code} & 1 != 0;"));
        g.effect(format!(
            "*next = branch(b, *next, {addr}, {rel}, mask, clear);"
        ));
        Ok(Some(V::Unit))
    }

    fn assign_reg(g: &mut Gen<'_, Self>, name: &str, value: &V) -> Option<R<()>> {
        Some(g.sx(value).map(|v| {
            g.used_cut.insert("STATE");
            g.effect(format!("write(b, {name}, {v});"));
        }))
    }
}

impl Stage for Teak {
    const MAX_SPLIT: u32 = 0;
}

struct Control(stage::DecodeClause, u32);

impl Form for Control {
    fn name(&self) -> String {
        format!("control_{}", self.0.index)
    }
    fn mask(&self) -> u64 {
        self.0.mask
    }
    fn value(&self) -> u64 {
        self.0.value
    }
    fn word_bits(&self) -> u32 {
        self.1
    }
    fn group(&self) -> Option<&'static str> {
        Some("control")
    }
    fn reachable(&self, _: u64, _: u64) -> bool {
        true
    }
}

pub fn generate() -> String {
    let mut model = Model::default();
    model.load_text(include_str!("../teak.sail"));
    model.load_text(include_str!("../control.sail"));
    let mut out = String::from(
        "use super::*;\n\npub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {\n    let w = u128::from(word);\n    match id {\n",
    );
    for bits in [16, 32] {
        let rows = model.decode_rows(&format!("encdec{bits}"), bits).unwrap();
        let mut ids = Vec::new();
        let mut clauses = Vec::new();
        for r in rows {
            let Expr::Call(ctor, _) = &r.value else {
                panic!("constructor")
            };
            let id = ctor[1..4].parse::<usize>().unwrap();
            if !matches!(id, 0 | 104 | 105 | 120..=127 | 166 | 167 | 207..=210 | 212 | 232..=235 | 237 | 307..=309 | 314..=316)
            {
                continue;
            }
            ids.push(id);
            clauses.push((
                r.raw.clone(),
                r.clause(Expr::Call("execute".into(), vec![r.value.clone()])),
            ));
        }
        model.define("control", clauses);
        for p in stage::clauses(&model, "control", bits) {
            let id = ids[p.index];
            let template = stage::template::<Teak>(&model, &Control(p, bits)).unwrap();
            writeln!(out, "        {id} => {{").unwrap();
            for line in template.lines {
                if let Line::Stmt(s) = line {
                    writeln!(
                        out,
                        "            {}",
                        s.to_string().replace("(w >> 0)", "w")
                    )
                    .unwrap();
                }
            }
            out.push_str("        }\n");
        }
    }
    out.push_str("        _ => return false,\n    }\n    true\n}\n");
    out.replace("=> {\n        }", "=> {}")
}

#[test]
fn control_templates_are_current() {
    assert_eq!(generate(), include_str!("../../src/lift/control.rs"));
}
