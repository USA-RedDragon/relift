use crate::common::*;
use cab::CompressionType;
use relift_wince_formats::cab::Archive;
use relift_wince_formats::install::{Error, Install, Options, Source, Target, Tree, clean_path};
use relift_wince_formats::pe::Cpu;
use relift_wince_formats::setup::{Platform, RegValue};

fn installer() -> Vec<u8> {
    cab_with(&[(
        CompressionType::MsZip,
        vec![
            ("SAMPLE~1.000", build_setup(&bin_setup())),
            ("00Data.002", b"data".to_vec()),
            ("0Sample.001", build_pe(&Spec::default())),
        ],
    )])
}

#[test]
fn a_binary_setup_cab_plans_files_registry_and_links() {
    let bytes = installer();
    let mut cab = Archive::open(&bytes).unwrap();
    let plan = Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap();
    assert_eq!(plan.app_name, "Sample App");
    assert_eq!(plan.install_dir, "\\Program Files\\Sample App");
    let paths: Vec<&str> = plan.files.iter().map(|f| f.path.as_str()).collect();
    assert_eq!(
        paths,
        [
            "\\Program Files\\Sample\\sample.exe",
            "\\Program Files\\Sample\\Software\\data.bin"
        ]
    );
    assert_eq!(plan.files[0].member, "0Sample.001");
    assert_eq!(plan.files[1].member, "00Data.002");
    assert!(plan.dirs.contains(&"\\Program Files\\Sample".to_string()));
    assert_eq!(
        plan.shortcuts[0].path,
        "\\Windows\\Start Menu\\Programs\\Sample App.lnk"
    );
    assert_eq!(
        plan.shortcuts[0].target,
        "Program Files\\Sample\\sample.exe"
    );
    assert_eq!(
        plan.registry[1].value,
        RegValue::Sz("\\Program Files\\Sample App\\sample.exe".into())
    );
    assert_eq!(plan.registry[0].value, RegValue::Dword(7));
    assert_eq!(plan.setup_dll, None);
}

#[test]
fn write_to_puts_the_object_store_in_a_folder() {
    let bytes = installer();
    let mut cab = Archive::open(&bytes).unwrap();
    let plan = Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap();
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("wince-install-store");
    let _ = std::fs::remove_dir_all(&dir);
    plan.write_to(&dir, &mut cab).unwrap();
    assert_eq!(
        std::fs::read(dir.join("Program Files/Sample/Software/data.bin")).unwrap(),
        b"data"
    );
    assert_eq!(
        std::fs::read(dir.join("Program Files/Sample/sample.exe")).unwrap(),
        build_pe(&Spec::default())
    );
    std::fs::remove_dir_all(&dir).unwrap();
}

#[test]
fn cpu_os_build_and_platform_mismatches_are_named() {
    let bytes = installer();
    let plan = |t: Target| {
        let mut cab = Archive::open(&bytes).unwrap();
        Install::from_source(&mut cab, &t, &Options::default())
    };
    assert!(
        plan(Target {
            cpu: Some(Cpu::Arm),
            os: Some((4, 20, 0)),
            platform_name: Some("POCKETPC".into()),
        })
        .is_ok()
    );
    assert_eq!(
        plan(Target {
            cpu: Some(Cpu::Sh3),
            ..Target::default()
        })
        .unwrap_err(),
        Error::CpuMismatch {
            setup: 2577,
            target: "SH-3"
        }
    );
    assert_eq!(
        plan(Target {
            os: Some((2, 11, 0)),
            ..Target::default()
        })
        .unwrap_err(),
        Error::OsTooOld {
            need: (3, 0),
            have: (2, 11)
        }
    );
    assert_eq!(
        plan(Target {
            platform_name: Some("hpc".into()),
            ..Target::default()
        })
        .unwrap_err(),
        Error::PlatformUnsupported { name: "hpc".into() }
    );
}

#[test]
fn os_max_and_build_ranges_are_checked() {
    let mut b = bin_setup();
    b.os_max = (4, 21);
    b.build = (100, 200);
    let bytes = cab_with(&[(
        CompressionType::None,
        vec![
            ("S~1.000", build_setup(&b)),
            ("00Data.002", vec![1]),
            ("0Sample.001", vec![2]),
        ],
    )]);
    let plan = |os| {
        let mut cab = Archive::open(&bytes).unwrap();
        Install::from_source(
            &mut cab,
            &Target {
                os: Some(os),
                ..Target::default()
            },
            &Options::default(),
        )
    };
    assert!(plan((4, 20, 150)).is_ok());
    assert_eq!(
        plan((5, 0, 150)).unwrap_err(),
        Error::OsTooNew {
            limit: (4, 21),
            have: (5, 0)
        }
    );
    assert_eq!(
        plan((4, 20, 50)).unwrap_err(),
        Error::BuildOutOfRange {
            min: 100,
            max: 200,
            have: 50
        }
    );
}

