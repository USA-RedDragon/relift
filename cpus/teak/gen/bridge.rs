use std::collections::{BTreeMap, BTreeSet};
use syn::{
    Expr, Item, Lit, Pat, Stmt,
    visit::{self, Visit},
};

const CUTS: &[&str] = &[
    "SetPc",
    "InterruptVector",
    "DirectExit",
    "StaticNext",
    "BeginGuard",
    "EndGuard",
    "CheckLoop",
    "LoadIf",
    "StoreIf",
    "WriteAddress",
    "WriteBus",
    "NextWord",
    "ProgramRead",
    "ProgramWrite",
    "MoveSource",
    "MoveDestination",
    "ReadAr",
    "CheckOffset",
    "ReadArp",
    "ReadRn",
    "WriteRn",
    "reverseWord",
    "leadingZeros",
    "ProductParts",
    "ReadAcc",
    "WriteAcc",
    "ReadBus",
    "DataRead",
    "DataWrite",
    "BusInput",
    "BusOutput",
];
#[derive(Default)]
struct Bridge {
    forms: BTreeMap<usize, BTreeSet<String>>,
    active: Option<usize>,
    stages: BTreeSet<String>,
}
impl Bridge {
    fn count(&mut self, name: &str) {
        if let Some(id) = self.active {
            self.forms.entry(id).or_default().insert(name.to_string());
        }
    }
}
fn path(e: &Expr) -> String {
    let Expr::Path(p) = e else {
        panic!("indirect operation")
    };
    assert!(p.qself.is_none() && p.path.leading_colon.is_none());
    p.path
        .segments
        .iter()
        .map(|s| s.ident.to_string())
        .collect::<Vec<_>>()
        .join("::")
}
impl<'a> Visit<'a> for Bridge {
    fn visit_expr_call(&mut self, e: &'a syn::ExprCall) {
        let name = path(&e.func);
        match name.as_str() {
            "data_read" | "data_write" | "move_read" | "move_write" | "read_slot"
            | "write_slot" | "write" | "transfer" | "Next::Dynamic" | "static_next" => {
                self.count(&name)
            }
            "Width::new" | "Some" | "u128::from" | "rt::lshr" | "rt::sext" | "rt::shl" => (),
            _ => assert!(self.stages.contains(&name), "unapproved operation: {name}"),
        }
        visit::visit_expr_call(self, e);
    }
    fn visit_expr_method_call(&mut self, e: &'a syn::ExprMethodCall) {
        let name = e.method.to_string();
        match name.as_str() {
            "wrapping_sub" | "wrapping_add" => (),
            "clone" => {
                let Expr::Field(f) = &*e.receiver else {
                    panic!("unexpected clone")
                };
                assert_eq!(path(&f.base), "b");
                assert!(matches!(&f.member,syn::Member::Named(n) if n=="writes"));
                self.count("snapshot");
            }
            _ => {
                assert_eq!(path(&e.receiver), "b");
                match name.as_str() {
                    "get" | "set" | "merge" | "next_word" => self.count(&name),
                    "and" | "bin" | "cmp" | "concat" | "extract" | "konst" | "not" | "or"
                    | "select" | "sext" | "trunc" | "un" | "zext" => (),
                    "intrinsic" => {
                        let Expr::Lit(lit) = &e.args[0] else {
                            panic!("nonliteral intrinsic")
                        };
                        let Lit::Str(s) = &lit.lit else {
                            panic!("nonstring intrinsic")
                        };
                        let op = s.value();
                        assert!(
                            matches!(
                                op.as_str(),
                                "teak_irq_vector"
                                    | "teak_read_if"
                                    | "teak_store_if"
                                    | "teak_check_loop"
                                    | "teak_check_minus_modulo"
                                    | "teak_program_read"
                                    | "teak_program_write"
                            ),
                            "unapproved intrinsic: {op}"
                        );
                        self.count(&op);
                    }
                    _ => panic!("unapproved method: {name}"),
                }
            }
        }
        visit::visit_expr_method_call(self, e);
    }
    fn visit_macro(&mut self, m: &'a syn::Macro) {
        assert!(m.path.is_ident("unreachable") && m.tokens.is_empty());
    }
    fn visit_expr_match(&mut self, e: &'a syn::ExprMatch) {
        if matches!(&*e.expr,Expr::Path(p) if p.path.is_ident("id")) {
            for arm in &e.arms {
                self.active = match &arm.pat {
                    Pat::Lit(l) => {
                        let Lit::Int(i) = &l.lit else { panic!() };
                        Some(i.base10_parse().unwrap())
                    }
                    Pat::Wild(_) => None,
                    _ => panic!("unexpected arm"),
                };
                if let Some(id) = self.active {
                    self.forms.entry(id).or_default();
                }
                self.visit_arm(arm);
            }
            self.active = None;
        } else {
            visit::visit_expr_match(self, e);
        }
    }
}
#[derive(Default)]
struct Effects(usize);
impl<'a> Visit<'a> for Effects {
    fn visit_expr_method_call(&mut self, e: &'a syn::ExprMethodCall) {
        if e.method == "effect" {
            self.0 += 1;
        }
        visit::visit_expr_method_call(self, e);
    }
}
#[test]
fn generator_bridges_one_effect_per_cut() {
    let file = syn::parse_file(include_str!("src/control.rs")).unwrap();
    let mut cuts = BTreeSet::new();
    for item in file.items {
        let Item::Impl(i) = item else { continue };
        for m in i.items {
            let syn::ImplItem::Fn(f) = m else { continue };
            if f.sig.ident != "cut" {
                continue;
            }
            let [Stmt::Expr(Expr::Match(dispatch), None)] = f.block.stmts.as_slice() else {
                panic!("cut must dispatch by name")
            };
            assert_eq!(path(&dispatch.expr), "name");
            for arm in &dispatch.arms {
                let mut effects = Effects::default();
                effects.visit_arm(arm);
                match &arm.pat {
                    Pat::Lit(l) => {
                        let Lit::Str(s) = &l.lit else { panic!() };
                        let name = s.value();
                        assert!(CUTS.contains(&name.as_str()), "unapproved cut: {name}");
                        assert!(effects.0 <= 1, "combined effects: {name}");
                        cuts.insert(name);
                    }
                    Pat::Wild(_) => assert_eq!(effects.0, 0),
                    _ => panic!("unexpected cut"),
                }
            }
        }
    }
    assert_eq!(cuts.len(), CUTS.len());
    println!("approved generator cuts: {cuts:?}");
}
#[test]
fn generated_operations_are_bridges() {
    let file = syn::parse_file(include_str!("../src/lift/control.rs")).unwrap();
    let mut b = Bridge::default();
    for item in &file.items {
        if let Item::Fn(f) = item {
            let name = f.sig.ident.to_string();
            if name.starts_with("stage_") {
                b.stages.insert(name);
            }
        }
    }
    for item in &file.items {
        if let Item::Fn(f) = item {
            let name = f.sig.ident.to_string();
            b.active = name
                .strip_prefix("stage_")
                .map(|s| s.split_once('_').unwrap().0.parse().unwrap());
            if name == "interrupt" {
                b.active = Some(usize::MAX);
            }
            b.visit_item_fn(f);
        }
    }
    let irq = b
        .forms
        .remove(&usize::MAX)
        .expect("missing interrupt template");
    assert!(irq.contains("teak_irq_vector") && irq.contains("teak_store_if"));
    println!("interrupt transport: {irq:?}");
    assert_eq!(b.forms.len(), 437);
    let ops: BTreeSet<_> = b.forms.values().flatten().collect();
    println!(
        "forms={} semantic=0 transport_forms={} transport_ops={} {ops:?}",
        b.forms.len(),
        b.forms.values().filter(|s| !s.is_empty()).count(),
        ops.len()
    );
}
#[test]
#[should_panic(expected = "State::new")]
fn rejects_state() {
    Bridge::default().visit_expr(&syn::parse_str("State::new(b)").unwrap());
}
#[test]
#[should_panic(expected = "teak_context")]
fn rejects_spaced_intrinsic() {
    Bridge::default()
        .visit_expr(&syn::parse_str(r#"b.intrinsic( "teak_context", &[], None)"#).unwrap());
}
#[test]
fn interrupt_wrapper_only_builds_and_finishes_the_block() {
    #[derive(Default)]
    struct Wrapper(Vec<String>);
    impl<'a> Visit<'a> for Wrapper {
        fn visit_expr_call(&mut self, e: &'a syn::ExprCall) {
            self.0.push(path(&e.func));
            visit::visit_expr_call(self, e);
        }
        fn visit_expr_method_call(&mut self, e: &'a syn::ExprMethodCall) {
            let name = e.method.to_string();
            if name == "intrinsic" {
                let Expr::Lit(lit) = &e.args[0] else { panic!() };
                let Lit::Str(s) = &lit.lit else { panic!() };
                assert_eq!(s.value(), "teak_irq_return");
            }
            self.0.push(name);
            visit::visit_expr_method_call(self, e);
        }
        fn visit_macro(&mut self, _: &'a syn::Macro) {
            panic!("unexpected interrupt macro");
        }
    }
    let file = syn::parse_file(include_str!("../src/lift/mod.rs")).unwrap();
    let mut wrapper = Wrapper::default();
    for item in file.items {
        if let Item::Fn(f) = item
            && f.sig.ident == "lift_interrupt"
        {
            wrapper.visit_item_fn(&f);
        }
    }
    assert_eq!(
        wrapper.0,
        [
            "relift_ir::Builder::new",
            "registers",
            "Vec::new",
            "Next::Dynamic",
            "intrinsic",
            "Some",
            "control::interrupt",
            "set",
            "finish"
        ]
    );
}
