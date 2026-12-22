//! `import::import` on synthetic decrypted dumps: the extracted tree (bare,
//! base only, base plus updates, DLC) and the NUP, the module table, module
//! identity from .rodata, write-if-changed on a second run, and the error
//! paths: a corrupted NUP, a missing exefs, unknown versions and encrypted
//! inputs.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_switch_formats::Error;
use relift_switch_formats::import::{Event, Options, Report, import, import_with};
use relift_switch_formats::nso::Nso;
use relift_switch_formats::nup::UpdateSelect;
use relift_switch_formats::romfs::Romfs;
use relift_switch_formats::romfs_image;
use relift_switch_formats::synth::{self, PROGRAM_ID};

fn scratch(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("scratch dir");
    d
}

fn put(dir: &Path, name: &str, bytes: &[u8]) -> PathBuf {
    let p = dir.join(name);
    std::fs::create_dir_all(p.parent().expect("fixture parent")).expect("fixture directory");
    relift_cache::write_if_changed(&p, bytes).expect("fixture writes");
    p
}

fn tree(name: &str) -> (PathBuf, synth::Game) {
    let d = scratch(name);
    let g = synth::game();
    g.write_tree(&d.join("dump")).expect("the tree writes");
    (d, g)
}

fn select(update: UpdateSelect) -> Options {
    Options {
        update,
        program: None,
    }
}

fn read(p: PathBuf) -> Vec<u8> {
    std::fs::read(&p).unwrap_or_else(|e| panic!("{}: {e}", p.display()))
}

/// Every file of the romfs imported into folder `dir`, by path.
fn romfs_files(dir: &Path) -> BTreeMap<String, Vec<u8>> {
    let found = romfs_image::find(dir).expect("an imported romfs");
    let r = Romfs::open(romfs_image::open(found.path()).expect("it opens")).expect("it parses");
    r.files()
        .iter()
        .map(|f| {
            let mut b = Vec::new();
            r.copy_file(f, &mut b).expect("it reads");
            (f.path.clone(), b)
        })
        .collect()
}

/// The imported romfs is `files`, file for file and nothing else.
fn assert_romfs(out: &Path, r: &Report, files: &[(String, Vec<u8>)]) {
    let want: BTreeMap<String, Vec<u8>> = files.iter().cloned().collect();
    assert_eq!(romfs_files(out), want);
    assert_eq!(r.romfs_files, files.len());
    assert!(!out.join("romfs").exists(), "no extracted tree is left");
}

fn main_build_id(out: &Path, r: &Report) -> [u8; 32] {
    let m = r.modules.iter().find(|m| m.slot == "main").expect("main");
    Nso::parse(&read(out.join(&m.path)))
        .expect("uncompressed NSO parses")
        .build_id
}

#[test]
fn rejected_tree_never_creates_a_destination() {
    let (d, _) = tree(&format!("import-invalid-tree-{}", std::process::id()));
    let dump = d.join("dump/base");
    put(&dump, "exefs/main.npdm", b"bad module");
    let namespace = d.join("projects/game");
    let out = namespace.join("import");
    let mut saw_exefs = false;
    let mut saw_namespace = false;
    let result = import_with(&dump, &out, &Options::default(), &mut |event| {
        if matches!(event, Event::Begin { stage: "exefs", .. }) {
            saw_exefs = true;
            saw_namespace = namespace.exists();
        }
    });
    assert!(result.is_err());
    assert!(saw_exefs);
    assert!(!saw_namespace, "destination was visible during validation");
    assert!(!namespace.exists());
}

#[test]
#[cfg(unix)]
fn rejects_unsafe_exefs_name_before_staging_the_file() {
    let (d, _) = tree("import-unsafe-exefs");
    let dump = d.join("dump");
    let out = d.join("out");
    put(&dump, "base/exefs/slot:stream", b"metadata");
    let err = import(&dump, &out, &select(UpdateSelect::None)).unwrap_err();
    assert!(
        matches!(err, Error::Format(ref detail) if detail == "exefs: unsafe file name \"slot:stream\""),
        "{err}"
    );
    assert!(!out.exists());
}

#[test]
#[cfg(unix)]
fn rejects_unsafe_dlc_index_before_importing_content() {
    let (d, _) = tree("import-unsafe-dlc");
    let dump = d.join("dump");
    let addon = dump.join("dlc/0100123456781001");
    std::fs::rename(addon.join("0"), addon.join("index:stream")).unwrap();
    let out = d.join("out");
    let mut started = false;
    let err = import_with(&dump, &out, &Options::default(), &mut |_| {
        started = true;
    })
    .unwrap_err();
    assert!(
        !started,
        "started importing content before rejecting the DLC index: {err}"
    );
    assert!(
        matches!(err, Error::Format(ref detail) if detail == "DLC: unsafe index \"index:stream\""),
        "{err}"
    );
    assert!(!out.exists());
}

