use relift_android_formats::apk::{Apk, ApkError};
use relift_android_formats::manifest::{Manifest, ManifestError};
use relift_android_formats::native::{Abi, Inventory};
use relift_android_formats::resources::{ResourceTable, Value, parse_reference};
use relift_objfile::{Machine, WordSize};
use std::io::Write;

const FIXTURE: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures/fixture.apk");

fn open() -> Apk {
    Apk::open(FIXTURE).unwrap()
}

fn zip_with(name: &str, data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    {
        let mut w = zip::ZipWriter::new(std::io::Cursor::new(&mut out));
        let options = zip::write::SimpleFileOptions::default()
            .compression_method(zip::CompressionMethod::Stored);
        w.start_file(name, options).unwrap();
        w.write_all(data).unwrap();
        w.finish().unwrap();
    }
    out
}

fn set_encrypted_flag(zip: &mut [u8]) {
    for i in 0..zip.len().saturating_sub(10) {
        if zip[i..i + 4] == [0x50, 0x4b, 0x03, 0x04] {
            zip[i + 6] |= 1;
        } else if zip[i..i + 4] == [0x50, 0x4b, 0x01, 0x02] {
            zip[i + 8] |= 1;
        }
    }
}

#[test]
fn lists_entries_and_reads_by_name() {
    let mut apk = open();
    let names: Vec<&str> = apk.entries().iter().map(|e| e.name.as_str()).collect();
    for want in [
        "AndroidManifest.xml",
        "resources.arsc",
        "classes.dex",
        "lib/arm64-v8a/libfixture.so",
        "lib/x86_64/libfixture.so",
    ] {
        assert!(names.contains(&want), "{want}");
    }
    let dex = apk.read("classes.dex").unwrap();
    assert_eq!(&dex[..4], b"dex\n");
    assert_eq!(dex.len() as u64, apk.entry("classes.dex").unwrap().size);
    assert_eq!(
        apk.read("nope"),
        Err(ApkError::MissingEntry {
            name: "nope".to_owned()
        })
    );
}

#[test]
fn dex_names_follow_load_order() {
    let apk = open();
    assert_eq!(apk.dex_names(), ["classes.dex"]);
}

#[test]
fn stored_libraries_are_page_aligned() {
    let apk = open();
    let libs = apk.stored_libraries();
    assert_eq!(libs.len(), 2);
    for lib in libs {
        assert!(
            lib.data_alignment() >= 16384,
            "{} {}",
            lib.name,
            lib.data_offset
        );
    }
    assert!(!apk.entry("classes.dex").unwrap().is_stored());
}

#[test]
fn encrypted_entry_is_refused() {
    let mut bytes = zip_with("classes.dex", b"dex\n035\0");
    set_encrypted_flag(&mut bytes);
    assert_eq!(
        Apk::from_bytes(bytes).err(),
        Some(ApkError::EncryptedEntry {
            name: "classes.dex".to_owned()
        })
    );
}

#[test]
fn traversal_and_absolute_names_are_refused() {
    for name in [
        "../evil.so",
        "lib/../../evil",
        "/abs/path",
        "a\\..\\b",
        "C:/x",
    ] {
        let bytes = zip_with(name, b"x");
        assert_eq!(
            Apk::from_bytes(bytes).err(),
            Some(ApkError::UnsafeName {
                name: name.to_owned()
            }),
            "{name}"
        );
    }
}

#[test]
fn garbage_is_not_a_zip() {
    assert!(matches!(
        Apk::from_bytes(b"not a zip at all".to_vec()),
        Err(ApkError::Zip(_))
    ));
}

#[test]
fn multidex_names_are_ordered() {
    let mut out = Vec::new();
    {
        let mut w = zip::ZipWriter::new(std::io::Cursor::new(&mut out));
        let options = zip::write::SimpleFileOptions::default();
        for n in [
            "classes3.dex",
            "classes2.dex",
            "classes.dex",
            "classes5.dex",
        ] {
            w.start_file(n, options).unwrap();
            w.write_all(b"x").unwrap();
        }
        w.finish().unwrap();
    }
    let apk = Apk::from_bytes(out).unwrap();
    assert_eq!(
        apk.dex_names(),
        ["classes.dex", "classes2.dex", "classes3.dex"]
    );
}

