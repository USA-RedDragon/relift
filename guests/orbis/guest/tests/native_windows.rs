use relift_orbis::{Program, native::windows_region};
use relift_orbis_formats::synth::{self, ImportSpec, Spec};

fn fixture(prefix: &[u8], ps5_tags: bool) -> Program {
    let mut code = prefix.to_vec();
    code.extend([0x50, 0xff, 0x15]);
    let next = i32::try_from(code.len()).unwrap() + 4;
    code.extend((0x4000 - next).to_le_bytes());
    let spec = Spec {
        code,
        ps5_tags,
        imports: vec![ImportSpec {
            library: "libkernel".into(),
            library_id: 1,
            module: "libkernel".into(),
            module_id: 1,
            funcs: vec!["_exit".into()],
        }],
        ..Spec::default()
    };
    Program::parse(&synth::build_split(&spec, &[])).unwrap()
}

#[test]
fn closed_import_and_named_refusals() {
    for ps5 in [false, true] {
        let p = fixture(&[], ps5);
        let plan = windows_region(&p).unwrap();
        assert_eq!(
            plan.imports.into_iter().collect::<Vec<_>>(),
            vec![p.imports[0].slot]
        );
        assert_eq!(plan.starts.len(), 2);
        for (bytes, reason) in [
            (&[0xff, 0xe0][..], "unproved-edge"),
            (&[0x48, 0x89, 0x44, 0x24, 0xf8], "red-zone"),
            (&[0x49, 0x89, 0xc7], "host-frame-register"),
            (&[0x64, 0x48, 0x8b, 0x04, 0x25, 0, 0, 0, 0], "tls"),
            (&[0xf3, 0x0f, 0xb8, 0xc0], "cpu-feature"),
        ] {
            let error = windows_region(&fixture(bytes, ps5)).err().expect(reason);
            assert!(
                error.starts_with(&format!("native-x64-{reason}")),
                "{reason}: {error}"
            );
        }
    }
}
#[test]
fn rejects_host_state_changes() {
    for ps5 in [true, false] {
        for (name, bytes) in [
            ("std", &[0xfd][..]),
            ("fninit", &[0xdb, 0xe3]),
            ("fld1", &[0xd9, 0xe8]),
            ("ldmxcsr", &[0x0f, 0xae, 0x15, 0xf9, 0x3f, 0, 0]),
            ("pxor xmm6", &[0x66, 0x0f, 0xef, 0xf6]),
        ] {
            let why = windows_region(&fixture(bytes, ps5)).err().expect(name);
            eprintln!("ps5={ps5} {name}: {why}");
            assert!(
                why.starts_with("native-x64-unsupported-state"),
                "{name}: {why}"
            );
        }
    }
}
#[test]
fn refuses_red_zone_aliases_and_pivots() {
    for ps5 in [true, false] {
        for (name, bytes) in [
            ("direct", &[0x48, 0x8b, 0x44, 0x24, 0xf8][..]),
            ("copy", &[0x48, 0x89, 0xe1, 0x48, 0x8b, 0x41, 0xf8]),
            ("pivot", &[0x48, 0x89, 0xcc, 0x48, 0x8b, 0x44, 0x24, 0xf8]),
        ] {
            let why = windows_region(&fixture(bytes, ps5)).err().expect(name);
            let expected = if name == "pivot" {
                "native-x64-stack-depth"
            } else {
                "native-x64-red-zone"
            };
            assert!(why.starts_with(expected), "{name}: {why}");
        }
    }
}