#[test]
fn missing_and_duplicate_members_are_named() {
    let bytes = cab_with(&[(
        CompressionType::None,
        vec![
            ("S~1.000", build_setup(&bin_setup())),
            ("0Sample.001", vec![1]),
        ],
    )]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(
        Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap_err(),
        Error::MissingMember {
            what: "file number 002".into()
        }
    );
    let bytes = cab_with(&[(
        CompressionType::None,
        vec![
            ("S~1.000", build_setup(&bin_setup())),
            ("a.001", vec![1]),
            ("b.001", vec![2]),
        ],
    )]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(
        Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap_err(),
        Error::DuplicateNumber { number: 1 }
    );
    let bytes = cab_with(&[(CompressionType::None, vec![("a.001", vec![1])])]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert_eq!(
        Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap_err(),
        Error::NoSetupFile
    );
}

#[test]
fn case_insensitive_collisions_are_detected() {
    let mut b = bin_setup();
    b.files = vec![(1, 1, 0, "Game.exe"), (2, 1, 0, "GAME.EXE")];
    let bytes = cab_with(&[(
        CompressionType::None,
        vec![
            ("S~1.000", build_setup(&b)),
            ("a.001", vec![1]),
            ("b.002", vec![2]),
        ],
    )]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert!(matches!(
        Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap_err(),
        Error::Collision { .. }
    ));
}

#[test]
fn paths_that_escape_the_store_are_refused() {
    assert_eq!(clean_path("\\a\\b").unwrap(), "\\a\\b");
    assert_eq!(clean_path("a//b/").unwrap(), "\\a\\b");
    for bad in [
        "",
        "\\",
        "\\a\\..\\b",
        "..",
        "\\a\\.\\b",
        "\\a:b",
        "\\a\u{1}b",
        "\\a|b",
    ] {
        assert!(
            matches!(clean_path(bad), Err(Error::BadPath { .. })),
            "{bad:?}"
        );
    }
    let mut b = bin_setup();
    b.files = vec![(1, 1, 0, "..\\..\\evil")];
    let bytes = cab_with(&[(
        CompressionType::None,
        vec![("S~1.000", build_setup(&b)), ("a.001", vec![1])],
    )]);
    let mut cab = Archive::open(&bytes).unwrap();
    assert!(matches!(
        Install::from_source(&mut cab, &Target::default(), &Options::default()).unwrap_err(),
        Error::BadPath { .. }
    ));
}

#[test]
fn an_extracted_tree_with_setup_xml_installs() {
    let dir = std::path::PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("wince-install-tree");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("sub")).unwrap();
    relift_cache::write_if_changed(&dir.join("_setup.xml"), r#"<wap-provisioningdoc>
<characteristic type="FileOperation">
<characteristic type="%CE1%\Tree">
<characteristic type="run.exe"><characteristic type="Extract"><parm name="Source" value="SUB/Run.EXE"/></characteristic></characteristic>
</characteristic></characteristic>
<characteristic type="Registry"><characteristic type="HKCU\Software\Tree"><parm name="Dir" value="%InstallDir%"/></characteristic></characteristic>
</wap-provisioningdoc>"#.as_bytes()).unwrap();
    relift_cache::write_if_changed(&dir.join("sub/run.exe"), b"exe!").unwrap();
    let mut tree = Tree::open(&dir).unwrap();
    assert_eq!(tree.names(), ["_setup.xml", "sub/run.exe"]);
    let opts = Options {
        install_dir: Some("\\Program Files\\Tree".into()),
        platform: Platform::PocketPc2002AndLater,
    };
    let plan = Install::from_source(&mut tree, &Target::default(), &opts).unwrap();
    assert_eq!(plan.files[0].path, "\\Program Files\\Tree\\run.exe");
    assert_eq!(plan.files[0].member, "sub/run.exe");
    assert_eq!(
        plan.registry[0].value,
        RegValue::Sz("\\Program Files\\Tree".into())
    );
    let out = dir.join("store");
    plan.write_to(&out, &mut tree).unwrap();
    assert_eq!(
        std::fs::read(out.join("Program Files/Tree/run.exe")).unwrap(),
        b"exe!"
    );
    assert!(tree.read("nope").is_err());
    std::fs::remove_dir_all(&dir).unwrap();
}