#[test]
fn first_import_accepts_a_missing_component_before_parent_dir() {
    let (d, _) = tree(&format!("import-parent-component-{}", std::process::id()));
    let out = d.join("not-yet-created/../projects/game/import");
    let physical = d.join("projects/game/import");
    let dump = d.join("dump/base");
    import(&dump, &out, &Options::default()).expect("valid import");
    assert!(physical.join(".relift-import-v1").is_file());
}

#[test]
fn first_import_checks_existing_output_through_a_late_parent_component() {
    let (d, _) = tree(&format!("import-parent-conflict-{}", std::process::id()));
    let physical = d.join("projects/game/import");
    let owned_by_user = put(&physical, "modules.toml", b"keep this file");
    let out = d.join("not-yet-created/../projects/game/import");
    assert!(import(&d.join("dump/base"), &out, &Options::default()).is_err());
    assert_eq!(read(owned_by_user), b"keep this file");
    assert!(!physical.join(".relift-import-v1").exists());
    assert!(!d.join("not-yet-created").exists());
}

#[test]
fn an_in_flight_staging_area_cannot_be_another_import_destination() {
    let (d, game) = tree(&format!("import-nested-stage-{}", std::process::id()));
    let clean = d.join("clean");
    game.write_tree(&clean).unwrap();
    let dump = d.join("dump/base");
    put(&dump, "exefs/main.npdm", b"bad module");
    let out = d.join("game/import");
    let mut nested = None;
    let result = import_with(&dump, &out, &Options::default(), &mut |event| {
        if matches!(event, Event::Begin { stage: "exefs", .. }) {
            let work = std::fs::read_dir(&d)
                .unwrap()
                .map(|entry| entry.unwrap())
                .find(|entry| {
                    entry
                        .file_name()
                        .to_string_lossy()
                        .starts_with(".relift-import-")
                })
                .expect("private staging area")
                .path();
            nested = Some(import(
                &clean,
                &work.join("other/import"),
                &Options::default(),
            ));
        }
    });
    assert!(result.is_err());
    assert!(nested.expect("nested import was attempted").is_err());
}

#[test]
fn reimport_after_removing_romfs_matches_fresh_import() {
    let (d, _) = tree("import-remove-romfs");
    let dump = d.join("dump/base");
    let out = d.join("out");
    import(&dump, &out, &Options::default()).expect("initial");
    assert!(romfs_image::find(&out).is_some());
    std::fs::remove_dir_all(dump.join("romfs")).expect("remove source romfs");
    let fresh = d.join("fresh");
    import(&dump, &fresh, &Options::default()).expect("fresh");
    assert!(romfs_image::find(&fresh).is_none());
    import(&dump, &out, &Options::default()).expect("reimport");
    assert!(romfs_image::find(&out).is_none(), "stale game image");
}

#[test]
fn reimport_after_removing_dlc_matches_fresh_import() {
    let (d, _) = tree("import-remove-dlc");
    let dump = d.join("dump");
    let out = d.join("out");
    let dlc = "dlc/0100123456781001/0";
    import(&dump, &out, &Options::default()).expect("initial");
    assert!(romfs_image::find(&out.join(dlc)).is_some());
    std::fs::remove_dir_all(dump.join("dlc")).expect("remove source dlc");
    let fresh = d.join("fresh");
    import(&dump, &fresh, &Options::default()).expect("fresh");
    assert!(romfs_image::find(&fresh.join(dlc)).is_none());
    import(&dump, &out, &Options::default()).expect("reimport");
    assert_eq!(romfs_files(&out), romfs_files(&fresh));
    assert!(
        romfs_image::find(&out.join(dlc)).is_none(),
        "stale DLC image"
    );
    assert!(!out.join("dlc").exists());
}

#[test]
fn reimport_retires_only_managed_files_and_keeps_live_dlc() {
    let (d, _) = tree("import-retire-safely");
    let dump = d.join("dump");
    let out = d.join("out");
    let old = "dlc/0100123456781001/0";
    let live = "dlc/0100123456781001/1";
    put(&dump.join(live), "romfs/current", b"active");
    import(&dump, &out, &Options::default()).expect("initial");
    let original = read(out.join(old).join("romfs.img"));
    let keep = [
        put(&out.join(old), "notes", b"mine"),
        put(&out.join(old), "romfs/mod", b"mine"),
        put(&out.join(old), "romfs.map", b"mine"),
        put(&out, "dlc/other/0/romfs.img", b"mine"),
        put(&out, ".relift-retired-0/saved", b"mine"),
    ];
    std::fs::remove_dir_all(dump.join(old)).expect("remove one dlc");
    import(&dump, &out, &Options::default()).expect("reimport");
    for file in keep {
        assert_eq!(read(file), b"mine");
    }
    assert_eq!(romfs_files(&out.join(live))["current"], b"active");
    assert!(!out.join(old).join("romfs.img").exists());
    assert_eq!(
        read(out.join(".relift-retired-1").join(old).join("romfs.img")),
        original
    );
}

