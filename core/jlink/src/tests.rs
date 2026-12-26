use super::*;

fn field(name: &str, desc: &str, access: Access, init: Option<Value>) -> FieldInput {
    FieldInput {
        name: name.into(),
        desc: desc.into(),
        access,
        init,
    }
}

fn method(name: &str, desc: &str, access: Access, frame: u32) -> MethodInput {
    MethodInput {
        name: name.into(),
        desc: desc.into(),
        access,
        frame,
    }
}

fn class(name: &str, super_name: Option<&str>, access: Access) -> ClassInput {
    ClassInput {
        name: name.into(),
        super_name: super_name.map(Into::into),
        access,
        ..ClassInput::default()
    }
}

fn program() -> Program {
    let object = ClassInput {
        methods: vec![
            method("<init>", "()V", Access::PUBLIC, 1),
            method("hashCode", "()I", Access::PUBLIC | Access::NATIVE, 0),
        ],
        ..class("java/lang/Object", None, Access::PUBLIC)
    };
    let string = class("java/lang/String", Some("java/lang/Object"), Access::FINAL);
    let shape = ClassInput {
        methods: vec![method("area", "()I", Access::PUBLIC | Access::ABSTRACT, 0)],
        ..class(
            "Shape",
            Some("java/lang/Object"),
            Access::INTERFACE | Access::ABSTRACT,
        )
    };
    let inst = Access::NONE;
    let konst = Access::STATIC | Access::FINAL;
    let base = ClassInput {
        interfaces: vec!["Shape".into()],
        fields: vec![
            field("z", "Z", inst, None),
            field("b", "B", inst, None),
            field("c", "C", inst, None),
            field("s", "S", inst, None),
            field("i", "I", inst, None),
            field("j", "J", inst, None),
            field("f", "F", inst, None),
            field("d", "D", inst, None),
            field("o", "Ljava/lang/Object;", inst, None),
            field("K", "I", konst, Some(Value::Bytes(vec![7, 0, 0, 0]))),
            field(
                "S",
                "Ljava/lang/String;",
                konst,
                Some(Value::String("hi".into())),
            ),
        ],
        methods: vec![
            method("<init>", "()V", Access::PUBLIC, 1),
            method("<clinit>", "()V", Access::STATIC, 2),
            method("area", "()I", Access::PUBLIC, 3),
            method("name", "()Ljava/lang/String;", Access::PUBLIC, 40),
        ],
        strings: vec!["hello".into(), "hi".into()],
        arrays: vec!["[[I".into()],
        ..class("Base", Some("java/lang/Object"), Access::PUBLIC)
    };
    let sub = ClassInput {
        fields: vec![field("next", "LSub;", inst, None)],
        methods: vec![
            method("<init>", "()V", Access::PUBLIC, 1),
            method("area", "()I", Access::PUBLIC, 2),
        ],
        strings: vec!["sub".into()],
        arrays: vec![arrays_in("([LBase;)V")[0].into()],
        ..class("Sub", Some("Base"), Access::PUBLIC)
    };
    Program::link(&[object, string, shape, base, sub]).expect("links")
}

#[test]
fn classes_are_sorted_then_primitives_then_arrays() {
    let p = program();
    let names: Vec<&str> = p.classes.iter().map(|c| c.name.as_str()).collect();
    assert_eq!(
        names,
        [
            "Base",
            "Shape",
            "Sub",
            "java/lang/Object",
            "java/lang/String",
            "Z",
            "B",
            "C",
            "S",
            "I",
            "J",
            "F",
            "D",
            "V",
            "[B",
            "[C",
            "[D",
            "[F",
            "[I",
            "[J",
            "[LBase;",
            "[Ljava/lang/String;",
            "[S",
            "[Z",
            "[[I",
        ]
    );
    assert_eq!(p.classes[0].source, Some(3));
    assert_eq!(p.classes[3].source, Some(0));
    assert_eq!(p.classes[5].source, None);
    assert_eq!(p.classes[2].super_, Some(0));
    assert_eq!(p.classes[2].interfaces, [1]);
    assert_eq!(p.classes[1].flags, flag::INTERFACE | flag::ABSTRACT);
}

