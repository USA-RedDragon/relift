use super::*;
use relift_orbis_formats::synth::{self, Spec};

#[test]
fn the_container_selects_the_cpu_and_gpu_together() {
    for ps5 in [false, true] {
        let elf = synth::build(&Spec {
            ps5_tags: !ps5,
            ..Spec::default()
        });
        let bytes = if ps5 {
            synth::ps5_self(&elf, 0, 0)
        } else {
            synth::fake_self(&elf, 0, 0)
        };
        let p = Program::parse(&bytes).unwrap();
        let text = program_c(
            &p,
            &[],
            "sample",
            None,
            &segments(&p).unwrap(),
            &p.imports,
            &["orbis".into()],
        )
        .unwrap();
        assert!(text.contains(&format!(".gfx10 = {ps5},")), "{text}");
        assert!(text.contains(".kernels = NULL, .kernel_count = 0"));
        assert!(text.contains(".imports = NULL, .import_count = 0"));
    }
}

#[test]
fn bundled_binding_requires_both_names_and_uses_the_relocated_export() {
    use relift_orbis_formats::elf::ET_SCE_DYNAMIC;
    use relift_orbis_formats::synth::{ExportSpec, ImportSpec};

    for ps5 in [false, true] {
        let lib = Program::parse_at(
            &synth::build(&Spec {
                ps5_tags: ps5,
                e_type: ET_SCE_DYNAMIC,
                module: ("provider".into(), 1),
                imports: vec![ImportSpec {
                    library: "dependency_api".into(),
                    library_id: 4,
                    module: "other".into(),
                    module_id: 1,
                    funcs: vec!["unimplemented_dependency".into()],
                }],
                exports: vec![ExportSpec {
                    library: "api".into(),
                    library_id: 3,
                    funcs: vec![("sample".into(), 0)],
                }],
                ..Spec::default()
            }),
            0x20_0000_0000,
        )
        .unwrap();
        for (library, module, binds) in [
            ("api", "provider", true),
            ("different", "provider", false),
            ("api", "other", false),
        ] {
            let mut p = Program::parse(&synth::build(&Spec {
                ps5_tags: ps5,
                imports: vec![ImportSpec {
                    library: library.into(),
                    library_id: 7,
                    module: module.into(),
                    module_id: 9,
                    funcs: vec!["sample".into()],
                }],
                ..Spec::default()
            }))
            .unwrap();
            let slot = usize::try_from(p.imports[0].slot - p.base).unwrap();
            modules::bind(&mut p, &mut [lib.clone()]).unwrap();
            assert_eq!(p.imports.is_empty(), binds);
            let stored = u64::from_le_bytes(p.image[slot..slot + 8].try_into().unwrap());
            assert_eq!(stored, if binds { lib.entry() } else { 0 });
        }
    }
}

#[test]
fn the_header_excludes_linux_x64() {
    let mut bytes = synth::build(&Spec::default());
    assert!(recognizes(&bytes));
    bytes[16..18].copy_from_slice(&2u16.to_le_bytes());
    assert!(!recognizes(&bytes));
}