#[test]
fn reimport_nup_without_dlc_retires_its_old_map() {
    let d = scratch("import-retire-nup");
    let mut g = synth::game();
    let out = d.join("out");
    let file = put(&d, "game.nup", &g.nup());
    let first = import(&file, &out, &Options::default()).expect("initial");
    let addon = out.join(&first.dlc[0]);
    assert!(addon.join("romfs.map").is_file());
    g.dlc.clear();
    let file = put(&d, "game.nup", &g.nup());
    import(&file, &out, &Options::default()).expect("reimport");
    assert!(out.join("romfs.map").is_file());
    assert!(romfs_image::find(&addon).is_none());
    assert!(!addon.join("romfs.blob").exists());
}

#[test]
fn reimport_preserves_loose_files_beside_live_images() {
    let (d, _) = tree("import-retire-loose");
    let dump = d.join("dump");
    let out = d.join("out");
    import(&dump, &out, &Options::default()).expect("initial");
    let game = put(&out, "romfs/custom", b"mine");
    let addon = put(&out, "dlc/0100123456781001/0/romfs/custom", b"mine");
    import(&dump, &out, &Options::default()).expect("reimport");
    assert_eq!(read(game), b"mine");
    assert_eq!(read(addon), b"mine");
}

#[cfg(unix)]
#[test]
fn reimport_skips_linked_dlc_and_image_paths() {
    use std::os::unix::fs::symlink;
    let (d, _) = tree("import-retire-links");
    let dump = d.join("dump");
    let out = d.join("out");
    import(&dump, &out, &Options::default()).expect("initial");
    let dlc = out.join("dlc");
    let external = d.join("external");
    std::fs::rename(&dlc, &external).expect("move aside");
    symlink(&external, &dlc).expect("link dlc");
    assert!(
        import(&dump, &out, &Options::default()).is_err(),
        "do not write through linked DLC"
    );
    std::fs::remove_dir_all(dump.join("dlc")).expect("remove source dlc");
    import(&dump, &out, &Options::default()).expect("reimport");
    let img = external.join("0100123456781001/0/romfs.img");
    assert!(img.is_file());
    std::fs::remove_file(&dlc).expect("unlink");
    let unit = dlc.join("0100123456781001/0");
    std::fs::create_dir_all(&unit).expect("create dir");
    let link = unit.join("romfs.img");
    symlink(&img, &link).expect("link image");
    import(&dump, &out, &Options::default()).expect("reimport");
    assert!(link.is_symlink() && img.is_file());
}

#[test]
fn reimport_keeps_an_empty_romfs_and_only_retires_after_success() {
    let (d, _) = tree("import-retire-empty");
    let dump = d.join("dump/base");
    let out = d.join("out");
    std::fs::remove_dir_all(dump.join("romfs")).expect("remove source romfs");
    std::fs::create_dir(dump.join("romfs")).expect("empty romfs");
    for _ in 0..2 {
        let report = import(&dump, &out, &Options::default()).expect("import");
        assert_romfs(&out, &report, &[]);
    }
    std::fs::remove_dir(dump.join("romfs")).expect("remove source romfs");
    put(&dump, "exefs/main.npdm", b"broken");
    assert!(import(&dump, &out, &Options::default()).is_err());
    assert!(out.join("romfs.img").is_file());
}

#[test]
fn reimport_refuses_to_overwrite_unrecognized_romfs_files() {
    let (d, g) = tree("import-retire-conflict");
    let dump = d.join("dump");
    let nup = put(&d, "game.nup", &g.nup());
    for (input, name) in [
        (&dump, "romfs.img"),
        (&dump, "romfs.map"),
        (&nup, "romfs.blob"),
        (&nup, "romfs.map"),
    ] {
        let out = d.join(format!("{name}-{}", input.is_file()));
        import(input, &out, &Options::default()).expect("initial");
        let other = put(&out, name, b"mine");
        assert!(import(input, &out, &Options::default()).is_err(), "{name}");
        assert_eq!(read(other), b"mine");
    }
}

#[test]
fn reimport_retires_owned_metadata_and_exefs_but_keeps_unowned_files() {
    let (d, _) = tree("import-retire-metadata");
    let dump = d.join("dump/base");
    let out = d.join("out");
    let icon = put(&dump, "icon.jpg", b"old icon");
    let extra = put(&dump, "exefs/extra", &synth::nso("extra", 123));
    let opts = Options::default();
    let first = import(&dump, &out, &opts).expect("initial import");
    let module = first.modules.iter().find(|m| m.slot == "extra").unwrap();
    let notes = put(&out, "exefs/notes", b"keep");
    let saved = read(out.join(&module.path));
    std::fs::remove_file(icon).unwrap();
    std::fs::remove_file(extra).unwrap();
    import(&dump, &out, &opts).expect("reimport");
    for stale in ["icon.jpg", "exefs/extra", module.path.as_str()] {
        assert!(!out.join(stale).exists(), "stale {stale}");
        assert!(out.join(".relift-retired-0").join(stale).is_file());
    }
    assert_eq!(
        read(out.join(".relift-retired-0").join(&module.path)),
        saved
    );
    assert_eq!(read(notes), b"keep");
}

