use relift_sail::{
    ast::Expr,
    eval::{Cpu, Gen, R},
    model::Model,
    stage::{self, Form, Line, Stage},
    value::{K, V},
};
use std::fmt::Write;

#[derive(Default)]
struct Teak;

impl Cpu for Teak {
    fn cut(g: &mut Gen<'_, Self>, name: &str, args: &[V], _: Option<u32>) -> R<Option<V>> {
        match name {
            "SetPc" => {
                let v = g.dx(&args[0])?;
                g.effect(format!("*next = Next::Dynamic({v});"));
                Ok(Some(V::Unit))
            }
            "DirectExit" => {
                let addr = g.sx(&args[0])?;
                let rel = g.sx(&args[1])?;
                let cond = g.dx(&args[2])?;
                let always = g.sx(&args[3])?;
                g.effect(format!(
                    "*next = transfer(b, *next, {addr}, {rel}, {cond}, {always});"
                ));
                Ok(Some(V::Unit))
            }
            "BeginGuard" => {
                let c = g.dx(&args[0])?;
                g.effect(format!("let guard = ({c}, b.writes.clone());"));
                Ok(Some(V::Unit))
            }
            "EndGuard" => {
                g.effect("b.merge(guard);".to_string());
                Ok(Some(V::Unit))
            }
            "CheckLoop" => {
                let c = g.dx(&args[0])?;
                g.effect(format!("b.intrinsic(\"teak_check_loop\", &[{c}], None);"));
                Ok(Some(V::Unit))
            }
            "LoadIf" => {
                let c = g.dx(&args[0])?;
                let a = g.dx(&args[1])?;
                Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.intrinsic(\"teak_read_if\", &[{c}, {a}], Some(Width::W16))"),
                )))
            }
            "StoreIf" => {
                let c = g.dx(&args[0])?;
                let a = g.dx(&args[1])?;
                let v = g.dx(&args[2])?;
                g.effect(format!(
                    "b.intrinsic(\"teak_store_if\", &[{c}, {a}, {v}], None);"
                ));
                Ok(Some(V::Unit))
            }
            "WriteAddress" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!(
                    "b.set([AR0, AR1, ARP0, ARP1, ARP2, ARP3][{i} as usize], {v});"
                ));
                Ok(Some(V::Unit))
            }
            "WriteBus" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("write_slot(b, {i}, {v});"));
                Ok(Some(V::Unit))
            }
            "NextWord" => Ok(Some(g.dy(K::Bits(32), "b.next_word(*next)".to_string()))),
            "ProgramRead" => {
                let a = g.dx(&args[0])?;
                Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.intrinsic(\"teak_program_read\", &[{a}], Some(Width::W16))"),
                )))
            }
            "ProgramWrite" => {
                let a = g.dx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!(
                    "b.intrinsic(\"teak_program_write\", &[{a}, {v}], None);"
                ));
                Ok(Some(V::Unit))
            }
            "MoveSource" => {
                let r = g.sx(&args[0])?;
                Ok(Some(g.dy(K::Bits(16), format!("move_read(b, {r})"))))
            }
            "MoveDestination" => {
                let r = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("move_write(b, {r}, {v});"));
                Ok(Some(V::Unit))
            }
            "ReadAr" => {
                let r = g.sx(&args[0])?;
                Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.get([AR0, AR1][{r} as usize])"),
                )))
            }
            "CheckOffset" => {
                let v = g.dx(&args[0])?;
                g.effect(format!(
                    "b.intrinsic(\"teak_check_minus_modulo\", &[{v}], None);"
                ));
                Ok(Some(V::Unit))
            }
            "ReadArp" => {
                let r = g.sx(&args[0])?;
                Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.get([ARP0, ARP1, ARP2, ARP3][{r} as usize])"),
                )))
            }
            "ReadRn" => {
                let r = g.sx(&args[0])?;
                Ok(Some(
                    g.dy(K::Bits(16), format!("b.get(alu::RN[{r} as usize])")),
                ))
            }
            "WriteRn" => {
                let r = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("b.set(alu::RN[{r} as usize], {v});"));
                Ok(Some(V::Unit))
            }
            "reverseWord" => {
                let x = g.dx(&args[0])?;
                Ok(Some(
                    g.dy(K::Bits(16), format!("b.un(UnOp::BitReverse, {x})")),
                ))
            }
            "leadingZeros" => {
                let x = g.dx(&args[0])?;
                let wide = g.dy(K::Bits(64), format!("b.un(UnOp::Clz, {x})"));
                let count = g.dx(&wide)?;
                Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.trunc({count}, Width::new(16))"),
                )))
            }
            "ProductParts" => {
                let i = g.sx(&args[0])?;
                let fields = [("P", 32), ("PE", 16), ("PS", 16)]
                    .into_iter()
                    .map(|(base, width)| {
                        g.dy(
                            K::Bits(width),
                            format!("b.get([{base}0, {base}1][{i} as usize])"),
                        )
                    })
                    .collect();
                Ok(Some(V::tuple(fields)))
            }
            "WriteBusFlags" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                let f = g.dx(&args[2])?;
                g.effect(format!("b.set(FLAGS, {f});"));
                g.effect(format!("write_slot(b, {i}, {v});"));
                Ok(Some(V::Unit))
            }
            "ReadAcc" => {
                let i = g.sx(&args[0])?;
                Ok(Some(
                    g.dy(K::Bits(64), format!("b.get(alu::ACC[{i} as usize])")),
                ))
            }
            "WriteAcc" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("b.set(alu::ACC[{i} as usize], {v});"));
                Ok(Some(V::Unit))
            }
            "ReadBus" => {
                let i = g.sx(&args[0])?;
                Ok(Some(g.dy(K::Bits(16), format!("read_slot(b, {i})"))))
            }
            "DataRead" => {
                let addr = g.dx(&args[0])?;
                g.used_cut.insert("DataRead");
                Ok(Some(g.dy(K::Bits(16), format!("data_read(b, {addr})"))))
            }
            "DataWrite" => {
                let addr = g.dx(&args[0])?;
                let val = g.dx(&args[1])?;
                g.used_cut.insert("DataWrite");
                g.effect(format!("data_write(b, {addr}, {val});"));
                Ok(Some(V::Unit))
            }
            "BusInput" => Ok(Some(g.dy(K::Bits(16), "input".to_string()))),
            "BusOutput" => {
                let v = g.dx(&args[0])?;
                g.effect(v.to_string());
                Ok(Some(V::Unit))
            }
            _ => Ok(None),
        }
    }

    fn read_reg(g: &mut Gen<'_, Self>, name: &str) -> Option<R<V>> {
        let width = match name {
            "P0" | "P1" => 32,
            "REP" | "LOOP0START" | "LOOP0END" | "LOOP0HIGH" | "LOOP1START" | "LOOP1END"
            | "LOOP1HIGH" | "LOOP2START" | "LOOP2END" | "LOOP2HIGH" | "LOOP3START" | "LOOP3END"
            | "LOOP3HIGH" => 16,
            "A1S" | "B1S" => 64,
            "AR0" | "AR1" | "ARP0" | "ARP1" | "ARP2" | "ARP3" | "R0B" | "R1B" | "R4B" | "R7B"
            | "STEPIB" | "STEPJB" | "MODIB" | "MODJB" | "STEPI0B" | "STEPJ0B" | "REPCS"
            | "SFLAGS" | "SFC1" | "SPCMHI" | "SPS0" | "SPS1" | "SPAGE" | "SM0" | "SM1" | "SM2"
            | "SM3" | "SAR0" | "SAR1" | "SARP0" | "SARP1" | "SARP2" | "SARP3" | "PRPAGE"
            | "CBS" | "VTR0" | "VTR1" | "M3" | "MIXP" | "LC" | "LOOP1COUNT" | "LOOP2COUNT"
            | "LOOP3COUNT" | "STT2" | "EXT0" | "EXT1" | "EXT2" | "EXT3" => 16,
            "STEPI" | "STEPJ" | "MODI" | "MODJ" | "PAGE" | "PS0" | "PS1" | "PCMHI" | "FC1"
            | "IE" | "PE0" | "PE1" => {
                let width = match name {
                    "PAGE" => 8,
                    "STEPI" | "STEPJ" => 7,
                    "MODI" | "MODJ" => 9,
                    "PS0" | "PS1" | "PCMHI" => 2,
                    _ => 1,
                };
                let raw = g.dy(K::Bits(16), format!("b.get({name})"));
                return Some(
                    g.dx(&raw).map(|v| {
                        g.dy(K::Bits(width), format!("b.trunc({v}, Width::new({width}))"))
                    }),
                );
            }
            "X0" | "Y1" | "X1" | "STEPI0" | "STEPJ0" | "M1" | "M2" | "M0" | "R6" | "Y0"
            | "FLAGS" | "SV" | "R7" | "SP" | "REPC" => 16,
            _ => return None,
        };
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(width), format!("b.get({name})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Self>, name: &str, value: &V) -> Option<R<()>> {
        if let V::D(_, v) = value {
            g.used_cut.insert("STATE");
            if matches!(value, V::D(K::Bits(1..=15), _)) {
                let word = g.dy(K::Bits(16), format!("b.zext({v}, Width::new(16))"));
                let v = g.dx(&word).expect("extended product sign");
                g.effect(format!("b.set({name}, {v});"));
            } else {
                g.effect(format!("b.set({name}, {v});"));
            }
            return Some(Ok(()));
        }
        Some(g.sx(value).map(|v| {
            g.used_cut.insert("STATE");
            g.effect(format!("write(b, {name}, {v});"));
        }))
    }
}