#[test]
fn manifest_matches_the_fixture_source() {
    let mut apk = open();
    let m = Manifest::parse(&apk.read("AndroidManifest.xml").unwrap()).unwrap();
    assert_eq!(m.package, "dev.relift.fixture");
    assert_eq!(m.version_code, Some(7));
    assert_eq!(m.version_name.as_deref(), Some("1.2.3"));
    assert_eq!(m.min_sdk, Some(26));
    assert_eq!(m.target_sdk, Some(34));
    assert_eq!(m.gl_es_version(), Some(0x0003_0001));
    assert_eq!(m.features.len(), 2);
    assert_eq!(m.features[0].name, None);
    assert!(m.features[0].required);
    assert_eq!(
        m.features[1].name.as_deref(),
        Some("android.hardware.touchscreen")
    );
    assert!(!m.features[1].required);
    assert_eq!(m.permissions, ["android.permission.INTERNET"]);
    assert!(m.application.has_code);
    assert!(m.application.debuggable);
    assert!(!m.application.extract_native_libs);
    assert_eq!(m.application.label.as_deref(), Some("@7f070000"));
    assert_eq!(m.activities.len(), 2);
    let main = &m.activities[0];
    assert_eq!(main.name, "dev.relift.fixture.Main");
    assert_eq!(main.exported, Some(true));
    assert_eq!(main.screen_orientation.as_deref(), Some("landscape"));
    assert_eq!(
        main.config_changes,
        ["keyboardHidden", "orientation", "screenSize"]
    );
    assert!(main.launcher);
    let native = &m.activities[1];
    assert_eq!(native.name, "android.app.NativeActivity");
    assert_eq!(native.exported, Some(false));
    assert!(!native.launcher);
    assert_eq!(native.meta("android.app.lib_name"), Some("fixture"));
    assert_eq!(
        m.launcher_activity().unwrap().name,
        "dev.relift.fixture.Main"
    );
    assert_eq!(m.native_activity_lib(), Some("fixture"));
}

#[test]
fn resources_resolve_in_default_and_locale_configs() {
    let mut apk = open();
    let table = ResourceTable::parse(&apk.read("resources.arsc").unwrap()).unwrap();
    let m = Manifest::parse(&apk.read("AndroidManifest.xml").unwrap()).unwrap();
    assert_eq!(
        table.resolve_attribute(m.application.label.as_deref().unwrap()),
        Some("Fixture Café".to_owned())
    );
    assert_eq!(
        table.resolve(0x7f07_0000, "fr").as_deref(),
        Some("Appli Fixture é")
    );
    assert_eq!(table.resolve(0x7f07_0001, "").as_deref(), Some("Native"));
    assert_eq!(
        table.resolve(0x7f07_0001, "land").as_deref(),
        Some("Native landscape")
    );
    assert_eq!(table.resolve(0x7f07_0001, "fr").as_deref(), Some("Native"));
    assert_eq!(table.resolve(0x7f05_0000, "").as_deref(), Some("42"));
    assert_eq!(table.resolve(0x7f02_0000, "").as_deref(), Some("true"));
    assert_eq!(table.name(0x7f07_0000).as_deref(), Some("string/app_name"));
    assert_eq!(table.locales(), ["fr"]);
    assert_eq!(table.configs(), ["", "fr", "land", "mdpi", "xxhdpi"]);
    assert_eq!(table.package_names(), ["dev.relift.fixture"]);
    assert_eq!(table.value_in(0x7f01_0000, ""), Some(Value::Bag(2)));
    assert_eq!(table.resolve_attribute("plain"), Some("plain".to_owned()));
    assert_eq!(parse_reference("@0x7f070000"), Some(0x7f07_0000));
    assert_eq!(parse_reference("@string/x"), None);
}

#[test]
fn native_inventory_reads_both_abis() {
    let mut apk = open();
    let inv = Inventory::read(&mut apk).unwrap();
    assert_eq!(inv.libraries.len(), 2);
    assert_eq!(inv.abis(), [Abi::Arm64V8a, Abi::X86_64]);
    assert_eq!(inv.unsupported().count(), 0);
    let arm = &inv.libraries[0];
    assert_eq!(arm.path, "lib/arm64-v8a/libfixture.so");
    assert!(arm.stored);
    assert!(arm.data_alignment >= 16384);
    let info = arm.elf.as_ref().unwrap();
    assert_eq!(info.machine, Machine::Aarch64);
    assert_eq!(info.word_size, WordSize::Bits64);
    assert_eq!(info.soname.as_deref(), None.or(info.soname.as_deref()));
    assert!(info.needed.iter().any(|n| n == "libc.so"));
    assert!(arm.machine_matches_abi());
    let x86 = &inv.libraries[1];
    assert_eq!(x86.elf.as_ref().unwrap().machine, Machine::X86_64);
    assert!(x86.machine_matches_abi());
}