#[test]
fn module_files_are_distinct_when_names_have_the_same_sanitized_spelling() {
    let (d, _) = tree("import-module-collision");
    let exefs = d.join("dump/base/exefs");
    put(&exefs, "main", &synth::nso("code+a", 0x12));
    put(&exefs, "sdk", &synth::nso("code=a", 0x34));
    let out = d.join("out");
    let r = import(&d.join("dump"), &out, &select(UpdateSelect::None)).expect("import");
    let a = r.modules.iter().find(|m| m.slot == "main").unwrap();
    let b = r.modules.iter().find(|m| m.slot == "sdk").unwrap();
    assert_ne!(a.path, b.path);
    for (module, name, id) in [(a, "code+a", 0x12), (b, "code=a", 0x34)] {
        assert_eq!(module.name, name);
        assert_eq!(
            Nso::parse(&read(out.join(&module.path))).unwrap().build_id,
            [id; 32]
        );
    }
}

#[test]
fn tree_takes_the_newest_update_by_default() {
    let (d, g) = tree("import-tree-newest");
    let out = d.join("out");
    let r = import(&d.join("dump"), &out, &Options::default()).expect("import");
    assert_eq!(r.program_id, PROGRAM_ID);
    assert_eq!(r.version, 0x20000);
    let names: Vec<_> = r
        .modules
        .iter()
        .map(|m| (m.slot.as_str(), m.name.as_str()))
        .collect();
    assert_eq!(names, [("main", "game-main"), ("sdk", "nnSdk")]);
    assert_eq!(r.modules[0].build_id, "c1".repeat(32));
    assert_eq!(main_build_id(&out, &r), [0xC1; 32]);
    let table = std::fs::read_to_string(out.join("modules.toml")).expect("table");
    assert!(table.contains("name = \"game-main\"") && table.contains(&r.modules[0].sha256));
    assert_eq!(
        r.npdm.as_ref().expect("npdm").main_thread_stack_size,
        0x10_0000
    );
    assert_romfs(&out, &r, &g.updates[1].1.romfs);
    assert_eq!(r.dlc, ["dlc/0100123456781001/0"]);
    assert_eq!(
        romfs_files(&out.join("dlc/0100123456781001/0"))["dlc.txt"],
        b"add-on"
    );
    let again = import(&d.join("dump"), &out, &Options::default()).expect("second import");
    assert_eq!(again.written, 0, "an unchanged re-import rewrites nothing");
}

#[test]
fn tree_update_flag_picks_an_older_update_or_the_base() {
    let (d, g) = tree("import-tree-pick");
    let out = d.join("older");
    let r = import(
        &d.join("dump"),
        &out,
        &select(UpdateSelect::Version(0x10000)),
    )
    .expect("older update");
    assert_eq!(r.version, 0x10000);
    assert_eq!(main_build_id(&out, &r), [0xB1; 32]);
    assert_romfs(&out, &r, &g.updates[0].1.romfs);
    assert!(!romfs_files(&out).contains_key("data/new/added.bin"));

    let out = d.join("base");
    let r = import(&d.join("dump"), &out, &select(UpdateSelect::None)).expect("base");
    assert_eq!(r.version, 0);
    assert_eq!(main_build_id(&out, &r), [0xA1; 32]);
    assert_romfs(&out, &r, &g.base_spec.romfs);

    let err = import(
        &d.join("dump"),
        &d.join("o"),
        &select(UpdateSelect::Version(7)),
    )
    .expect_err("no such update");
    assert!(
        err.to_string()
            .contains("no update 7 (updates: 65536, 131072)"),
        "{err}"
    );
}

#[test]
fn tree_base_only_and_bare_content_dir() {
    let d = scratch("import-tree-base");
    let g = synth::game();
    let base_only = synth::Game {
        updates: vec![],
        dlc: vec![],
        ..g.clone()
    };
    base_only.write_tree(&d.join("dump")).expect("tree");
    let out = d.join("out");
    let r = import(&d.join("dump"), &out, &Options::default()).expect("base only");
    assert_eq!((r.version, r.program_id), (0, PROGRAM_ID));
    assert_romfs(&out, &r, &g.base_spec.romfs);
    assert!(r.dlc.is_empty());

    let bare = d.join("dump/base");
    let out = d.join("bare");
    let r = import(&bare, &out, &Options::default()).expect("bare content dir");
    assert_eq!(r.version, 0);
    assert_eq!(main_build_id(&out, &r), [0xA1; 32]);
    assert_romfs(&out, &r, &g.base_spec.romfs);
}

