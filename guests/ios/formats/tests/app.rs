use relift_ios_formats::bundle::{App, EmbeddedKind, parse_info};
use relift_ios_formats::manifest::Manifest;
use relift_ios_formats::{Dictionary, Error, Value};
use std::io::Write;
use std::path::{Path, PathBuf};

const ARM64: u32 = 0x0100_000c;
const X86_64: u32 = 0x0100_0007;

fn scratch(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("ios-formats-{}-{name}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn command(cmd: u32, words: &[u32]) -> Vec<u8> {
    let mut c = Vec::new();
    c.extend(cmd.to_le_bytes());
    c.extend(((words.len() as u32 + 2) * 4).to_le_bytes());
    for w in words {
        c.extend(w.to_le_bytes());
    }
    c
}

fn thin(cpu: u32, sub: u32, file_type: u32, cmds: &[Vec<u8>]) -> Vec<u8> {
    let size: usize = cmds.iter().map(Vec::len).sum();
    let mut h = Vec::new();
    for w in [
        0xfeed_facfu32,
        cpu,
        sub,
        file_type,
        cmds.len() as u32,
        size as u32,
        0,
        0,
    ] {
        h.extend(w.to_le_bytes());
    }
    for c in cmds {
        h.extend(c);
    }
    h
}

fn build(platform: u32) -> Vec<u8> {
    command(0x32, &[platform, 0x000c_0000, 0x0010_0100, 0])
}

fn macho(platform: u32) -> Vec<u8> {
    thin(ARM64, 0, 2, &[build(platform)])
}

fn fat(slices: &[Vec<u8>], cpus: &[u32]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend(0xcafe_babeu32.to_be_bytes());
    out.extend((slices.len() as u32).to_be_bytes());
    let mut off = 4096u32;
    let mut body = Vec::new();
    for (s, c) in slices.iter().zip(cpus) {
        for w in [*c, 0, off, s.len() as u32, 14] {
            out.extend(w.to_be_bytes());
        }
        body.push((off, s));
        off += 4096;
    }
    out.resize(4096, 0);
    for (o, s) in body {
        out.resize(o as usize, 0);
        out.extend(s.iter());
    }
    out
}

fn info(exec: &str) -> Vec<u8> {
    let mut d = Dictionary::new();
    d.insert(
        "CFBundleIdentifier".into(),
        Value::String("dev.test.app".into()),
    );
    d.insert("CFBundleExecutable".into(), Value::String(exec.into()));
    d.insert(
        "CFBundleShortVersionString".into(),
        Value::String("1.2".into()),
    );
    d.insert("CFBundleVersion".into(), Value::String("34".into()));
    d.insert("MinimumOSVersion".into(), Value::String("12.0".into()));
    d.insert(
        "UIDeviceFamily".into(),
        Value::Array(vec![Value::Integer(1.into()), Value::Integer(2.into())]),
    );
    d.insert(
        "UIRequiredDeviceCapabilities".into(),
        Value::Array(vec![Value::String("arm64".into())]),
    );
    d.insert(
        "UILaunchStoryboardName".into(),
        Value::String("Launch".into()),
    );
    d.insert(
        "UISupportedInterfaceOrientations".into(),
        Value::Array(vec![Value::String("UIInterfaceOrientationPortrait".into())]),
    );
    let mut out = Vec::new();
    Value::Dictionary(d).to_writer_binary(&mut out).unwrap();
    out
}

fn fw_info(exec: &str) -> Vec<u8> {
    let mut d = Dictionary::new();
    d.insert("CFBundleExecutable".into(), Value::String(exec.into()));
    let mut out = Vec::new();
    Value::Dictionary(d).to_writer_xml(&mut out).unwrap();
    out
}

fn app_files(app: &str, main: Vec<u8>) -> Vec<(String, Vec<u8>)> {
    let p = |r: &str| format!("Payload/{app}.app/{r}");
    vec![
        (p("Info.plist"), info("Game")),
        (p("Game"), main),
        (p("Frameworks/Fx.framework/Info.plist"), fw_info("Fx")),
        (
            p("Frameworks/Fx.framework/Fx"),
            thin(ARM64, 2, 6, &[build(2)]),
        ),
        (
            p("Frameworks/libz.dylib"),
            thin(ARM64, 0, 6, &[command(0x25, &[0x000b_0000, 0x000b_0000])]),
        ),
        (p("PlugIns/Share.appex/Info.plist"), fw_info("Share")),
        (p("_CodeSignature/CodeResources"), vec![0; 50]),
        (p("assets/a.bin"), vec![1; 100]),
        (p("Launch.storyboardc/x"), vec![2; 20]),
    ]
}

fn zip_of(name: &str, files: &[(String, Vec<u8>)]) -> PathBuf {
    let path = scratch(name).join("a.ipa");
    let mut z = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let o = zip::write::SimpleFileOptions::default();
    for (n, b) in files {
        z.start_file(n.as_str(), o).unwrap();
        z.write_all(b).unwrap();
    }
    let bytes = z.finish().unwrap().into_inner();
    relift_cache::write_if_changed(&path, &bytes).unwrap();
    path
}

fn dir_of(name: &str, files: &[(String, Vec<u8>)]) -> PathBuf {
    let root = scratch(name);
    for (n, b) in files {
        let p = root.join(n);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&p, b).unwrap();
    }
    root
}

