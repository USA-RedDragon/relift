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
            &shaders::Shaders::default(),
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
fn a_graphics_call_binds_its_header_and_program() {
    let mut image = vec![0u8; 768];
    image[..3].copy_from_slice(&[0x48, 0x8d, 0x35]);
    image[3..7].copy_from_slice(&(128i32 - 7).to_le_bytes());
    image[7..10].copy_from_slice(&[0x48, 0x8d, 0x15]);
    image[10..14].copy_from_slice(&(512i32 - 14).to_le_bytes());
    image[14..21].copy_from_slice(&[0xe8, 1, 0, 0, 0, 0xc3, 0xc3]);
    let h = &mut image[128..224];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[24..32].copy_from_slice(&(320i64 - 152).to_le_bytes());
    h[32..40].copy_from_slice(&(256i64 - 160).to_le_bytes());
    h[68..72].copy_from_slice(&32u32.to_le_bytes());
    h[90] = 1;
    h[92] = 5;
    h[91] = 9;
    for (at, words) in [
        (256, &[6u32, 0, 8, 0, 9, 0, 10, 0, 11, 8][..]),
        (
            320,
            &[0x1c4, 0, 0x1c5, 9, 0x1b3, 2, 0x1b4, 2, 0x1b6, 0, 0x1b8, 0][..],
        ),
        (
            512,
            &[
                0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000,
                0xfeedface,
            ][..],
        ),
    ] {
        for (dst, word) in image[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            dst.copy_from_slice(&word.to_le_bytes());
        }
    }
    let emit = |code: Vec<u8>| {
        let elf = synth::build(&Spec {
            code,
            ps5_tags: true,
            ..Spec::default()
        });
        let p = Program::parse(&synth::ps5_self(&elf, 0, 0)).unwrap();
        let mut shaders = shaders::Shaders::default();
        shaders.discover(&p, &relift_orbis::discover(&p)).unwrap();
        program_c(
            &p,
            &shaders,
            "sample",
            None,
            &segments(&p).unwrap(),
            &p.imports,
            &["orbis".into()],
        )
        .unwrap()
    };
    let text = emit(image.clone());
    assert!(text.contains(".graphics = graphics, .graphics_count = 1"));
    assert!(text.contains("0x07230203,"));
    assert!(text.contains(".stage = 1, .user_sgprs = 4, .rsrc1_mode = 0x0, .ps_input_addr = 0x2, .color_format = 9, .wave_size = 64"));
    let mut wave32 = image.clone();
    wave32[357] = 0x80;
    assert!(emit(wave32).contains(".wave_size = 32"));
    let mut compressed = image.clone();
    compressed[332] = 4;
    compressed[529] = 0x1c;
    compressed[534..536].fill(0xff);
    let packed = emit(compressed.clone());
    assert!(packed.contains(".color_format = 4"));
    for row in [&text, &packed] {
        assert!(row.contains(".requirements = 4"));
    }
    let mut live = image.clone();
    live[513] |= 1;
    assert!(!emit(live).contains(".requirements = 4"));
    compressed[528] = 1;
    assert!(emit(compressed).contains(".graphics_count = 0"));
    assert!(!text.contains("0xfeedface,"));
    for (at, byte) in [
        (0, 0xc3),
        (9, 0x0d),
        (14, 0xc3),
        (128, 0),
        (218, 2),
        (196, 8),
        (512, 4),
        (529, 0x1c),
        (532, 4),
        (332, 1),
        (340, 0),
    ] {
        let mut bad = image.clone();
        bad[at] = byte;
        assert!(emit(bad).contains(".graphics = NULL, .graphics_count = 0"));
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
