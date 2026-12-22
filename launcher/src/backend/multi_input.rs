//! Two independent originals in a project ZIP: an image and its typed ABI.
use super::{checked_originals, native_originals};
use crate::{
    inspect::original::check_originals,
    platform::{BuildInput, Disk, Files, MemFiles},
    project_inputs, project_zip, BuildRequest, InputError,
};
use std::{
    io::{Cursor, Write},
    path::Path,
};

const RECIPE: &[u8] = b"# Keep this comment\n[library]\nguest='linux'\nnamespace='demo'\nroot='bin/demo.so'\nabi='api.toml'\n";
const IMAGE: &[u8] = b"\x7fELFdemo";
const ABI: &[u8] = b"namespace='demo'\n[exports]\nadd='u64(u64,u64)'\n";

fn unpack(files: &dyn Files, project: &Path, bundled: &[(&str, &[u8])]) -> BuildRequest {
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    for (name, bytes) in std::iter::once(("relift.toml", RECIPE)).chain(bundled.iter().copied()) {
        zip.start_file(
            format!("demo-main/{name}"),
            zip::write::SimpleFileOptions::default(),
        )
        .unwrap();
        zip.write_all(bytes).unwrap();
    }
    for (name, bytes) in project_zip::unpack(&zip.finish().unwrap().into_inner()).unwrap() {
        files.write(&project.join(name), &bytes).unwrap();
    }
    BuildRequest {
        cache_namespace: None,
        library: None,
        inputs: None,
        title: "Demo".into(),
        project: project.to_owned(),
        commands: vec![vec!["build".into()]],
        target_ms: vec![],
        host_dir: None,
        targets: String::new(),
        runtime: String::new(),
        source: None,
        originals: Default::default(),
        kind: crate::platform::BuildKind::Library,
        web_jobs: 0,
    }
}

#[test]
fn zip_requires_the_second_input_and_rechecks_the_selected_abi() {
    let files = MemFiles::default();
    let project = Path::new("input/project0");
    let mut request = unpack(&files, project, &[("bin/demo.so", IMAGE)]);
    let mut inputs = project_inputs(&files, project).unwrap();
    assert_eq!(inputs.len(), 2);
    assert!(matches!(
        check_originals(&files, &mut inputs, &request.originals, 0),
        (1, Err(InputError::Missing(_)))
    ));
    assert!(checked_originals(&files, &request)
        .unwrap_err()
        .contains("library.abi"));
    let pick = Path::new("input/local/api.toml");
    request
        .originals
        .insert("library.abi".into(), pick.to_owned());
    files.write(pick, ABI).unwrap();
    assert_eq!(
        check_originals(&files, &mut inputs, &request.originals, 1)
            .1
            .unwrap(),
        pick
    );
    for wrong in [
        b"namespace='other'\n[exports]\nadd='u64(u64,u64)'".as_slice(),
        b"namespace='demo'\n[exports]\nadd=42",
        b"namespace='demo'\n[exports]\nadd=' '",
    ] {
        files.write(pick, wrong).unwrap();
        assert!(checked_originals(&files, &request)
            .unwrap_err()
            .contains("library.abi"));
    }
    assert_eq!(files.read(&project.join("relift.toml")).unwrap(), RECIPE);
}
#[test]
fn web_stages_only_the_missing_abi_alongside_the_bundled_image() {
    let files = MemFiles::default();
    let project = Path::new("input/project0");
    let mut request = unpack(&files, project, &[("bin/demo.so", IMAGE)]);
    let selected = Path::new("input/picked/api.toml");
    files.write(selected, ABI).unwrap();
    request
        .originals
        .insert("library.abi".into(), selected.to_owned());
    let resolved = checked_originals(&files, &request).unwrap();
    let mut input = BuildInput::project(&files, project).unwrap();
    let names = input
        .stage_originals(&files, project, &resolved, &request.originals)
        .unwrap();
    let BuildInput::Project(entries) = input else {
        panic!("expected existing project")
    };
    assert_eq!(entries.len(), 3);
    let staged: std::collections::BTreeMap<_, _> = entries.into_iter().collect();
    assert_eq!(names["library.root"], "bin/demo.so");
    assert_eq!(staged[&names["library.root"]], IMAGE);
    assert_eq!(staged[&names["library.abi"]], ABI);
    assert_eq!(staged["relift.toml"], RECIPE);
    assert_eq!(files.read(&project.join("relift.toml")).unwrap(), RECIPE);
    assert_eq!(files.list(project).unwrap(), ["bin", "relift.toml"]);
}

#[test]
fn native_explicit_image_overrides_a_complete_zip_without_fallback() {
    let files = Disk::ambient();
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path().canonicalize().unwrap();
    let project = root.join("project");
    let mut request = unpack(
        &files,
        &project,
        &[("bin/demo.so", IMAGE), ("api.toml", ABI)],
    );
    let bundled = native_originals(&request).unwrap();
    assert_eq!(bundled["library.root"], project.join("bin/demo.so"));
    assert_eq!(bundled["library.abi"], project.join("api.toml"));
    let picked = root.join("local.so");
    request
        .originals
        .insert("library.root".into(), picked.clone());
    assert!(native_originals(&request)
        .unwrap_err()
        .contains("library.root"));
    files.write(&picked, b"not ELF").unwrap();
    assert!(native_originals(&request)
        .unwrap_err()
        .contains("library.root"));
    files.write(&picked, b"\x7fELFlocal").unwrap();
    let mixed = native_originals(&request).unwrap();
    assert_eq!(mixed["library.root"], picked);
    assert_eq!(mixed["library.abi"], bundled["library.abi"]);
    assert_eq!(files.read(&project.join("relift.toml")).unwrap(), RECIPE);
    assert_eq!(files.read(&project.join("bin/demo.so")).unwrap(), IMAGE);
    assert_eq!(
        files.list(&project).unwrap(),
        ["api.toml", "bin", "relift.toml"]
    );
}