#[test]
fn arrays_have_elements_and_sizes() {
    let p = program();
    let a = |n: &str| &p.classes[p.id(n).expect("array") as usize];
    assert_eq!(a("[[I").element, p.id("[I"));
    assert_eq!(a("[[I").flags, flag::ARRAY | flag::FINAL | flag::REFS);
    assert_eq!(a("[[I").element_size, 4);
    assert_eq!(a("[I").flags, flag::ARRAY | flag::FINAL);
    assert_eq!(a("[J").element_size, 8);
    assert_eq!(a("[Z").element_size, 1);
    assert_eq!(a("[LBase;").element, Some(0));
    assert_eq!(a("[LBase;").super_, p.id("java/lang/Object"));
    assert_eq!(p.classes[5].flags, flag::PRIMITIVE | flag::FINAL);
}

#[test]
fn fields_pack_by_size_after_the_header() {
    let p = program();
    let base = &p.classes[0];
    let off = |n: &str| {
        p.find_field(
            0,
            n,
            &base
                .fields
                .iter()
                .find(|f| f.name == n)
                .expect("field")
                .desc,
        )
    };
    let at: Vec<(&str, u32)> = ["j", "d", "i", "f", "o", "c", "s", "z", "b"]
        .iter()
        .map(|n| (*n, off(n).expect("found").1.offset))
        .collect();
    assert_eq!(
        at,
        [
            ("j", 8),
            ("d", 16),
            ("i", 24),
            ("f", 28),
            ("o", 32),
            ("c", 36),
            ("s", 38),
            ("z", 40),
            ("b", 41)
        ]
    );
    assert_eq!(base.size, 42);
    assert_eq!(base.refs, [32]);
    assert_eq!(base.flags & flag::REFS, flag::REFS);
    let sub = &p.classes[2];
    assert_eq!(sub.size, 48);
    assert_eq!(sub.refs, [32, 44]);
    assert_eq!(p.field_offset("Sub", "next"), 44);
    assert_eq!(p.classes[3].size, 8);
}

#[test]
fn statics_hold_constants_and_string_slots() {
    let p = program();
    let base = &p.classes[0];
    assert_eq!(base.statics_off, 0);
    assert_eq!(base.statics_size, 8);
    assert_eq!(base.static_refs, [4]);
    assert_eq!(p.classes[1].statics_off, 8);
    assert_eq!(p.statics_size, 8);
    assert_eq!(p.statics_init, [7, 0, 0, 0, 0, 0, 0, 0]);
    assert_eq!(p.static_strings, [(4, 0)]);
    assert_eq!(p.static_roots(), [4]);
    let (decl, f) = p.find_field(2, "K", "I").expect("inherited static");
    assert_eq!((decl, f.offset, f.is_static), (0, 0, true));
}

#[test]
fn strings_number_static_constants_first() {
    let p = program();
    assert_eq!(p.strings, ["hi", "hello", "sub"]);
    assert_eq!(p.string_id("sub"), Some(2));
    assert_eq!(p.string_id("none"), None);
}

