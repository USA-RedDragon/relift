//! A locally authored project: no repository, wrapping directory or hosting convention.
use super::{Kind, SourceView};
use crate::platform::{BuildInput, Chooser, DeliverFiles, MemFiles, PickKind, StagedPicker};
use relift_nds_formats::checksum::{hex, sha256};
use std::{
    collections::BTreeMap,
    io::{Cursor, Write},
    sync::Arc,
};

const IMAGE: &str = "originals/星の旅.gb";
const NAME: &str = "私の作業 7.ZIP";
#[derive(Clone, Copy, Debug)]
enum State {
    Correct,
    Wrong,
    Missing,
}
struct Upload(Vec<u8>);
impl Chooser for Upload {
    fn open(&self, kind: PickKind, deliver: DeliverFiles) {
        assert_eq!(kind, PickKind::File);
        deliver(vec![(NAME.into(), self.0.clone())]);
    }
}
fn exercise(web: bool, state: State) {
    let mut rom = vec![0u8; 32768];
    rom[0x134..0x138].copy_from_slice(b"TRIP");
    let pin = hex(&sha256(&rom));
    let recipe = format!("[game]\nguest='gb'\nrom='{IMAGE}'\nrom_sha256='{pin}'\n");
    let mut tree = BTreeMap::from([
        ("relift.toml", recipe.into_bytes()),
        ("art/été.png", vec![0, 255, 1]),
        ("mods/青/patch.bin", vec![2, 3]),
        ("elsewhere/星の旅.gb", rom.clone()),
    ]);
    if matches!(state, State::Wrong) {
        rom[0x300] ^= 1;
    }
    if !matches!(state, State::Missing) {
        tree.insert(IMAGE, rom);
    }
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    for (&name, bytes) in &tree {
        zip.start_file(name, zip::write::SimpleFileOptions::default())
            .unwrap();
        zip.write_all(bytes).unwrap();
    }
    let bytes = zip.finish().unwrap().into_inner();
    let home = tempfile::tempdir().unwrap();
    let mut view = SourceView {
        library: Some(home.path().join("library")),
        picker: Some(Kind::File),
        ..Default::default()
    };
    if web {
        view.services.files = Arc::new(MemFiles::default());
        view.services.picker = Arc::new(StagedPicker::new(
            Box::new(Upload(bytes)),
            view.services.files.clone(),
            "input",
        ));
        view.services.picker.start(PickKind::File);
        view.poll_picker();
    } else {
        let path = home.path().join(NAME);
        crate::fixture_file(&path, bytes).unwrap();
        view.select(path);
    }
    let (root, info) = view
        .selection
        .as_ref()
        .unwrap_or_else(|| panic!("{state:?}: {:?}", view.error));
    assert!(info.is_project && info.detected == Some("gb"));
    let files = view.services.files.as_ref();
    assert!(!files.exists(&root.join(".git")));
    for (&name, data) in &tree {
        assert_eq!(&files.read(&root.join(name)).unwrap(), data);
    }
    let original = view.original.as_mut().expect("pinned original check");
    original.finish_check();
    let inputs = crate::project_inputs(files, root).unwrap();
    assert_eq!(inputs.len(), 1);
    let resolved = inputs[0].resolve(files, None);
    match state {
        State::Correct => {
            assert!(original.ready());
            let path = resolved.unwrap();
            assert_eq!(path, root.join(IMAGE));
            if web {
                let mut input = BuildInput::project(files, root).unwrap();
                let paths = BTreeMap::from([(inputs[0].key.clone(), path)]);
                let staged = input
                    .stage_originals(files, root, &paths, &original.bindings())
                    .unwrap();
                assert_eq!(staged[&inputs[0].key], IMAGE);
                let BuildInput::Project(entries) = input else {
                    panic!("raw build")
                };
                assert_eq!(
                    entries,
                    tree.into_iter()
                        .map(|(k, v)| (k.into(), v))
                        .collect::<Vec<_>>()
                );
            }
        }
        State::Wrong => {
            assert!(!original.ready());
            assert!(matches!(resolved, Err(crate::InputError::Mismatch)));
        }
        State::Missing => {
            assert!(!original.ready());
            assert_eq!(original.key(), Some("game.rom"));
            assert!(matches!(resolved, Err(crate::InputError::Missing(_))));
        }
    }
}
#[test]
fn raw_zip_desktop() {
    for state in [State::Correct, State::Wrong, State::Missing] {
        exercise(false, state);
    }
}
#[test]
fn raw_zip_browser() {
    for state in [State::Correct, State::Wrong, State::Missing] {
        exercise(true, state);
    }
}
