//! Common CLI dispatch for a homebrew PlayStation executable.

use std::path::{Path, PathBuf};

const EXE: &[u8] = include_bytes!("../../cpus/mips/tests/ps1exe/gpu.exe");

struct Scratch(PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        let dir = std::env::temp_dir().join(format!("relift-ps1-{name}-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        Self(dir)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn relift_output(dir: &Path, args: &[&str]) -> (bool, String) {
    let tool = option_env!("CARGO_BIN_EXE_relift")
        .or(option_env!("RELIFT_TEST_CLI"))
        .expect("relift CLI");
    let out = relift_proc::command(tool)
        .current_dir(dir)
        .env("XDG_CONFIG_HOME", dir.join("config"))
        .env("XDG_DATA_HOME", dir.join("data"))
        .args(["--cache-dir", "cache", "-j", "1"])
        .args(args)
        .output()
        .unwrap();
    let text = format!(
        "{}{}",
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&out.stderr)
    );
    (out.status.success(), text)
}

fn relift(dir: &Path, args: &[&str]) -> String {
    let (success, text) = relift_output(dir, args);
    assert!(success, "{args:?}: {text}");
    text
}

#[test]
fn imports_ps_exe_by_magic_through_the_common_cli() {
    let scratch = Scratch::new("import");
    relift_cache::write_if_changed(&scratch.0.join("homebrew.dat"), EXE).unwrap();
    relift(&scratch.0, &["import", "homebrew.dat"]);
    let manifest = std::fs::read_to_string(scratch.0.join("relift.toml")).unwrap();
    assert!(manifest.contains("guest = \"ps1\""), "{manifest}");
    assert!(manifest.contains("title = \"homebrew\""), "{manifest}");
}

const SECTOR: usize = 2048;

fn both32(bytes: &mut [u8], n: u32) {
    bytes[..4].copy_from_slice(&n.to_le_bytes());
    bytes[4..8].copy_from_slice(&n.to_be_bytes());
}

fn both16(bytes: &mut [u8], n: u16) {
    bytes[..2].copy_from_slice(&n.to_le_bytes());
    bytes[2..4].copy_from_slice(&n.to_be_bytes());
}

fn record(name: &[u8], lba: u32, len: u32, flags: u8) -> Vec<u8> {
    let mut bytes = vec![0; 33 + name.len() + usize::from(name.len().is_multiple_of(2))];
    bytes[0] = bytes.len() as u8;
    both32(&mut bytes[2..10], lba);
    both32(&mut bytes[10..18], len);
    bytes[25] = flags;
    both16(&mut bytes[28..32], 1);
    bytes[32] = name.len() as u8;
    bytes[33..33 + name.len()].copy_from_slice(name);
    bytes
}

fn iso() -> Vec<u8> {
    let mut iso = vec![0; 24 * SECTOR];
    let pvd = &mut iso[16 * SECTOR..17 * SECTOR];
    pvd[..7].copy_from_slice(b"\x01CD001\x01");
    both32(&mut pvd[80..88], 24);
    both16(&mut pvd[128..132], SECTOR as u16);
    pvd[156..190].copy_from_slice(&record(&[0], 18, SECTOR as u32, 2));
    iso[17 * SECTOR..17 * SECTOR + 7].copy_from_slice(b"\xffCD001\x01");
    let cnf = b"TCB = 4\r\nBoot = cdrom:\\DATA\\demo.exe;1\r\n";
    let root = [
        record(&[0], 18, SECTOR as u32, 2),
        record(&[1], 18, SECTOR as u32, 2),
        record(b"SYSTEM.CNF;1", 20, cnf.len() as u32, 0),
        record(b"DATA", 19, SECTOR as u32, 2),
    ]
    .concat();
    iso[18 * SECTOR..18 * SECTOR + root.len()].copy_from_slice(&root);
    let data = [
        record(&[0], 19, SECTOR as u32, 2),
        record(&[1], 18, SECTOR as u32, 2),
        record(b"DEMO.EXE;1", 21, EXE.len() as u32, 0),
    ]
    .concat();
    iso[19 * SECTOR..19 * SECTOR + data.len()].copy_from_slice(&data);
    iso[20 * SECTOR..20 * SECTOR + cnf.len()].copy_from_slice(cnf);
    iso[21 * SECTOR..21 * SECTOR + EXE.len()].copy_from_slice(EXE);
    iso
}

fn raw(mode: u8, at: usize) -> Vec<u8> {
    let iso = iso();
    let mut raw = vec![0; (iso.len() / SECTOR + at) * 2352];
    let (sectors, _) = iso.as_chunks::<SECTOR>();
    let (records, _) = raw[at * 2352..].as_chunks_mut::<2352>();
    for (src, dst) in sectors.iter().zip(records) {
        dst[1..11].fill(0xff);
        dst[15] = mode;
        let payload = if mode == 1 { 16 } else { 24 };
        dst[payload..payload + SECTOR].copy_from_slice(src);
    }
    raw
}

fn import_disc(scratch: &Scratch, filename: &str) {
    relift(&scratch.0, &["import", filename]);
    let manifest = std::fs::read_to_string(scratch.0.join("relift.toml")).unwrap();
    assert!(manifest.contains("guest = \"ps1\""), "{manifest}");
    assert!(manifest.contains("disc = "), "{manifest}");
    let boot = scratch
        .0
        .join("cache/projects")
        .join(scratch.0.file_name().unwrap())
        .join("import/boot.exe");
    assert_eq!(std::fs::read(boot).unwrap(), EXE);
}

#[test]
fn imports_iso_system_cnf_through_the_common_cli() {
    let scratch = Scratch::new("iso");
    relift_cache::write_if_changed(&scratch.0.join("sample.iso"), &iso()).unwrap();
    import_disc(&scratch, "sample.iso");
}

#[test]
fn imports_raw_mode1_bin_system_cnf_through_the_common_cli() {
    let scratch = Scratch::new("bin");
    relift_cache::write_if_changed(&scratch.0.join("sample.bin"), &raw(1, 0)).unwrap();
    import_disc(&scratch, "sample.bin");
}

#[test]
fn imports_mode2_cue_with_index_01_through_the_common_cli() {
    let scratch = Scratch::new("cue");
    relift_cache::write_if_changed(&scratch.0.join("track one.bin"), &raw(2, 2)).unwrap();
    relift_cache::write_if_changed(&scratch.0.join("sample.cue"), b"FILE \"track one.bin\" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:00:02\r\n").unwrap();
    import_disc(&scratch, "sample.cue");
}

#[test]
fn disc_import_pins_boot_and_all_external_bytes() {
    for (suffix, files) in [
        ("iso", vec![("disc.iso", iso())]),
        ("cue", vec![
            ("disc.cue", b"FILE \"data.bin\" BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00\nFILE \"audio.bin\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n".to_vec()),
            ("data.bin", raw(2, 0)),
            ("audio.bin", vec![0; 2352]),
        ]),
    ] {
        let scratch = Scratch::new(&format!("pin-{suffix}"));
        for (name, bytes) in &files {
            relift_cache::write_if_changed(&scratch.0.join(name), bytes).unwrap();
        }
        let src = format!("disc.{suffix}");
        relift(&scratch.0, &["import", &src]);
        let manifest = scratch.0.join("relift.toml");
        let before = std::fs::read_to_string(&manifest).unwrap();
        for (name, bytes) in files.iter().filter(|(name, _)| !name.ends_with(".cue")) {
            let mut changed = bytes.clone();
            changed[0] ^= 1;
            relift_cache::write_if_changed(&scratch.0.join(name), &changed).unwrap();
            let (success, text) = relift_output(&scratch.0, &["import", &src]);
            assert!(!success && text.contains("disc content"), "{name}: {text}");
            assert_eq!(std::fs::read_to_string(&manifest).unwrap(), before);
            relift_cache::write_if_changed(&scratch.0.join(name), bytes).unwrap();
        }
        relift(&scratch.0, &["import", &src]);
        let game: toml::Table = before.parse().unwrap();
        for key in ["program_sha256", "disc_sha256"] {
            assert_eq!(game["game"][key].as_str().unwrap().len(), 64);
        }
    }
}

#[test]
fn cue_import_names_missing_files_and_does_not_write_a_project() {
    let scratch = Scratch::new("cue-files");
    let data = scratch.0.join("data track.bin");
    let audio = scratch.0.join("audio track.bin");
    relift_cache::write_if_changed(&data, &raw(2, 0)).unwrap();
    relift_cache::write_if_changed(
        &scratch.0.join("sample.cue"),
        b"FILE \"data track.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\nFILE \"audio track.bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 01 00:00:00\n",
    )
    .unwrap();
    let (success, text) = relift_output(&scratch.0, &["import", "sample.cue"]);
    assert!(!success && text.contains("audio track.bin"), "{text}");
    assert!(!scratch.0.join("relift.toml").exists());

    relift_cache::write_if_changed(&audio, &[0; 2352]).unwrap();
    std::fs::remove_file(&data).unwrap();
    let (success, text) = relift_output(&scratch.0, &["import", "sample.cue"]);
    assert!(!success && text.contains("data track.bin"), "{text}");
    assert!(!scratch.0.join("relift.toml").exists());

    relift_cache::write_if_changed(&data, &raw(2, 0)).unwrap();
    import_disc(&scratch, "sample.cue");
}

fn stage_boot(scratch: &Scratch) {
    let input = scratch.0.join("cache/import");
    std::fs::create_dir_all(&input).unwrap();
    relift_cache::write_if_changed(&input.join("boot.exe"), EXE).unwrap();
    relift_cache::write_if_changed(
        &scratch.0.join("relift.toml"),
        b"[game]\nguest = \"ps1\"\ntitle = \"homebrew\"\nimport_dir = \"import\"\n",
    )
    .unwrap();
}

#[test]
fn builds_ps_exe_through_the_common_cli() {
    let scratch = Scratch::new("build");
    stage_boot(&scratch);
    let text = relift(&scratch.0, &["build", "--dev"]);
    assert!(text.contains("0 instructions not lifted"), "{text}");
}

#[test]
fn runs_ps_exe_headless_through_the_common_cli() {
    let scratch = Scratch::new("run");
    stage_boot(&scratch);
    relift(
        &scratch.0,
        &[
            "run",
            "--",
            "--headless",
            "--frames",
            "2",
            "--no-audio",
            "--no-save",
        ],
    );
}
