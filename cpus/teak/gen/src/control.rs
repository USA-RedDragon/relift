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
        let method = match name {
            "PairSum" => "pair_sum",
            "PairSv" => "pair_sv",
            "VtrMove" => "vtr_move",
            "MinMax" => "min_max",
            "DivStep" => "div_step",
            "Compare" => "compare",
            "CompareProd" => "compare_prod",
            "VtrCounter" => "vtr_counter",
            "VtrSelect" => "vtr_select",
            "VtrStore" => "vtr_store",
            "VtrPair" => "vtr_pair",
            "SearchA" => "search_a",
            "SearchAb" => "search_ab",
            "SearchMem" => "search_mem",
            "TestIndex" => "test_index",
            "MovAcc" => "mov_acc",
            "FromLow" => "move_low",
            "ToPage" => "store_page",
            "StoreLow" => "store_low",
            "LoadAx" => "load_ax",
            "LoadPage" => "load_page",
            "FromSpecial" => "move_special",
            "LoadImmediate" => "load_immediate",
            "SpecialBus" => "special_bus",
            "RegToB" => "reg_to_b",
            "RegCopy" => "reg_copy",
            "FixedCopy" => "fixed_copy",
            "LowStatus" => "low_status",
            "StatusMemory" => "status_memory",
            "StatusOffset" => "status_offset",
            "MoveProduct" => "move_product",
            "WideMove" => "wide_move",
            "MoveShift" => "move_shift",
            "HighY" => "high_y",
            "PairMove" => "pair_move",
            "HighPair" => "high_pair",
            "Exchange" => "exchange",
            "Rounded" => "rounded",
            "Limit" => "limit",
            "PushImm" => "push_imm",
            "StackBus" => "stack_bus",
            "StackExt" => "stack_ext",
            "StackStatus" => "stack_status",
            "StackProduct" => "stack_product",
            "StackSpecial" => "stack_special",
            "StackAcc" => "stack_acc",
            "ProgramStore" => "program_store",
            "ProgramLoad" => "program_load",
            "ProgramCopy" => "program_copy",
            "ProgramJump" => "program_jump",
            "Bank" => "bank",
            "BankAddress" => "bank_address",
            "CallDirect" => "call_direct",
            "CallAcc" => "call_acc",
            "Context" => "context",
            "ReturnPc" => "return_pc",
            "BlockRepeat" => "block_repeat",
            "RepeatOne" => "repeat_one",
            "RepeatFrame" => "repeat_frame",
            "LeaveLoop" => "leave_loop",
            _ => "",
        };
        if !method.is_empty() {
            g.used_cut.insert("Arithmetic");
            let params = args
                .iter()
                .map(|a| g.sx(a))
                .collect::<R<Vec<_>>>()?
                .join(", ");
            let extra = if matches!(
                method,
                "reg_copy"
                    | "program_jump"
                    | "call_direct"
                    | "call_acc"
                    | "return_pc"
                    | "block_repeat"
            ) {
                ", next"
            } else {
                ""
            };
            g.effect(format!("alu::State::new(b).{method}({params}{extra});"));
            return Ok(Some(V::Unit));
        }
        match name {
            "MoveSource" => {
                let r = g.sx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("alu::State::new(b).mov_src({r})")),
                ));
            }
            "MoveDestination" => {
                let r = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("alu::State::new(b).mov_dst({r}, {v});"));
                return Ok(Some(V::Unit));
            }
            "ReadAr" => {
                let r = g.sx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("b.get([AR0, AR1][{r} as usize])")),
                ));
            }
            "CheckOffset" => {
                let v = g.dx(&args[0])?;
                g.effect(format!(
                    "b.intrinsic(\"teak_check_minus_modulo\", &[{v}], None);"
                ));
                return Ok(Some(V::Unit));
            }
            "ReadArp" => {
                let r = g.sx(&args[0])?;
                return Ok(Some(g.dy(
                    K::Bits(16),
                    format!("b.get([ARP0, ARP1, ARP2, ARP3][{r} as usize])"),
                )));
            }
            "ReadRn" => {
                let r = g.sx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("b.get(alu::RN[{r} as usize])")),
                ));
            }
            "WriteRn" => {
                let r = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("b.set(alu::RN[{r} as usize], {v});"));
                return Ok(Some(V::Unit));
            }
            "reverseWord" => {
                let x = g.dx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("b.un(UnOp::BitReverse, {x})")),
                ));
            }
            "leadingZeros" => {
                let x = g.dx(&args[0])?;
                let wide = g.dy(K::Bits(64), format!("b.un(UnOp::Clz, {x})"));
                let count = g.dx(&wide)?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("b.trunc({count}, Width::new(16))")),
                ));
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
                return Ok(Some(V::tuple(fields)));
            }
            "WriteBusFlags" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                let f = g.dx(&args[2])?;
                g.effect(format!(
                    "alu::State::new(b).write_bus_flags({i}, {v}, {f});"
                ));
                return Ok(Some(V::Unit));
            }
            "ReadAcc" => {
                let i = g.sx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(64), format!("b.get(alu::ACC[{i} as usize])")),
                ));
            }
            "WriteAcc" => {
                let i = g.sx(&args[0])?;
                let v = g.dx(&args[1])?;
                g.effect(format!("b.set(alu::ACC[{i} as usize], {v});"));
                return Ok(Some(V::Unit));
            }
            "ReadBus" => {
                let i = g.sx(&args[0])?;
                return Ok(Some(
                    g.dy(K::Bits(16), format!("alu::State::new(b).bus({i})")),
                ));
            }
            "DataRead" => {
                let addr = g.dx(&args[0])?;
                g.used_cut.insert("DataRead");
                return Ok(Some(g.dy(K::Bits(16), format!("data_read(b, {addr})"))));
            }
            "DataWrite" => {
                let addr = g.dx(&args[0])?;
                let val = g.dx(&args[1])?;
                g.used_cut.insert("DataWrite");
                g.effect(format!("data_write(b, {addr}, {val});"));
                return Ok(Some(V::Unit));
            }
            "Offset" | "Paged" => {
                let base = g.dx(&args[0])?;
                let offset = g.sx(&args[1])?;
                let helper = if name == "Offset" { "offset" } else { "paged" };
                g.used_cut.insert("Address");
                return Ok(Some(
                    g.dy(K::Bits(16), format!("{helper}(b, {base}, {offset})")),
                ));
            }
            "Branch" => (),
            _ => return Ok(None),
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

    fn read_reg(g: &mut Gen<'_, Self>, name: &str) -> Option<R<V>> {
        let width =
            match name {
                "PAGE" => 8,
                "STEPI" | "STEPJ" | "MODI" | "MODJ" => {
                    let width = if name.starts_with("STEP") { 7 } else { 9 };
                    let raw = g.dy(K::Bits(16), format!("b.get({name})"));
                    return Some(g.dx(&raw).map(|v| {
                        g.dy(K::Bits(width), format!("b.trunc({v}, Width::new({width}))"))
                    }));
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
            if matches!(name, "PE0" | "PE1") {
                assert!(matches!(value, V::D(K::Bits(1), _)));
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
                        let mut text = s.to_string().replace("(w >> 0)", "w");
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
                if matches!(id, 48..=61 | 72..=83 | 86 | 326..=328 | 350..=359 | 363..=442) {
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
