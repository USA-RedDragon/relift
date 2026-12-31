use super::{Catalog, pixel_fixture};
use crate::shaders::{Shaders, file_loads};
use relift_cache::write_if_changed;
use relift_orbis::Program;
use relift_orbis_formats::synth::{self, Spec};
use std::fs;

fn record(value: u32) -> Vec<u8> {
    let words = [0x7e0002ff, value, 0xf8001c03, 0, 0xbf810000];
    let (mut header, code) = pixel_fixture(&words, 4, [0, 0, 0, 0xc0000, 0, 0], 0x1b8, 0);
    let len = (code.len() as u32).to_le_bytes();
    header[..8].copy_from_slice(b"1234\x18\0\0\0");
    header[68..72].copy_from_slice(&len);
    let mut bytes = (header.len() as u32).to_le_bytes().to_vec();
    bytes.extend(len);
    bytes.extend(header);
    bytes.extend(code);
    bytes
}

fn image() -> Program {
    Program::parse(&synth::build_split(
        &Spec {
            ps5_tags: true,
            ..Spec::default()
        },
        &record(0x38003c00),
    ))
    .unwrap()
}

fn reference(p: &Program, files: &[&[u8]]) -> (String, String) {
    let mut catalog = Catalog::default();
    catalog.whole(&file_loads(p).unwrap());
    for bytes in files {
        catalog.packed(0x1000, bytes);
    }
    catalog.omitted.clear();
    let mut c = String::new();
    let (_, count) = catalog.emit(&mut c).unwrap();
    assert!(count > 0);
    let fields = catalog.emit_indirect(&mut c).unwrap();
    let graphics = format!(".graphics = graphics, .graphics_count = {count}{fields}");
    (
        c,
        format!(".kernels = NULL, .kernel_count = 0,\n        {graphics}"),
    )
}

fn emitted(shaders: &Shaders) -> (String, String) {
    let mut text = String::new();
    let fields = shaders.emit(&mut text).unwrap();
    (text, fields)
}

#[test]
fn whole_image_and_sorted_packed_files_match_reference() {
    let p = image();
    let out = std::env::temp_dir().join(format!("orbis-packed-{}", std::process::id()));
    let dir = out.join("files");
    fs::create_dir_all(&dir).unwrap();
    let checkpoint = out.join("ps5-shaders.v1");
    let program = |shaders: &Shaders| {
        crate::program_c(
            &[&p],
            (shaders, &crate::tls::Tls::default()),
            &crate::Launch::snapshot(true, "sample".into(), None).unwrap(),
            (
                &crate::segments(&p).unwrap(),
                &crate::modules::DataBindings::default(),
            ),
            &[],
            (&[], false),
        )
        .unwrap()
    };
    let build = |packed: Option<&std::path::Path>, hit| {
        let mut cached = false;
        let shaders = Shaders::whole([&p].into_iter(), &out, packed, || cached = true).unwrap();
        if packed.is_none() && cfg!(target_os = "linux") {
            assert_eq!(cached, hit);
        }
        assert!(
            packed.is_none() || !cached,
            "packed catalog reused image checkpoint"
        );
        if packed.is_none() {
            let c = program(&shaders);
            let path = out.join("image.c");
            if path.exists() {
                assert_eq!(fs::read_to_string(path).unwrap(), c);
            } else {
                write_if_changed(&path, c.as_bytes()).unwrap();
                println!("plain-begin\n{c}\nplain-end");
            }
        }
        emitted(&shaders)
    };
    let plain = reference(&p, &[]);
    assert_eq!(build(None, false), plain);
    assert_eq!(build(None, true), plain);
    let source = file_loads(&p).unwrap()[1].0 + 8 + 192;
    assert!(plain.0.contains(&format!(".source = {source:#x}ull")));
    assert!(plain.1.ends_with(".graphics_count = 1"));
    let extra = record(0x3c003800);
    let mut single = Catalog::default();
    single.packed(0x1000, &extra);
    assert!(single.emit(&mut String::new()).unwrap().1 > 0);
    let mut padded = vec![0; 8];
    padded.extend(&extra);
    let duplicate = record(0x38003c00);
    write_if_changed(&dir.join("z"), &extra).unwrap();
    write_if_changed(&dir.join("y"), &extra).unwrap();
    write_if_changed(&dir.join("a"), &padded).unwrap();
    write_if_changed(&dir.join("m"), &duplicate).unwrap();
    let expected = reference(&p, &[&padded, &duplicate, &extra, &extra]);
    assert!(expected.1.ends_with(".graphics_count = 2"));
    assert_ne!(expected, plain);
    assert_eq!(expected, reference(&p, &[&padded]));
    assert_ne!(expected, reference(&p, &[&extra]));
    assert_eq!(
        build(Some(&dir), false),
        expected,
        "packed catalog mismatch"
    );
    assert!(!checkpoint.exists());
    fs::remove_file(dir.join("a")).unwrap();
    assert_eq!(build(Some(&dir), false), reference(&p, &[&extra]));
    assert_eq!(build(None, false), plain);
    assert_eq!(build(None, true), plain);
    fs::remove_file(dir.join("y")).unwrap();
    let mut unsupported = extra;
    unsupported[8 + 92] = 0;
    write_if_changed(&dir.join("z"), &unsupported).unwrap();
    let shaders =
        Shaders::whole([&p].into_iter(), &out, Some(&dir), || panic!("cache hit")).unwrap();
    assert!(shaders.graphics.warnings().any(|s| s.contains("packed:")));
    assert_eq!(emitted(&shaders), plain);
    fs::remove_dir_all(out).unwrap();
}

