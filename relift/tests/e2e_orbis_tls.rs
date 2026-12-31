mod tiny;

use relift_orbis_formats::SonyElf;
use relift_orbis_formats::elf::{ET_SCE_DYNAMIC, PT_LOAD, PT_TLS, r};
use relift_orbis_formats::synth::{BASE, ExportSpec, ImportSpec, Spec, build, build_with_pointers};

fn save(path: &std::path::Path, bytes: &[u8]) {
    relift_cache::write_if_changed(path, bytes).unwrap();
}

fn add_tls(bytes: &mut [u8], offset: u64, init: u64, size: u64, align: u64) {
    let elf = SonyElf::parse(bytes).unwrap();
    let image = elf.segment(PT_LOAD).unwrap().offset;
    let n = u16::try_from(elf.segments.len()).unwrap();
    let at = 64 + usize::from(n) * 56;
    let addr = BASE + offset;
    let row = [
        u64::from(PT_TLS) | (4 << 32),
        image + offset,
        addr,
        addr,
        init,
        size,
        align,
    ];
    for (i, word) in row.into_iter().enumerate() {
        bytes[at + i * 8..at + (i + 1) * 8].copy_from_slice(&word.to_le_bytes());
    }
    bytes[56..58].copy_from_slice(&(n + 1).to_le_bytes());
}

#[test]
fn a_ps5_companion_looks_up_its_own_relocated_tls_module_id() {
    let root = tiny::scratch("orbis-tls-module");
    let app = root.join("app");
    let project = root.join("project");
    let modules = app.join("sce_module");
    let cache = root.join("cache");
    std::fs::create_dir_all(&modules).unwrap();
    std::fs::create_dir_all(&project).unwrap();
    let mut main_code = vec![
        0xff, 0x15, 58, 0, 0, 0, 0x89, 0xc7, 0xff, 0x15, 58, 0, 0, 0, 0xc3,
    ];
    main_code.resize(64, 0);
    main_code[32] = 19;
    let mut main = build(&Spec {
        ps5_tags: true,
        code: main_code,
        imports: vec![
            ImportSpec {
                library: "sample_lib".into(),
                library_id: 9,
                module: "sample_module".into(),
                module_id: 7,
                funcs: vec!["sample_start".into()],
            },
            ImportSpec {
                library: "libkernel".into(),
                library_id: 1,
                module: "libkernel".into(),
                module_id: 1,
                funcs: vec!["_exit".into()],
            },
        ],
        ..Spec::default()
    });
    add_tls(&mut main, 32, 1, 16, 16);
    let mut lib_code = vec![
        0x48, 0x8d, 0x3d, 25, 0, 0, 0, 0xff, 0x15, 67, 0, 0, 0, 0x48, 0x85, 0xc0, 0x74, 4, 0x0f,
        0xb6, 0x00, 0xc3, 0x31, 0xc0, 0xc3,
    ];
    let entry = lib_code.len() as u64;
    lib_code.extend([0x31, 0xc0, 0xc3]);
    lib_code.resize(80, 0);
    lib_code[40] = 2;
    lib_code[66] = 57;
    let mut lib = build_with_pointers(
        &Spec {
            ps5_tags: true,
            e_type: ET_SCE_DYNAMIC,
            code: lib_code,
            entry,
            module: ("sample_module".into(), 4),
            imports: vec![ImportSpec {
                library: "libkernel".into(),
                library_id: 1,
                module: "libkernel".into(),
                module_id: 1,
                funcs: vec!["__tls_get_addr".into()],
            }],
            exports: vec![ExportSpec {
                library: "sample_lib".into(),
                library_id: 3,
                funcs: vec![("sample_start".into(), 0)],
            }],
            sdk_version: None,
            ..Spec::default()
        },
        &[(32, 64)],
    );
    let target = (BASE + 32).to_le_bytes();
    let old = [
        target,
        u64::from(r::RELATIVE).to_le_bytes(),
        (BASE + 64).to_le_bytes(),
    ]
    .concat();
    let at = lib.windows(old.len()).position(|x| x == old).unwrap();
    lib[at + 8..at + 16].copy_from_slice(&u64::from(r::DTPMOD64).to_le_bytes());
    lib[at + 16..at + 24].fill(0);
    add_tls(&mut lib, 64, 3, 32, 32);
    save(&app.join("eboot.bin"), &main);
    save(&modules.join("sample.prx"), &lib);
    let common = ["--cache-dir", cache.to_str().unwrap(), "-j", "2"];
    let imported = tiny::relift(
        &project,
        &[&common[..], &["import", app.to_str().unwrap()]].concat(),
    );
    assert!(imported.status.success(), "{imported:?}");
    let ran = tiny::relift(&project, &[&common[..], &["run"]].concat());
    assert_eq!(ran.status.code(), Some(57), "{ran:?}");
    std::fs::remove_dir_all(root).unwrap();
}