#[test]
fn an_update_without_exefs_keeps_the_base_exefs() {
    let (d, g) = tree("import-tree-inherit");
    std::fs::remove_dir_all(d.join("dump/updates/131072/exefs")).expect("rm exefs");
    let out = d.join("out");
    let r = import(&d.join("dump"), &out, &Options::default()).expect("import");
    assert_eq!(r.version, 0x20000);
    assert_eq!(main_build_id(&out, &r), [0xA1; 32]);
    assert_romfs(&out, &r, &g.updates[1].1.romfs);
}

#[test]
fn missing_exefs_is_reported() {
    let (d, _) = tree("import-tree-no-exefs");
    for dir in [
        "dump/base/exefs",
        "dump/updates/65536/exefs",
        "dump/updates/131072/exefs",
    ] {
        std::fs::remove_dir_all(d.join(dir)).expect("rm exefs");
    }
    let err = import(&d.join("dump"), &d.join("o"), &Options::default()).expect_err("fails");
    assert!(
        matches!(err, Error::Format(_)) && err.to_string().contains("no exefs/"),
        "{err}"
    );
    let empty = d.join("empty");
    std::fs::create_dir_all(&empty).expect("dir");
    let err = import(&empty, &d.join("o"), &Options::default()).expect_err("fails");
    assert!(err.to_string().contains("not a dump directory"), "{err}");
}

#[test]
fn a_non_decimal_update_dir_is_reported() {
    let (d, _) = tree("import-tree-bad-version");
    std::fs::rename(d.join("dump/updates/65536"), d.join("dump/updates/v1.0.1")).expect("rename");
    let err = import(&d.join("dump"), &d.join("o"), &Options::default()).expect_err("fails");
    assert!(
        err.to_string().contains("not a decimal update version"),
        "{err}"
    );
}

#[test]
fn nup_imports_newest_older_base_and_dlc() {
    let d = scratch("import-nup");
    let g = synth::game();
    let file = put(&d, "game.nup", &g.nup());
    let out = d.join("out");
    let r = import(&file, &out, &Options::default()).expect("import");
    assert_eq!((r.version, r.program_id), (0x20000, PROGRAM_ID));
    assert_eq!(r.modules[0].name, "game-main");
    assert_eq!(main_build_id(&out, &r), [0xC1; 32]);
    assert_romfs(&out, &r, &g.updates[1].1.romfs);
    assert_eq!(r.dlc, ["dlc/0100123456781001/0"]);
    assert_eq!(
        romfs_files(&out.join("dlc/0100123456781001/0"))["dlc.txt"],
        b"add-on"
    );

    let out = d.join("older");
    let r = import(&file, &out, &select(UpdateSelect::Version(0x10000))).expect("older");
    assert_eq!(main_build_id(&out, &r), [0xB1; 32]);
    assert_romfs(&out, &r, &g.updates[0].1.romfs);

    let out = d.join("base");
    let r = import(&file, &out, &select(UpdateSelect::None)).expect("base");
    assert_eq!(r.version, 0);
    assert_romfs(&out, &r, &g.base_spec.romfs);

    assert!(import(&file, &d.join("o"), &select(UpdateSelect::Version(0x30000))).is_err());
}

#[test]
fn a_corrupted_nup_file_is_a_hash_error() {
    let d = scratch("import-nup-corrupt");
    let g = synth::game();
    let mut bytes = g.nup();
    let at = bytes
        .windows(9)
        .position(|w| w == b"version 2")
        .expect("the raw readme is in the blob");
    bytes[at + 8] ^= 1;
    let file = put(&d, "bad.nup", &bytes);
    let out = d.join("out");
    let err = import(&file, &out, &Options::default()).expect_err("fails");
    assert!(matches!(err, Error::Hash(_)), "{err}");
    assert!(
        romfs_image::find(&out).is_none(),
        "a romfs whose files failed their hash is not left behind"
    );
}

#[test]
fn encrypted_inputs_are_refused() {
    let d = scratch("import-encrypted");
    let mut nsp = vec![0u8; 0x400];
    nsp[..4].copy_from_slice(b"PFS0");
    let mut xci = vec![0u8; 0x400];
    xci[0x100..0x104].copy_from_slice(b"HEAD");
    let mut nca3 = vec![0u8; 0x400];
    nca3[0x200..0x204].copy_from_slice(b"NCA3");
    let mut nca0 = vec![0u8; 0x400];
    nca0[0x200..0x204].copy_from_slice(b"NCA0");
    let noise: Vec<u8> = (0..0x400u32).map(|i| (i * 37 % 251) as u8).collect();
    for (name, bytes) in [
        ("game.nsp", &nsp),
        ("renamed.bin", &nsp),
        ("card.xci", &xci),
        ("card.dat", &xci),
        ("game.nsz", &noise),
        ("card.xcz", &noise),
        ("program.nca", &noise),
        ("program.ncz", &noise),
        ("PROGRAM.NCA", &noise),
        ("renamed.dat", &nca3),
        ("old.bin", &nca0),
    ] {
        let file = put(&d, name, bytes);
        let err = import(&file, &d.join("o"), &Options::default()).expect_err(name);
        assert!(matches!(err, Error::Encrypted(_)), "{name}: {err}");
        let msg = err.to_string();
        assert!(
            msg.contains(name)
                && msg.contains("decrypted dumps only")
                && msg.contains("separate tool"),
            "{msg}"
        );
    }
    assert!(
        !d.join("o").exists(),
        "nothing is written for a refused input"
    );
    let junk = put(&d, "junk.bin", &noise);
    let err = import(&junk, &d.join("o"), &Options::default()).expect_err("unknown");
    assert!(
        matches!(err, Error::Format(_)) && err.to_string().contains("not a .nup file"),
        "{err}"
    );
}