impl Stage for Teak {
    const PURE_READS: &'static [&'static str] = &["b.get("];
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

fn generate_bus(model: &mut Model, out: &mut String) {
    let clauses = model
        .decode_rows("busenc", 16)
        .unwrap()
        .into_iter()
        .map(|r| {
            (
                r.raw.clone(),
                r.clause(Expr::Call("transferBus".into(), vec![r.value.clone()])),
            )
        })
        .collect();
    model.define("control", clauses);
    for op in stage::clauses(model, "control", 16) {
        let name = ["read_slot", "write_slot", "move_read", "move_write"][op.index];
        let signature = if op.index & 1 == 0 {
            ") -> relift_ir::Value"
        } else {
            ", input: relift_ir::Value)"
        };
        writeln!(
            out,
            "\nfn {name}(b: &mut Builder, r: u128{signature} {{\n    match r {{"
        )
        .unwrap();
        for r in 0..=40 {
            if matches!(r, 12 | 35)
                || op.index == 1 && matches!(r, 24 | 25)
                || op.index >= 2 && r >= 32
            {
                continue;
            }
            let mut p = op.clone();
            p.mask = 65535;
            p.value |= r;
            let template = stage::template::<Teak>(model, &Control(p, 16)).unwrap();
            let start = out.len();
            writeln!(out, "        {r} => {{").unwrap();
            for line in template.lines {
                if let Line::Stmt(s) = line {
                    if let Some((before, last)) = out.trim_end().rsplit_once('\n')
                        && let Some(expr) = last.trim().strip_prefix(&format!("let {s} = "))
                    {
                        let expr = expr.trim_end_matches(';').to_string();
                        out.truncate(before.len() + 1);
                        writeln!(out, "            {expr}").unwrap();
                    } else {
                        writeln!(out, "            {s}").unwrap();
                    }
                }
            }
            if out[start..].lines().count() == 2 && op.index & 1 == 0 {
                let arm = out.split_off(start);
                writeln!(
                    out,
                    "        {r} => {},",
                    arm.lines().nth(1).unwrap().trim()
                )
                .unwrap();
            } else {
                out.push_str("        }\n");
            }
        }
        out.push_str("        _ => unreachable!(),\n    }\n}\n");
    }
}