fn open(p: &Path) -> Result<App, Error> {
    App::open(p)
}

#[test]
fn an_ipa_with_one_app_reads_info_binaries_and_resources() {
    let app = open(&zip_of("one", &app_files("Game", macho(2)))).unwrap();
    assert_eq!(app.name, "Game.app");
    assert_eq!(app.info.identifier, "dev.test.app");
    assert_eq!(app.info.executable, "Game");
    assert_eq!(app.info.short_version.as_deref(), Some("1.2"));
    assert_eq!(app.info.version.as_deref(), Some("34"));
    assert_eq!(app.info.minimum_os.as_deref(), Some("12.0"));
    assert_eq!(app.info.device_family, [1, 2]);
    assert_eq!(app.info.required_capabilities, ["arm64"]);
    assert_eq!(app.info.launch_storyboard.as_deref(), Some("Launch"));
    assert_eq!(app.info.orientations, ["UIInterfaceOrientationPortrait"]);
    assert_eq!(
        (app.main.platform, app.main.minos, app.main.sdk),
        (2, 0x000c_0000, 0x0010_0100)
    );
    let e: Vec<(&str, EmbeddedKind, bool)> = app
        .embedded
        .iter()
        .map(|e| (e.path.as_str(), e.kind, e.binary.is_some()))
        .collect();
    assert_eq!(
        e,
        [
            ("Frameworks/Fx.framework/Fx", EmbeddedKind::Framework, true),
            ("Frameworks/libz.dylib", EmbeddedKind::Dylib, true),
            ("PlugIns/Share.appex", EmbeddedKind::Appex, false),
        ]
    );
    assert!(app.embedded[0].binary.as_ref().unwrap().arm64e);
    assert!(
        app.resources
            .iter()
            .all(|r| !r.path.contains("_CodeSignature"))
    );
    assert!(
        app.resources
            .iter()
            .any(|r| r.path == "assets/a.bin" && r.size == 100)
    );
}

#[test]
fn the_extracted_directory_equals_the_ipa() {
    let files = app_files("Game", macho(2));
    let a = open(&zip_of("eq-zip", &files)).unwrap();
    let b = open(&dir_of("eq-dir", &files)).unwrap();
    let c = open(&dir_of("eq-app", &files).join("Payload/Game.app")).unwrap();
    let m = Manifest::of(&a).render();
    assert_eq!(m, Manifest::of(&b).render());
    assert_eq!(m, Manifest::of(&c).render());
    assert_eq!(a.resources, b.resources);
    assert!(m.contains("bundle-id: dev.test.app\n"));
    assert!(m.contains("devices: iphone,ipad\n"));
    assert!(m.contains("binary: appex PlugIns/Share.appex unchecked minos=- encrypted=false\n"));
}