#[test]
fn vtables_and_itables_follow_overrides() {
    let p = program();
    let mid = |c: &str, n: &str| {
        let id = p.id(c).expect("class");
        p.classes[id as usize]
            .methods
            .iter()
            .copied()
            .find(|m| p.methods[*m as usize].name == n)
            .expect("method")
    };
    let (hash, area_b, name_b, area_s) = (
        mid("java/lang/Object", "hashCode"),
        mid("Base", "area"),
        mid("Base", "name"),
        mid("Sub", "area"),
    );
    assert_eq!(p.classes[3].vtable, [Slot::Method(hash)]);
    assert_eq!(
        p.classes[0].vtable,
        [
            Slot::Method(hash),
            Slot::Method(area_b),
            Slot::Method(name_b)
        ]
    );
    assert_eq!(
        p.classes[2].vtable,
        [
            Slot::Method(hash),
            Slot::Method(area_s),
            Slot::Method(name_b)
        ]
    );
    assert_eq!(p.classes[2].vslots[&("area".into(), "()I".into())], 1);
    assert_eq!(p.classes[1].islots, [("area".into(), "()I".into())]);
    assert_eq!(p.classes[0].itables, [vec![Slot::Method(area_b)]]);
    assert_eq!(p.classes[2].itables, [vec![Slot::Method(area_s)]]);
    assert_eq!(p.find_iface_method(1, "area", "()I"), Some((1, 0)));
    assert_eq!(
        p.find_method(2, "name", "()Ljava/lang/String;"),
        Some(name_b)
    );
    assert!(p.in_chain(0, 2));
    assert!(!p.in_chain(2, 0));
}

#[test]
fn methods_carry_ids_initializers_and_frames() {
    let p = program();
    let base = &p.classes[0];
    assert_eq!(base.methods, [0, 1, 2, 3]);
    assert_eq!(base.clinit, Some(1));
    assert_eq!(base.init0, Some(0));
    assert_eq!(base.flags & flag::CLINIT, flag::CLINIT);
    assert_eq!(p.classes[1].init0, None);
    assert_eq!(p.methods[4].class, 1);
    assert!(!p.methods[4].has_code());
    assert_eq!(p.methods[3].index, 3);
    assert_eq!(p.max_frame(), 40);
    assert_eq!(method_addr(1), 2 << 20);
}

#[test]
fn a_missing_superclass_does_not_link() {
    let e = Program::link(&[
        class("java/lang/Object", None, Access::PUBLIC),
        class("A", Some("pkg/Gone"), Access::NONE),
    ])
    .err();
    assert_eq!(
        e.map(|e| e.to_string()).as_deref(),
        Some("class A: superclass pkg/Gone is missing")
    );
}

struct Names;

impl c::Code for Names {
    fn symbol(&self, id: u32) -> &str {
        ["m0", "m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8"][id as usize]
    }

    fn clinit(&self, name: &str, id: u32) -> String {
        format!("ci {name} {id}")
    }

    fn init0(&self, name: &str, id: u32) -> String {
        format!("i0 {name} {id}")
    }
}

#[test]
fn the_tables_name_code_through_the_cpu_layer() {
    let p = program();
    let t = c::tables(&p, &Names, "st");
    assert!(t.contains(
        "static const rl_j_code rlj_vt_2[] = {(rl_j_code)m8, (rl_j_code)m6, (rl_j_code)m3};\n"
    ));
    assert!(t.contains("static const rl_j_code rlj_it_0_0[] = {(rl_j_code)m2};\n"));
    assert!(t.contains("ci rlj_ci_0 1\ni0 rlj_i0_0 0\n"));
    assert!(t.contains("    { \"Sub\", 2u, 32u, &rlj_c[0], rlj_if_2, 1u, 48u, NULL, 0u, rlj_refs_2, 2u, st + 8, 0u, NULL, 0u, rlj_vt_2, 3u, rlj_its_2, NULL, rlj_i0_2, &rlj_st[2] },\n"));
    assert_eq!(
        c::statics(&p, "st"),
        "\nuint8_t st[8] __attribute__((aligned(8))) = {7, 0, 0, 0, 0, 0, 0, 0};\n"
    );
    assert_eq!(
        c::static_tables(&p),
        "static const uint32_t rlj_static_strings[1][2] = {{4u, 0u}};\nstatic const uint32_t rlj_static_roots[1] = {4};\n"
    );
    assert!(c::library(&p, "run").contains("    .string = &rlj_c[4],\n"));
    assert_eq!(
        c::c_bytes("a\u{0}é"),
        ("\"a\\300\\200\\303\\251\"".into(), 5)
    );
}