pub fn generate() -> String {
    let mut model = Model::default();
    model.load_text(include_str!("../teak.sail"));
    model.load_text(include_str!("../control.sail"));
    model.load_text(include_str!("../logic.sail"));
    model.load_text(include_str!("../arithmetic.sail"));
    model.load_text(include_str!("../transform.sail"));
    model.load_text(include_str!("../shift.sail"));
    model.load_text(include_str!("../address.sail"));
    model.load_text(include_str!("../indirect.sail"));
    model.load_text(include_str!("../product.sail"));
    model.load_text(include_str!("../bus.sail"));
    model.load_text(include_str!("../moves.sail"));
    model.load_text(include_str!("../pairs.sail"));
    model.load_text(include_str!("../banks.sail"));
    model.load_text(include_str!("../sequence.sail"));
    let mut out = String::from(
        "use super::*;\nuse relift_ir::{BinOp, CmpOp, UnOp};\n\npub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {\n    let w = u128::from(word);\n    match id {\n",
    );
    let mut helpers = String::new();
    for bits in [16, 32] {
        let rows = model.decode_rows(&format!("encdec{bits}"), bits).unwrap();
        let mut ids = Vec::new();
        let mut clauses = Vec::new();
        for r in rows {
            let Expr::Call(ctor, _) = &r.value else {
                panic!("constructor")
            };
            let id = ctor[1..4].parse::<usize>().unwrap();
            if !matches!(id, 0..=2 | 4..=113 | 115..=116 | 119..=186 | 188..=200 | 202..=442) {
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
            let (shift, count) = match id {
                131 => (0, 16),
                143 => (8, 16),
                144 => (5, 2),
                146 => (0, 2),
                249 | 250 | 253 | 254 | 256 | 257 => (0, 8),
                259 | 260 => (8, 8),
                262 | 264 => (16, 16),
                224 | 303 => (0, 32),
                225 if p.value & 31 == 12 => (5, 32),
                276 => (0, 2),
                2 | 87 | 88 => (0, 16),
                72 => (24, 8),
                73..=75 => (8, 8),
                76 => (1, 8),
                77 => (9, 4),
                85 => (4, 8),
                168 | 169 => (0, 2),
                4..=6 => (9, 16),
                31..=33 => (25, 8),
                34 => (16, 8),
                _ => (0, 1),
            };
            for selector in 0..count {
                if matches!(id, 131 | 143 | 262 | 264) && matches!(selector, 6 | 7 | 11)
                    || matches!(id, 249 | 253 | 256 | 259) && selector >= 6
                    || matches!(id, 250 | 254 | 257 | 260) && selector == 3
                {
                    continue;
                }
                let mut p = p.clone();
                p.mask |= (count - 1) << shift;
                p.value |= selector << shift;
                let pattern = if count != 1 || matches!(id, 23..=27 | 84 | 162 | 223 | 225) {
                    format!("{id} if w & {:#x} == {:#x}", p.mask, p.value)
                } else {
                    id.to_string()
                };
                let template = stage::template::<Teak>(&model, &Control(p, bits)).unwrap();
                writeln!(out, "        {pattern} => {{").unwrap();
                let start = out.len();
                for line in template.lines {
                    if let Line::Stmt(s) = line {
                        let mut text = s
                            .to_string()
                            .replace("(w >> 0)", "w")
                            .replace("(16i128)", "16i128").replace("{ 0xffffffff80000000u128 } else { 0x7fffffffu128 }", "{\n                0xffffffff80000000u128\n            } else {\n                0x7fffffffu128\n            }");
                        if let Some((before, after)) = text.split_once(" >> 0)")
                            && let Some((prefix, name)) = before.rsplit_once("(s")
                            && name.parse::<usize>().is_ok()
                        {
                            text = format!("{prefix}s{name}{after}");
                        }
                        if let Some((cond, body)) = text
                            .strip_prefix("if ")
                            .and_then(|s| s.strip_suffix(" }"))
                            .and_then(|s| s.split_once(" { "))
                        {
                            writeln!(
                                out,
                                "            if {cond} {{\n                {body}\n            }}"
                            )
                            .unwrap();
                            continue;
                        }
                        writeln!(
                            out,
                            "            {}",
                            (1..=64).fold(text, |expr, n| expr
                                .replace(&format!("(0x0u128 << {n}) | "), ""))
                        )
                        .unwrap();
                    }
                }
                if matches!(id, 48..=83 | 86 | 96..=100 | 111..=112 | 128..=152 | 158..=159 | 249..=250 | 253..=260 | 262 | 264 | 267..=282 | 286..=306 | 310..=313 | 317..=442)
                {
                    let body = out.split_off(start);
                    let has_word = body.contains("(w ") || body.contains("= w ");
                    let arg = if has_word { ", w" } else { "" };
                    let param = if has_word { ", w: u128" } else { "" };
                    writeln!(out, "            stage_{id}_{selector}(b{arg});").unwrap();
                    writeln!(
                        helpers,
                        "\nfn stage_{id}_{selector}(b: &mut Builder{param}) {{"
                    )
                    .unwrap();
                    for line in body.lines() {
                        writeln!(helpers, "{}", &line[8..]).unwrap();
                    }
                    helpers.push_str("}\n");
                }
                out.push_str("        }\n");
            }
        }
    }
    out.push_str("        _ => return false,\n    }\n    true\n}\n");
    out.push_str(&helpers);
    generate_bus(&mut model, &mut out);
    let row = model
        .decode_rows("encdec16", 16)
        .unwrap()
        .into_iter()
        .find(|r| matches!(&r.value,Expr::Call(name,_) if name=="T000_nop"))
        .unwrap();
    model.define(
        "control",
        vec![(
            row.raw.clone(),
            row.clause(Expr::Call("Sequence".into(), vec![])),
        )],
    );
    let op = stage::clauses(&model, "control", 16)
        .into_iter()
        .next()
        .unwrap();
    let template = stage::template::<Teak>(&model, &Control(op, 16)).unwrap();
    out.push_str("\npub(super) fn sequence(b: &mut Builder, next: &mut Next) {\n");
    for line in template.lines {
        if let Line::Stmt(s) = line {
            writeln!(out, "    {s}").unwrap();
        }
    }
    out.push_str("}\n");
    out.replace("=> {\n        }", "=> {}")
}

#[test]
fn control_templates_are_current() {
    assert_eq!(generate(), include_str!("../../src/lift/control.rs"));
}
#[test]
fn arithmetic_is_staged_from_sail() {
    let templates = generate();
    for prefix in ["alm_", "alu_", "alb_", "acc_sum", "or_acc", "product_sum"] {
        assert!(
            !templates.contains(&format!("State::new(b).{prefix}")),
            "{prefix}"
        );
    }
}
#[test]
fn extension_writes_stage_one_bit_into_a_word() {
    let templates = generate();
    let mut writes = 0;
    for pair in templates.lines().collect::<Vec<_>>().windows(2) {
        if pair[1].contains("b.set(PE0,") || pair[1].contains("b.set(PE1,") {
            assert!(
                pair[0].contains("b.zext(") && pair[0].contains("Width::new(16)"),
                "{pair:?}"
            );
            writes += 1;
        }
    }
    assert!(writes > 0);
}
#[test]
fn register_transforms_are_staged_from_sail() {
    let templates = generate();
    for prefix in ["swap(", "clear_pair(", "reverse(", "exp_reg(", "exp_step("] {
        assert!(
            !templates.contains(&format!("State::new(b).{prefix}")),
            "{prefix}"
        );
    }
}
#[test]
fn accumulator_shifts_are_staged_from_sail() {
    let templates = generate();
    for prefix in ["shift_cond(", "shift_imm(", "modify(", "norm("] {
        assert!(
            !templates.contains(&format!("State::new(b).{prefix}")),
            "{prefix}"
        );
    }
}
#[test]
fn direct_address_steps_are_staged_from_sail() {
    let templates = generate();
    assert!(!templates.contains("State::new(b).step"));
}
#[test]
fn indirect_address_updates_are_staged_from_sail() {
    let templates = generate();
    assert!(!templates.contains("State::new(b).adjust"));
}
#[test]
fn products_are_staged_from_sail() {
    let templates = generate();
    for name in [
        "mul_", "msu_", "mac_swap", "pacr", "app(", "mma", "msusu", "mac_one", "square",
        "add_high", "load_app",
    ] {
        assert!(
            !templates.contains(&format!("State::new(b).{name}")),
            "{name}"
        );
    }
}
#[test]
fn moves_are_staged_from_sail() {
    let templates = generate();
    for name in [
        "bus(",
        "write_bus_flags(",
        "mov_src(",
        "mov_dst(",
        "move_special(",
        "load_immediate(",
        "special_bus(",
        "fixed_copy(",
        "move_low(",
        "wide_move(",
        "load_page(",
        "pair_move(",
        "exchange(",
        "store_low(",
        "load_ax(",
        "store_page(",
        "program_load(",
        "move_product(",
        "mov_acc(",
        "reg_to_b(",
        "reg_copy(",
        "program_store(",
        "program_copy(",
        "high_y(",
        "high_pair(",
    ] {
        assert!(
            !templates.contains(&format!("State::new(b).{name}")),
            "{name}"
        );
    }
    assert!(!templates.contains("paged(b,"));
    assert!(!templates.contains("offset(b,"));
}
#[test]
fn pairs_and_searches_are_staged_from_sail() {
    let templates = generate();
    for name in [
        "pair_sum(",
        "pair_sv(",
        "min_max(",
        "vtr_store(",
        "vtr_move(",
        "compare(",
        "vtr_pair(",
        "vtr_counter(",
        "vtr_select(",
        "div_step(",
        "compare_prod(",
        "search_a(",
        "search_ab(",
        "search_mem(",
        "move_shift(",
        "rounded(",
        "test_index(",
        "limit(",
    ] {
        assert!(
            !templates.contains(&format!("State::new(b).{name}")),
            "{name}"
        );
    }
}
#[test]
fn stack_and_banks_are_staged_from_sail() {
    let templates = generate();
    for name in [
        "stack_special(",
        "stack_acc(",
        "stack_bus(",
        "stack_ext(",
        "stack_status(",
        "stack_product(",
        "push_imm(",
        "bank_address(",
        "status_memory(",
        "low_status(",
        "context(",
        "status_offset(",
        "bank(",
    ] {
        assert!(
            !templates.contains(&format!("State::new(b).{name}")),
            "{name}"
        );
    }
}
#[test]
fn templates_use_only_bridge_primitives() {
    let text = include_str!("../../src/lift/control.rs");
    let bridge = [
        "control",
        "sequence",
        "read_slot",
        "write_slot",
        "move_read",
        "move_write",
        "data_read",
        "data_write",
        "write",
        "transfer",
        "Next::Dynamic",
        "Width::new",
        "Some",
        "u128::from",
        "rt::lshr",
        "rt::sext",
        "rt::shl",
        "b.and",
        "b.bin",
        "b.cmp",
        "b.concat",
        "b.extract",
        "b.get",
        "b.intrinsic",
        "b.konst",
        "b.merge",
        "b.next_word",
        "b.not",
        "b.or",
        "b.select",
        "b.set",
        "b.sext",
        "b.trunc",
        "b.un",
        "b.writes.clone",
        "b.zext",
        "b.add",
        "b.sub",
        "b.xor",
        "b.mul",
        "b.bit",
        "b.shl",
        "b.lshr",
        "b.ashr",
    ];
    let stages: std::collections::BTreeSet<_> = text
        .lines()
        .filter_map(|s| s.strip_prefix("fn stage_"))
        .map(|s| s.split_once('(').unwrap().0)
        .collect();
    for (at, _) in text.match_indices('(') {
        let prefix = text[..at].trim_end();
        let name = prefix
            .rsplit(|c: char| !c.is_ascii_alphanumeric() && !matches!(c, '_' | '.' | ':'))
            .next()
            .unwrap();
        if name.is_empty()
            || bridge.contains(&name)
            || name
                .strip_prefix("stage_")
                .is_some_and(|s| stages.contains(s))
            || matches!(name, "if" | "match" | "pub" | "else" | "return")
        {
            continue;
        }
        if let Some((operand, "wrapping_add" | "wrapping_sub")) = name.split_once('.')
            && (operand.starts_with("0x")
                || operand
                    .strip_prefix('s')
                    .is_some_and(|s| s.parse::<u32>().is_ok()))
        {
            continue;
        }
        panic!("unapproved operation: {name}");
    }
    for arg in text.split("b.intrinsic(\"").skip(1) {
        let name = arg.split_once('"').unwrap().0;
        assert!(
            matches!(
                name,
                "teak_read_if"
                    | "teak_store_if"
                    | "teak_check_loop"
                    | "teak_check_minus_modulo"
                    | "teak_program_read"
                    | "teak_program_write"
            ),
            "{name}"
        );
    }
}