#[test]
fn two_apps_are_an_error() {
    let mut files = app_files("A", macho(2));
    files.extend(app_files("B", macho(2)));
    assert!(matches!(open(&zip_of("two", &files)), Err(Error::MultipleApps(a)) if a.len() == 2));
    assert!(matches!(
        open(&dir_of("two-dir", &files)),
        Err(Error::MultipleApps(_))
    ));
}

#[test]
fn no_app_is_an_error() {
    let files = vec![("Payload/readme.txt".to_string(), vec![1])];
    assert!(matches!(open(&zip_of("none", &files)), Err(Error::NoApp)));
}

#[test]
fn zip_slip_names_are_refused() {
    for bad in ["Payload/../evil", "/etc/passwd", "Payload/Game.app/../../x"] {
        let mut files = app_files("Game", macho(2));
        files.push((bad.to_string(), vec![1]));
        assert!(
            matches!(open(&zip_of("slip", &files)), Err(Error::ZipSlip(_))),
            "{bad}"
        );
    }
}

#[test]
fn a_fat_file_picks_its_arm64_slice() {
    let x = thin(X86_64, 0, 2, &[build(1)]);
    let main = fat(&[x, macho(2)], &[X86_64, ARM64]);
    let app = open(&zip_of("fat", &app_files("Game", main))).unwrap();
    assert_eq!(app.main.platform, 2);
    let x = thin(X86_64, 0, 2, &[build(2)]);
    let main = fat(&[x], &[X86_64]);
    assert!(matches!(
        open(&zip_of("fat-x", &app_files("Game", main))),
        Err(Error::NoArm64 { .. })
    ));
}

#[test]
fn an_encrypted_binary_is_refused_by_name() {
    let enc = thin(
        ARM64,
        0,
        2,
        &[build(2), command(0x2c, &[16384, 4096, 1, 0])],
    );
    match open(&zip_of("enc", &app_files("Game", enc))) {
        Err(Error::Encrypted { path }) => assert_eq!(path, "Game"),
        other => panic!("{other:?}"),
    }
    let clear = thin(
        ARM64,
        0,
        2,
        &[build(2), command(0x2c, &[16384, 4096, 0, 0])],
    );
    assert!(open(&zip_of("clear", &app_files("Game", clear))).is_ok());
    let mut files = app_files("Game", macho(2));
    files[3].1 = thin(ARM64, 2, 6, &[build(2), command(0x2c, &[0, 0, 1, 0])]);
    assert!(
        matches!(open(&zip_of("enc-fw", &files)), Err(Error::Encrypted { path }) if path.ends_with("Fx"))
    );
}

#[test]
fn platforms_are_checked() {
    assert!(matches!(
        open(&zip_of("sim", &app_files("Game", macho(7)))),
        Err(Error::Simulator { path }) if path == "Game"
    ));
    assert!(matches!(
        open(&zip_of("mac", &app_files("Game", macho(1)))),
        Err(Error::MacOs { .. })
    ));
    assert!(open(&zip_of("cat", &app_files("Game", macho(6)))).is_ok());
    assert!(matches!(
        open(&zip_of("tv", &app_files("Game", macho(3)))),
        Err(Error::UnsupportedPlatform { platform: 3, .. })
    ));
    let none = thin(ARM64, 0, 2, &[]);
    assert!(matches!(
        open(&zip_of("nop", &app_files("Game", none))),
        Err(Error::NoPlatform { .. })
    ));
}

#[test]
fn version_min_iphoneos_gives_ios() {
    let old = thin(ARM64, 0, 2, &[command(0x25, &[0x0009_0000, 0x000a_0200])]);
    let app = open(&zip_of("old", &app_files("Game", old))).unwrap();
    assert_eq!(
        (app.main.platform, app.main.minos, app.main.sdk),
        (2, 0x0009_0000, 0x000a_0200)
    );
}

#[test]
fn info_plist_needs_identifier_and_executable() {
    let mut d = Dictionary::new();
    d.insert("CFBundleExecutable".into(), Value::String("x".into()));
    let mut out = Vec::new();
    Value::Dictionary(d).to_writer_binary(&mut out).unwrap();
    assert!(matches!(parse_info(&out), Err(Error::Info(_))));
    assert!(parse_info(b"junk").is_err());
}