/// An NCA whose header is still encrypted shows no magic, whatever its name:
/// it is not read as anything, nothing is written, and the message tells the
/// user that relift takes decrypted dumps only.
#[test]
fn an_encrypted_header_is_refused_without_a_key() {
    let d = scratch("import-encrypted-header");
    let noise: Vec<u8> = (0..0x4000u32).map(|i| (i * 37 % 251) as u8).collect();
    for name in ["blob.bin", "0123456789abcdef.cnmt", "noext"] {
        let file = put(&d, name, &noise);
        let err = import(&file, &d.join("o"), &Options::default()).expect_err(name);
        let msg = err.to_string();
        assert!(
            msg.contains("decrypted dumps only") && msg.contains("separate tool"),
            "{name}: {msg}"
        );
    }
    assert!(!d.join("o").exists(), "nothing is written");
}

/// Each stage's announced totals equal the bytes and files it reported.
fn check_events(file: &Path, out: &Path) -> Vec<String> {
    type Totals = (Option<u64>, Option<u64>, u64, u64);
    let mut stages: Vec<(String, Totals)> = Vec::new();
    let r = import_with(file, out, &Options::default(), &mut |e| match e {
        Event::Begin {
            stage,
            files,
            bytes,
        } => stages.push((stage.to_string(), (files, bytes, 0, 0))),
        Event::Chunk(n) => stages.last_mut().expect("a stage is open").1.3 += n,
        Event::File => stages.last_mut().expect("a stage is open").1.2 += 1,
        Event::End => {}
    })
    .expect("import");
    assert!(!r.modules.is_empty());
    for (name, (files, bytes, got_files, got_bytes)) in &stages {
        assert_eq!(*files, Some(*got_files), "{name} files");
        assert_eq!(*bytes, Some(*got_bytes), "{name} bytes");
    }
    stages.into_iter().map(|(n, _)| n).collect()
}

#[test]
fn progress_events_match_the_totals_for_a_tree_and_a_nup() {
    let (d, g) = tree("import-events-tree");
    let names = check_events(&d.join("dump"), &d.join("out"));
    assert_eq!(names, ["exefs", "romfs", "dlc/0100123456781001/0"]);
    let file = put(&d, "game.nup", &g.nup());
    let names = check_events(&file, &d.join("out-nup"));
    assert_eq!(names, ["exefs", "romfs", "dlc/0100123456781001/0"]);
}

#[test]
fn control_data_reaches_the_import_directory() {
    use relift_switch_formats::nup::{self, BuildPackage, PackageKind, TLV_ICON, TLV_NACP};
    let d = scratch("import-control");
    let nacp = vec![7u8; 0x4000];
    let icon = b"\xff\xd8jpeg".to_vec();
    let bytes = nup::build(&[BuildPackage {
        title_id: PROGRAM_ID,
        version: 0,
        kind: PackageKind::Base,
        standalone: false,
        files: vec![
            ("exefs/rtld", b"x".as_slice()),
            ("romfs/a.txt", b"a".as_slice()),
        ],
        empty_dirs: vec![],
        meta: vec![(TLV_NACP, nacp.clone()), (TLV_ICON, icon.clone())],
    }]);
    let file = put(&d, "c.nup", &bytes);
    let out = d.join("out");
    import(&file, &out, &Options::default()).expect("import");
    assert_eq!(read(out.join("control.nacp")), nacp);
    assert_eq!(read(out.join("icon.jpg")), icon);

    let (root, _) = tree("import-control-tree");
    put(&root.join("dump/base"), "control.nacp", &nacp);
    let out = d.join("tree-out");
    import(&root.join("dump"), &out, &Options::default()).expect("tree import");
    assert_eq!(read(out.join("control.nacp")), nacp);
    assert!(!out.join("icon.jpg").exists());
}

