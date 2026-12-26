//! The pieces of the build on small DEX inputs: the conversion to the
//! linker's input, the resolver, the lifter's exception paths and the
//! named stops.

use std::path::PathBuf;

use relift_android::lift::{self, DISPATCH, HANDLER, KIND_SHIFT};
use relift_android::link::{Access, Program, dex_name};
use relift_android::resolve::{Ctx, Invoke, Target};
use relift_android_formats::dex::{CallSiteArg, DexFile};
use relift_jlink::Value;

fn dex(name: &str) -> DexFile {
    let p = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join(format!("tests/fixtures/dex/{name}/classes.dex"));
    relift_android::read_dex(&p).expect("reads the DEX")
}

fn program(name: &str) -> Program {
    Program::link(vec![dex("library"), dex(name)]).expect("links")
}

#[test]
fn static_values_become_initial_values() {
    let d = dex("Statics");
    let c = d.class("LStatics$B;").expect("B");
    let input = relift_android::input::class(&d, c).expect("converts");
    assert_eq!(input.name, "Statics$B");
    assert_eq!(input.super_name.as_deref(), Some("Statics$A"));
    let konst = input
        .fields
        .iter()
        .find(|f| f.name == "CONST")
        .expect("CONST");
    assert_eq!(konst.init, Some(Value::Bytes(99i32.to_le_bytes().to_vec())));
    assert!(konst.access.has(Access::STATIC | Access::FINAL));
    let name = input
        .fields
        .iter()
        .find(|f| f.name == "NAME")
        .expect("NAME");
    assert_eq!(name.init, Some(Value::String("constant".into())));
}

#[test]
fn static_value_widths_follow_the_field() {
    assert_eq!(
        relift_android::input::static_value(&CallSiteArg::Int(-1), "B"),
        Some(Value::Bytes(vec![0xff]))
    );
    assert_eq!(
        relift_android::input::static_value(&CallSiteArg::Int(-1), "J"),
        Some(Value::Bytes(vec![0xff; 8]))
    );
    assert_eq!(
        relift_android::input::static_value(&CallSiteArg::Bool(true), "Z"),
        Some(Value::Bytes(vec![1]))
    );
    assert_eq!(
        relift_android::input::static_value(&CallSiteArg::Null, "Ljava/lang/Object;"),
        None
    );
}

#[test]
fn frames_strings_and_arrays_come_from_the_code() {
    let d = dex("Strings");
    let c = d.class("LStrings;").expect("Strings");
    let input = relift_android::input::class(&d, c).expect("converts");
    let main = input
        .methods
        .iter()
        .find(|m| m.name == "main")
        .expect("main");
    let code = c
        .methods()
        .find(|m| m.name == "main")
        .and_then(|m| m.code.as_ref())
        .expect("code");
    assert_eq!(main.frame, u32::from(code.registers));
    assert_eq!(main.desc, "([Ljava/lang/String;)V");
    assert!(!input.strings.is_empty());
    assert!(input.arrays.iter().any(|a| a == "[Ljava/lang/String;"));
}

#[test]
fn the_resolver_picks_the_call_kind() {
    let p = program("Objects");
    let cls = p.id("Objects").expect("Objects");
    let (d, _) = p.def(cls).expect("def");
    let ctx = Ctx { p: &p, cls, dex: d };
    let find = |class: &str, name: &str| {
        d.method_refs
            .iter()
            .position(|m| m.class == class && m.name == name)
            .unwrap_or_else(|| panic!("{class}->{name}")) as u32
    };
    let (t, init) = ctx
        .method(Invoke::Direct, find("Ljava/lang/Object;", "<init>"))
        .expect("resolves");
    assert!(matches!(t, Target::Direct(_)));
    assert_eq!(init, None);
    let (t, _) = ctx
        .method(Invoke::Virtual, find("Ljava/lang/Object;", "toString"))
        .expect("resolves");
    assert!(matches!(t, Target::Virtual(_)), "{t:?}");
    let missing = ctx.method(Invoke::Static, find("Ljava/lang/Object;", "toString"));
    assert_eq!(
        missing.map(|_| ()).map_err(|l| l.kind),
        Err(relift_android::resolve::linkage::INCOMPATIBLE_CLASS_CHANGE)
    );
}

#[test]
fn static_fields_of_other_classes_initialize_them_first() {
    let p = program("Statics");
    let cls = p.id("Statics").expect("Statics");
    let (d, _) = p.def(cls).expect("def");
    let ctx = Ctx { p: &p, cls, dex: d };
    let f = d
        .field_refs
        .iter()
        .position(|f| f.class == "LStatics$C;" && f.name == "c")
        .expect("C.c") as u32;
    let sf = ctx.static_field(f).expect("resolves");
    assert_eq!(sf.init, p.id("Statics$C"));
    let own = d
        .field_refs
        .iter()
        .position(|f| f.class == "LStatics;" && f.name == "counter")
        .expect("counter") as u32;
    assert_eq!(ctx.static_field(own).expect("resolves").init, None);
    assert!(ctx.instance_field(own).is_err());
}

#[test]
fn handlers_are_dispatched_in_order() {
    let p = program("Exceptions");
    let mut data = lift::Data::default();
    let mut handlers = 0;
    let mut dispatches = 0;
    for id in 0..p.methods.len() as u32 {
        if p.methods[id as usize].class != p.id("Exceptions").expect("Exceptions") {
            continue;
        }
        let Some(l) = lift::method(&p, id, 64, &mut data).expect("lifts") else {
            continue;
        };
        for a in l.blocks.keys() {
            match a >> KIND_SHIFT {
                HANDLER => handlers += 1,
                DISPATCH => dispatches += 1,
                _ => {}
            }
        }
    }
    assert!(handlers >= 5, "{handlers} handlers");
    assert!(dispatches >= handlers, "{dispatches} dispatches");
}

#[test]
fn dynamic_code_loading_is_a_stop_report() {
    let mut d = dex("Objects");
    let t = d
        .types
        .iter()
        .position(|t| t == "LObjects$Point;")
        .expect("Point");
    d.types[t] = "Ldalvik/system/DexClassLoader;".into();
    let e = relift_android::build(vec![dex("library"), d], "Objects").expect_err("stops");
    let s = e.to_string();
    assert!(s.starts_with("stop report: LObjects;->"), "{s}");
    assert!(s.contains("dalvik/system/DexClassLoader"), "{s}");
}

#[test]
fn dex_names_are_descriptor_style() {
    assert_eq!(dex_name("a/B", "m", "(I)V"), "La/B;->m(I)V");
    assert_eq!(
        dex_name("[I", "clone", "()Ljava/lang/Object;"),
        "[I->clone()Ljava/lang/Object;"
    );
}