#[test]
fn invalid_packed_inputs_fail_closed() {
    let p = image();
    let out = std::env::temp_dir().join(format!("orbis-invalid-{}", std::process::id()));
    let dir = out.join("files");
    let entry = dir.join("item");
    let reject = |path: &std::path::Path, reason: &str| {
        let result = Shaders::whole([&p].into_iter(), &out, Some(path), || panic!("cache hit"));
        let Err(error) = result else {
            panic!("accepted {reason}");
        };
        assert!(error.to_string().contains(reason), "{error}");
    };
    reject(&dir, "cannot inspect packed directory");
    fs::create_dir_all(&dir).unwrap();
    reject(&dir, "empty directory");
    fs::create_dir(&entry).unwrap();
    reject(&dir, "regular file");
    fs::remove_dir(&entry).unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt as _;
        let valid = out.join("record");
        write_if_changed(&valid, &record(0)).unwrap();
        std::os::unix::fs::symlink(&valid, &entry).unwrap();
        reject(&dir, "regular file");
        fs::remove_file(&entry).unwrap();
        fs::rename(&valid, &entry).unwrap();
        fs::set_permissions(&entry, fs::Permissions::from_mode(0o0)).unwrap();
        if fs::read(&entry).is_err() {
            reject(&dir, "cannot read packed file");
            println!("unreadable packed file rejected");
        }
        fs::remove_file(&entry).unwrap();
        std::os::unix::fs::symlink(&dir, &entry).unwrap();
        reject(&dir, "regular file");
        reject(&entry, "not a directory");
        fs::remove_file(&entry).unwrap();
    }
    let mut bad = record(0);
    bad.pop();
    write_if_changed(&entry, &bad).unwrap();
    reject(&dir, "no packed graphics record");
    let mut other = image();
    other.ps5 = false;
    let result = Shaders::whole([&p, &other].into_iter(), &out, Some(&dir), || panic!());
    assert!(matches!(result, Err(e) if e.to_string().contains("require PS5 modules")));
    fs::remove_dir_all(out).unwrap();
}

#[test]
fn packed_directory_requires_whole_mode() {
    assert!(crate::packed_directory(false, None).unwrap().is_none());
    let dir = std::ffi::OsString::from("records");
    let error = crate::packed_directory(false, Some(dir.clone())).unwrap_err();
    assert!(error.to_string().contains("requires RELIFT_ORBIS_WHOLE=1"));
    let path = crate::packed_directory(true, Some(dir.clone()))
        .unwrap()
        .unwrap();
    assert_eq!(path, std::path::PathBuf::from(dir));
}
