mod tiny;

use relift_orbis_formats::synth::{self, BASE, ExportSpec, ImportSpec, Spec};
use relift_orbis_formats::{SonyElf, elf::ET_SCE_DYNAMIC, fself::PROP_ENCRYPTED};

#[test]
fn a_bundled_module_supplies_the_startup_import() {
    let root = tiny::scratch("orbis-module");
    let cache = root.join("cache");
    for ps5 in [false, true] {
        let profile = if ps5 { "ps5" } else { "ps4" };
        let app = root.join(profile).join("app");
        let project = root.join(profile).join("project");
        let modules = app.join("sce_module");
        std::fs::create_dir_all(&modules).unwrap();
        std::fs::create_dir_all(&project).unwrap();
        let main = synth::build(&Spec {
            ps5_tags: ps5,
            code: vec![
                0xe8, 15, 0, 0, 0, 0xff, 0x15, 21, 0, 0, 0, 0x89, 0xc7, 0xff, 0x15, 21, 0, 0, 0,
                0xc3, 0xc3,
            ],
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
        let mut code = vec![0x48, 0x8b, 0x05, 9, 0, 0, 0, 0x8b, 0x00, 0xc3, 74, 0, 0, 0];
        let entry = code.len() as u64;
        code.extend([0x31, 0xc0, 0xc3]);
        let mut lib = synth::build(&Spec {
            ps5_tags: ps5,
            e_type: ET_SCE_DYNAMIC,
            code,
            entry,
            module: ("sample_module".into(), 4),
            exports: vec![ExportSpec {
                library: "sample_lib".into(),
                library_id: 3,
                funcs: vec![("sample_start".into(), 0)],
            }],
            sdk_version: None,
            ..Spec::default()
        });
        let elf = SonyElf::parse(&lib).unwrap();
        let relocation = elf.dynamic.as_ref().unwrap().rela[0];
        let load = elf.segment(relift_orbis_formats::elf::PT_LOAD).unwrap();
        let code = usize::try_from(load.offset).unwrap();
        let displacement = i32::try_from(relocation.offset - (BASE + 7)).unwrap();
        lib[code + 3..code + 7].copy_from_slice(&displacement.to_le_bytes());
        let key = [
            relocation.offset.to_le_bytes(),
            u64::from(relocation.kind).to_le_bytes(),
            relocation.addend.to_le_bytes(),
        ]
        .concat();
        let at = lib.windows(key.len()).position(|row| row == key).unwrap();
        lib[at + 16..at + 24].copy_from_slice(&(BASE + 10).to_le_bytes());
        lib[24..32].fill(0);
        let signed = synth::ps5_self(&lib, 0, PROP_ENCRYPTED);
        relift_cache::write_if_changed(&modules.join("signed.sprx"), &signed).unwrap();
        let lib = if ps5 {
            synth::ps5_self(&lib, 0, 0)
        } else {
            lib
        };
        relift_cache::write_if_changed(&app.join("eboot.bin"), &main).unwrap();
        relift_cache::write_if_changed(&modules.join("sample.sprx"), &lib).unwrap();
        let mut args = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "2"];
        args.extend(["import", app.to_str().unwrap()]);
        let imported = tiny::relift(&project, &args);
        assert!(imported.status.success(), "{imported:?}");
        args.truncate(4);
        args.extend(["build", "--dev"]);
        let built = tiny::relift(&project, &args);
        assert!(built.status.success(), "{built:?}");
        let progress = std::str::from_utf8(&built.stderr).unwrap();
        let discovery: Vec<_> = progress
            .lines()
            .filter(|line| line.contains(" discover "))
            .collect();
        println!("discovery ({profile}):\n{}", discovery.join("\n"));
        assert!(discovery.iter().all(|line| !line.contains('\x1b')));
        let mut lines = discovery.into_iter();
        for (label, expected) in [
            (
                "module 1",
                [
                    "discovering code",
                    "1 entry explored  2 known",
                    "1 function outlined  2 total",
                    "2 functions,",
                ],
            ),
            (
                "module 2",
                [
                    "discovering code",
                    "entry explored",
                    "outlined",
                    "instructions,",
                ],
            ),
        ] {
            for text in expected {
                let line = lines
                    .find(|line| line.contains(label) && line.contains(text))
                    .unwrap_or_else(|| panic!("missing {label} {text}:\n{progress}"));
                if text.contains("explored") {
                    assert!(!line.contains('%'), "{line}");
                }
            }
        }
        args.truncate(4);
        args.push("run");
        let ran = tiny::relift(&project, &args);
        assert_eq!(ran.status.code(), Some(74), "{ran:?}");
        let output = [ran.stdout.as_slice(), ran.stderr.as_slice()].concat();
        assert!(
            String::from_utf8_lossy(&output)
                .contains("decrypted input required for 1 bundled module"),
            "{ran:?}"
        );
    }
    std::fs::remove_dir_all(root).unwrap();
}