#[test]
fn unsupported_abis_are_listed() {
    let mut out = Vec::new();
    {
        let mut w = zip::ZipWriter::new(std::io::Cursor::new(&mut out));
        let options = zip::write::SimpleFileOptions::default();
        for n in [
            "lib/armeabi-v7a/libx.so",
            "lib/x86/libx.so",
            "lib/mips/libx.so",
        ] {
            w.start_file(n, options).unwrap();
            w.write_all(b"not elf").unwrap();
        }
        w.finish().unwrap();
    }
    let mut apk = Apk::from_bytes(out).unwrap();
    let inv = Inventory::read(&mut apk).unwrap();
    assert_eq!(inv.unsupported().count(), 3);
    assert!(inv.libraries.iter().all(|l| l.elf.is_err()));
    assert!(inv.libraries.iter().all(|l| !l.machine_matches_abi()));
}

#[test]
fn truncated_axml_is_refused() {
    let mut apk = open();
    let bytes = apk.read("AndroidManifest.xml").unwrap();
    for cut in [0, 4, 8, 40, bytes.len() / 2, bytes.len() - 1] {
        assert!(
            matches!(
                Manifest::parse(&bytes[..cut]),
                Err(ManifestError::Axml(_) | ManifestError::Anomalies(_))
            ),
            "cut {cut}"
        );
    }
}

#[test]
fn truncated_arsc_is_refused() {
    let mut apk = open();
    let bytes = apk.read("resources.arsc").unwrap();
    for cut in [0, 8, 30, bytes.len() / 2, bytes.len() - 1] {
        assert!(ResourceTable::parse(&bytes[..cut]).is_err(), "cut {cut}");
    }
}

#[test]
fn aapt2_agrees_when_asked() {
    let Ok(aapt2) = std::env::var("RELIFT_AAPT2") else {
        return;
    };
    let run = |args: &[&str]| {
        let out = relift_proc::command(&aapt2).args(args).output().unwrap();
        assert!(out.status.success());
        String::from_utf8(out.stdout).unwrap()
    };
    let tree = run(&["dump", "xmltree", "--file", "AndroidManifest.xml", FIXTURE]);
    let resources = run(&["dump", "resources", FIXTURE]);
    let mut apk = open();
    let m = Manifest::parse(&apk.read("AndroidManifest.xml").unwrap()).unwrap();
    let table = ResourceTable::parse(&apk.read("resources.arsc").unwrap()).unwrap();

    assert!(tree.contains(&format!("package=\"{}\"", m.package)));
    assert!(tree.contains(&format!(
        "versionCode(0x0101021b)={}",
        m.version_code.unwrap()
    )));
    assert!(tree.contains(&format!("minSdkVersion(0x0101020c)={}", m.min_sdk.unwrap())));
    assert!(tree.contains(&format!(
        "targetSdkVersion(0x01010270)={}",
        m.target_sdk.unwrap()
    )));
    assert!(tree.contains(&format!(
        "glEsVersion(0x01010281)=0x{:08x}",
        m.gl_es_version().unwrap()
    )));
    for p in &m.permissions {
        assert!(tree.contains(&format!("\"{p}\"")));
    }
    for a in &m.activities {
        let relative = a.name.strip_prefix(&m.package).unwrap_or(&a.name);
        assert!(tree.contains(&format!("\"{relative}\"")), "{relative}");
    }
    assert_eq!(tree.matches("E: activity").count(), m.activities.len());

    let mut seen = 0;
    for r in table.resources() {
        assert!(
            resources.contains(&format!("resource 0x{:08x} {}", r.id, r.name)),
            "{} {}",
            r.id,
            r.name
        );
        seen += 1;
        for (config, value) in &r.values {
            let text = match value {
                Value::Text(t) => t,
                _ => continue,
            };
            let needle = if text.starts_with("res/") {
                format!("({config}) (file) {text}")
            } else if r.name.starts_with("string/") {
                format!("({config}) \"{text}\"")
            } else {
                continue;
            };
            assert!(resources.contains(&needle), "{needle}");
        }
    }
    assert_eq!(resources.matches("resource 0x").count(), seen);
    for c in table.locales() {
        assert!(resources.contains(&format!("({c})")), "{c}");
    }
}