#[test]
fn a_package_display_version_reaches_the_import_directory() {
    use relift_switch_formats::nup::{self, BuildPackage, PackageKind, TLV_DISPLAY_VERSION};
    let d = scratch("import-display-version");
    let build = |meta: Vec<(u16, Vec<u8>)>| {
        nup::build(&[BuildPackage {
            title_id: PROGRAM_ID,
            version: 0,
            kind: PackageKind::Base,
            standalone: false,
            files: vec![
                ("exefs/rtld", b"x".as_slice()),
                ("romfs/a.txt", b"a".as_slice()),
            ],
            empty_dirs: vec![],
            meta,
        }])
    };
    let file = put(
        &d,
        "v.nup",
        &build(vec![(TLV_DISPLAY_VERSION, b"3.1.4".to_vec())]),
    );
    let out = d.join("out");
    import(&file, &out, &Options::default()).expect("import");
    assert_eq!(read(out.join("display_version.txt")), b"3.1.4");

    let file = put(&d, "n.nup", &build(vec![]));
    let out = d.join("out-none");
    import(&file, &out, &Options::default()).expect("import");
    assert!(!out.join("display_version.txt").exists());
}

#[test]
fn a_package_name_without_a_nacp_reaches_the_import_directory() {
    use relift_switch_formats::nup::{self, BuildPackage, PackageKind, TLV_NACP, TLV_NAME};
    let d = scratch("import-name");
    let build = |meta: Vec<(u16, Vec<u8>)>| {
        nup::build(&[BuildPackage {
            title_id: PROGRAM_ID,
            version: 0,
            kind: PackageKind::Base,
            standalone: false,
            files: vec![
                ("exefs/rtld", b"x".as_slice()),
                ("romfs/a.txt", b"a".as_slice()),
            ],
            empty_dirs: vec![],
            meta,
        }])
    };
    let name = "Tiny Game \u{2019}s".as_bytes().to_vec();
    let file = put(&d, "a.nup", &build(vec![(TLV_NAME, name.clone())]));
    let out = d.join("out");
    import(&file, &out, &Options::default()).expect("import");
    assert_eq!(read(out.join("title.txt")), name);

    let file = put(
        &d,
        "b.nup",
        &build(vec![(TLV_NACP, vec![0u8; 0x4000]), (TLV_NAME, name)]),
    );
    let out = d.join("out-nacp");
    import(&file, &out, &Options::default()).expect("import");
    assert!(!out.join("title.txt").exists(), "a NACP names the title");
}

fn two_program<'a>(
    id: u64,
    npdm: &'a [u8],
    main: &'a [u8],
    data: &'a [u8],
) -> relift_switch_formats::nup::BuildPackage<'a> {
    use relift_switch_formats::nup::{BuildPackage, PackageKind, TLV_NPDM};
    BuildPackage {
        title_id: id,
        version: 0,
        kind: PackageKind::Base,
        standalone: false,
        files: vec![
            ("exefs/main", main),
            ("exefs/main.npdm", npdm),
            ("romfs/data.bin", data),
        ],
        empty_dirs: vec![],
        meta: vec![(TLV_NPDM, npdm.to_vec())],
    }
}

#[test]
fn a_container_of_two_programs_imports_the_switch2_one_and_the_others_romfs() {
    use relift_switch_formats::npdm;
    use relift_switch_formats::nup;
    const S1_ID: u64 = 0x0400_0000_0000_a000;
    const S2_ID: u64 = 0x0400_0000_0000_a001;
    let d = scratch("import-two-programs");
    let s1_npdm = npdm::build_with("s1", S1_ID, 0x10000, &[], Some((&[0x01], &[0x01])));
    let s2_npdm = npdm::build_with(
        "s2",
        S2_ID,
        0x10000,
        &[],
        Some((&[0x01, 0x80], &[0x01, 0x80])),
    );
    let (s1_main, s2_main) = (synth::nso("s1-main", 0xA1), synth::nso("s2-main", 0xA2));
    let file = put(
        &d,
        "two.nup",
        &nup::build(&[
            two_program(S2_ID, &s2_npdm, &s2_main, b"dummy"),
            two_program(S1_ID, &s1_npdm, &s1_main, b"the full data"),
        ]),
    );
    let out = d.join("out");
    let r = import(&file, &out, &Options::default()).expect("import");
    assert_eq!(r.program_id, S2_ID);
    assert_eq!(main_build_id(&out, &r), [0xA2; 32]);
    assert_eq!(romfs_files(&out)["data.bin"], b"dummy");
    assert_eq!(r.programs, ["programs/040000000000a000"]);
    assert_eq!(
        romfs_files(&out.join("programs/040000000000a000"))["data.bin"],
        b"the full data"
    );
    let chosen = Options {
        program: Some(S1_ID),
        ..Options::default()
    };
    let r = import(&file, &d.join("s1"), &chosen).expect("chosen");
    assert_eq!(
        (r.program_id, r.programs.clone()),
        (S1_ID, vec!["programs/040000000000a001".to_string()])
    );
}
#[test]
fn preflight_rejects_unowned_non_image_outputs() {
    let (d, _) = tree("import-unowned-output");
    let dump = d.join("dump");
    let clean = import(&dump, &d.join("clean"), &Options::default()).unwrap();
    let main = clean.modules.iter().find(|m| m.slot == "main").unwrap();
    for (i, name) in ["modules.toml", "exefs/main", &main.path]
        .into_iter()
        .enumerate()
    {
        let out = d.join(format!("out-{i}"));
        let file = put(&out, name, b"mine");
        let result = import(&dump, &out, &Options::default());
        assert_eq!(read(file), b"mine", "{name}");
        assert!(result.is_err());
        assert!(!out.join("romfs.img").exists());
    }
}
#[cfg(unix)]
#[test]
fn trailing_slash_does_not_bypass_root_link_check() {
    let (d, _) = tree("import-linked-output");
    let target = d.join("target");
    std::fs::create_dir(&target).expect("dir");
    std::os::unix::fs::symlink(&target, d.join("link")).expect("link");
    assert!(import(&d.join("dump"), &d.join("link/"), &Options::default()).is_err());
    assert!(!target.join("romfs.img").exists());
}

#[test]
fn preflight_rechecks_the_receipt_after_progress_callbacks() {
    let (d, _) = tree("import-receipt-conflict");
    let out = d.join("out");
    let receipt = out.join(".relift-import-v1");
    let result = import_with(&d.join("dump"), &out, &Options::default(), &mut |_| {
        if !receipt.exists() {
            put(&out, ".relift-import-v1", b"mine");
        }
    });
    assert!(result.is_err());
    assert_eq!(read(receipt), b"mine");
    assert!(!out.join("romfs.img").exists());
}

#[test]
fn preflight_checks_all_units_before_changing_format() {
    let (d, g) = tree("import-late-dlc");
    let out = d.join("out");
    let first = import(&d.join("dump"), &out, &Options::default()).expect("initial");
    let img = out.join("romfs.img");
    let before = read(img.clone());
    let nup = put(&d, "game.nup", &g.nup());
    let conflict = put(&out.join(&first.dlc[0]), "romfs.map", b"mine");
    assert!(import(&nup, &out, &Options::default()).is_err());
    assert_eq!(read(conflict.clone()), b"mine");
    assert_eq!(read(img.clone()), before);
    assert!(!out.join("romfs.map").exists());
    assert!(!out.join(".relift-retired-0").exists());
    std::fs::remove_file(conflict).expect("resolve");
    let retry = import(&nup, &out, &Options::default()).expect("retry");
    assert_eq!(read(out.join(".relift-retired-0/romfs.img")), before);
    assert!(!img.exists());
    assert_romfs(&out, &retry, &g.updates[1].1.romfs);
    import(&d.join("dump"), &out, &Options::default()).expect("return to tree");
    assert!(!out.join("romfs.map").exists());
    assert_eq!(read(img), before);
}

#[cfg(unix)]
#[test]
fn replacing_an_image_with_identical_bytes_does_not_transfer_ownership() {
    let (d, _) = tree("import-replaced-image");
    let dump = d.join("dump/base");
    let out = d.join("out");
    import(&dump, &out, &Options::default()).expect("initial");
    let img = out.join("romfs.img");
    let before = read(img.clone());
    let copy = put(&d, "copy", &before);
    std::fs::rename(copy, &img).expect("replace");
    std::fs::remove_dir_all(dump.join("romfs")).expect("remove source");
    for _ in 0..2 {
        import(&dump, &out, &Options::default()).expect("reimport");
        assert_eq!(read(img.clone()), before);
    }
}
#[cfg(unix)]
#[test]
fn failed_second_retirement_restores_first_and_can_retry() {
    use std::os::unix::fs::PermissionsExt;
    let (d, _) = tree("import-rollback");
    let dump = d.join("dump");
    let out = d.join("out");
    let second = "dlc/0100123456781001/1";
    put(&dump.join(second), "romfs/second", b"second");
    let initial = import(&dump, &out, &Options::default()).expect("initial");
    let before = read(out.join(".relift-import-v1"));
    std::fs::remove_dir_all(dump.join("dlc")).expect("remove DLC");
    let blocked = out.join(second);
    std::fs::set_permissions(&blocked, std::fs::Permissions::from_mode(0o555)).expect("block");
    let result = import(&dump, &out, &Options::default());
    if result.is_ok() {
        // A privileged runner can rename through a read-only parent.
        assert!(!blocked.exists());
        return;
    }
    std::fs::set_permissions(&blocked, std::fs::Permissions::from_mode(0o755)).expect("restore");
    assert_eq!(read(out.join(".relift-import-v1")), before);
    for rel in &initial.dlc {
        assert!(out.join(rel).join("romfs.img").is_file());
    }
    assert!(!out.join(".relift-retired-0").exists());
    import(&dump, &out, &Options::default()).expect("retry");
    assert!(!out.join("dlc").exists());
}
