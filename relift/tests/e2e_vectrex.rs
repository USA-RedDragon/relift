//! End to end for the Vectrex guest on synthetic cartridges assembled here
//! (never game data), imported and built through the `relift` CLI and run
//! headless. The first cartridge draws a box through direct VIA writes with
//! no call into the system ROM and no ROM supplied: the beam's segments
//! the program dumps equal the machine model (four moving lines of equal
//! length, closing the box) and the rendered frame is lit along the box's
//! edges. The second calls 0xF1AF with no ROM and stops with the report
//! that names the system ROM and the target. The third has a synthetic 8
//! KiB stand-in system ROM (not a console ROM) whose RESET code sets up the
//! VIA and enters the cartridge: the same lines are drawn only because the
//! run began at the ROM's RESET vector. Skipped with a note when clang is
//! not on `PATH`.

mod tiny;

use std::path::{Path, PathBuf};

const ORB: u16 = 0xD000;
const ORA: u16 = 0xD001;
const DDRB: u16 = 0xD002;
const DDRA: u16 = 0xD003;
const PCR: u16 = 0xD00C;
const HALF_W: i64 = 303_826;
const HALF_H: i64 = 405_101;
const PIC_W: i64 = 450;
const PIC_H: i64 = 600;

fn header() -> Vec<u8> {
    let mut v = b"g GCE 2026".to_vec();
    v.push(0x80);
    v.extend(0xFD0Du16.to_be_bytes());
    v.extend([0xF8, 0x50, 0x20, 0xC0]);
    v.extend(b"SYNTHETIC");
    v.push(0x80);
    v.push(0);
    v
}

fn cart(code: &[u8]) -> Vec<u8> {
    let mut v = header();
    v.extend_from_slice(code);
    v.resize(0x1000, 0xFF);
    v
}

fn store(code: &mut Vec<u8>, addr: u16, value: u8) {
    code.extend([0x86, value, 0xB7, (addr >> 8) as u8, addr as u8]);
}

fn init(code: &mut Vec<u8>) {
    store(code, ORB, 0x81);
    store(code, DDRB, 0xFF);
    store(code, DDRA, 0xFF);
    store(code, PCR, 0xEE);
}

fn line(code: &mut Vec<u8>, x: i8, y: i8) {
    store(code, ORB, 0x80);
    store(code, ORA, y as u8);
    store(code, ORB, 0x81);
    store(code, ORA, x as u8);
    store(code, ORB, 0x01);
    code.extend([0x86, 20, 0x4A, 0x26, 0xFD]);
    store(code, ORB, 0x81);
}

fn lines(code: &mut Vec<u8>) {
    store(code, ORB, 0x84);
    store(code, ORA, 0x60);
    store(code, ORB, 0x81);
    store(code, ORA, 0);
    for (x, y) in [(16, 0), (0, 16), (-16, 0), (0, -16)] {
        line(code, x, y);
    }
    code.extend([0x20, 0xFE]);
}

fn box_cart() -> Vec<u8> {
    let mut c = Vec::new();
    init(&mut c);
    lines(&mut c);
    cart(&c)
}

fn bare_cart() -> Vec<u8> {
    let mut c = Vec::new();
    lines(&mut c);
    cart(&c)
}

fn psg_write(code: &mut Vec<u8>, reg: u8, value: u8) {
    store(code, ORA, reg);
    store(code, ORB, 0x99);
    store(code, ORB, 0x81);
    store(code, ORA, value);
    store(code, ORB, 0x91);
    store(code, ORB, 0x81);
}

fn input_tone_cart() -> Vec<u8> {
    let mut c = Vec::new();
    init(&mut c);
    psg_write(&mut c, 0, 40);
    psg_write(&mut c, 1, 0);
    psg_write(&mut c, 7, 0x3E);
    store(&mut c, ORA, 14);
    store(&mut c, ORB, 0x99);
    store(&mut c, ORB, 0x81);
    store(&mut c, DDRA, 0);
    store(&mut c, ORB, 0x89);
    c.extend([0xB6, 0xD0, 0x01, 0x85, 1, 0x26, 30]);
    store(&mut c, ORB, 0x81);
    store(&mut c, DDRA, 0xFF);
    psg_write(&mut c, 8, 15);
    c.extend([0x20, 0xFE]);
    cart(&c)
}

fn rom_call_cart() -> Vec<u8> {
    cart(&[0xBD, 0xF1, 0xAF, 0x20, 0xFE])
}

fn system_rom() -> Vec<u8> {
    let mut v = vec![0x12u8; 0x2000];
    let mut c = Vec::new();
    init(&mut c);
    c.extend([0x7E, 0x00, header().len() as u8]);
    v[..c.len()].copy_from_slice(&c);
    for i in 0..7 {
        v[0x1FF2 + 2 * i..0x1FF4 + 2 * i].copy_from_slice(&0xE000u16.to_be_bytes());
    }
    v
}

fn toml_string(s: &str) -> String {
    format!("\"{}\"", s.replace('\\', "\\\\").replace('"', "\\\""))
}

fn build(name: &str, rom: &[u8], bios: Option<&[u8]>) -> (PathBuf, PathBuf, String) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("cart.vec");
    relift_cache::write_if_changed(&image, rom).expect("the image is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let mut toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("guest = \"vectrex\""), "{toml}");
    if let Some(b) = bios {
        let path = root.join("stand-in-system.bin");
        relift_cache::write_if_changed(&path, b).expect("the ROM is writable");
        toml.push_str(&format!(
            "bios = {}\n",
            toml_string(&path.display().to_string())
        ));
        relift_cache::write_if_changed(&manifest, toml.as_bytes())
            .expect("relift.toml is writable");
    }
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    let host = root.join("cache/projects/sample/build/host");
    (root, host, stderr)
}

struct Seg {
    x0: i64,
    y0: i64,
    x1: i64,
    y1: i64,
}

fn frames(path: &Path) -> Vec<Vec<Seg>> {
    let text = std::fs::read_to_string(path).expect("the segments file");
    let mut out: Vec<Vec<Seg>> = Vec::new();
    for l in text.lines() {
        let n: Vec<i64> = l
            .split_whitespace()
            .filter_map(|t| t.parse().ok())
            .collect();
        if l.starts_with("frame") {
            out.push(Vec::new());
        } else if n.len() == 7 {
            out.last_mut().expect("a frame header").push(Seg {
                x0: n[0],
                y0: n[1],
                x1: n[2],
                y1: n[3],
            });
        }
    }
    out
}

fn moving(f: &[Seg]) -> Vec<&Seg> {
    f.iter().filter(|s| s.x0 != s.x1 || s.y0 != s.y1).collect()
}

fn ppm(path: &Path) -> Vec<u8> {
    let b = std::fs::read(path).expect("the picture");
    let mut at = 0;
    let mut fields = 0;
    while fields < 4 {
        while b[at].is_ascii_whitespace() {
            at += 1;
        }
        while !b[at].is_ascii_whitespace() {
            at += 1;
        }
        fields += 1;
    }
    at += 1;
    b[at..].to_vec()
}

fn lit_near(rgb: &[u8], x: i64, y: i64) -> bool {
    let px = (x + HALF_W) * PIC_W / (2 * HALF_W);
    let py = (HALF_H - y) * PIC_H / (2 * HALF_H);
    for dy in -2..=2 {
        for dx in -2..=2 {
            let (qx, qy) = (px + dx, py + dy);
            if (0..PIC_W).contains(&qx) && (0..PIC_H).contains(&qy) {
                let i = ((qy * PIC_W + qx) * 3) as usize;
                if rgb[i..i + 3].iter().any(|&c| c > 0) {
                    return true;
                }
            }
        }
    }
    false
}

fn run(host: &Path, root: &Path, n: &str, extra: &[&str]) -> std::process::Output {
    relift_proc::command(host.join("sample"))
        .args(["--headless", "--frames", n, "--no-audio"])
        .args(extra)
        .env("RELIFT_REPORT_DIR", root)
        .output()
        .expect("the program runs")
}

fn check_box(root: &Path, host: &Path) {
    let seg = root.join("segs.txt");
    let pic = root.join("pic.ppm");
    let out = run(host, root, "3", &["--segments", &seg.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let f = frames(&seg);
    assert_eq!(f.len(), 3);
    let m = moving(&f[0]);
    assert_eq!(m.len(), 4, "four lines in the first frame");
    assert!(moving(&f[1]).is_empty() && moving(&f[2]).is_empty());
    let len = m[0].x1 - m[0].x0;
    assert!(len > 0 && len % (16 * 17) == 0, "{len}");
    assert_eq!((m[0].y1, m[0].y0), (m[0].y0, m[0].y0));
    assert_eq!((m[1].x1 - m[1].x0, m[1].y1 - m[1].y0), (0, len));
    assert_eq!((m[2].x1 - m[2].x0, m[2].y1 - m[2].y0), (-len, 0));
    assert_eq!((m[3].x1 - m[3].x0, m[3].y1 - m[3].y0), (0, -len));
    for w in m.windows(2) {
        assert_eq!((w[0].x1, w[0].y1), (w[1].x0, w[1].y0));
    }
    assert_eq!((m[3].x1, m[3].y1), (m[0].x0, m[0].y0));
    let out = run(host, root, "1", &["--ppm", &pic.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let rgb = ppm(&pic);
    let after = root.join("after.ppm");
    let out = run(host, root, "2", &["--ppm", &after.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let stopped = ppm(&after);
    assert!(rgb != stopped, "the box is not redrawn on the second frame");
    assert!(
        stopped.iter().filter(|&&value| value != 0).count()
            < rgb.iter().filter(|&&value| value != 0).count()
    );
    let glow = root.join("glow.ppm");
    let sharp = root.join("sharp.ppm");
    for (style, path) in [("glow", &glow), ("sharp", &sharp)] {
        let out = relift_proc::command(host.join("sample"))
            .args(["--headless", "--frames", "1", "--no-audio", "--ppm"])
            .arg(path)
            .arg("--relift-set")
            .arg(format!("video.vectrex_style={style}"))
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    assert!(rgb == ppm(&glow), "the default is Glow");
    let sharp_rgb = ppm(&sharp);
    assert!(
        rgb.iter().zip(&sharp_rgb).any(|(&g, &s)| g > 0 && s == 0),
        "only Glow lights pixels outside the sharp line"
    );
    for s in &m {
        assert!(lit_near(&rgb, (s.x0 + s.x1) / 2, (s.y0 + s.y1) / 2), "edge");
        assert!(lit_near(&rgb, s.x0, s.y0), "corner");
    }
    assert!(
        !lit_near(&sharp_rgb, m[0].x0 + len / 2, m[0].y0 + len / 2),
        "the Sharp box has a dark interior"
    );
}

#[test]
fn a_box_drawn_with_direct_via_writes_builds_and_renders_with_no_system_rom() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-vectrex-box", &box_cart(), None);
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    assert!(stderr.contains("0 unresolved"), "{stderr}");
    let unresolved = std::fs::read_to_string(host.join("unresolved.txt")).expect("unresolved.txt");
    assert!(unresolved.is_empty(), "{unresolved}");
    check_box(&root, &host);
    let info = relift_proc::command(host.join("sample"))
        .arg("--relift-info")
        .output()
        .expect("the program reports its settings");
    assert!(info.status.success());
    let info: serde_json::Value = serde_json::from_slice(&info.stdout).expect("settings JSON");
    let settings = info["settings"]["runtime"]
        .as_array()
        .expect("runtime settings");
    let style = settings
        .iter()
        .find(|entry| entry["key"] == "video.vectrex_style")
        .expect("Vector style is declared");
    assert_eq!(style["default"], "glow");
    let project = root.join("sample");
    let manifest = project.join("relift.toml");
    let mut text = std::fs::read_to_string(&manifest).expect("project settings");
    text.push_str("\n[defaults.video]\nvectrex_style = \"sharp\"\n");
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("the manifest is writable");
    let cache = root.join("cache").display().to_string();
    let rebuilt = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        rebuilt.status.success(),
        "{}",
        String::from_utf8_lossy(&rebuilt.stderr)
    );
    let baked = root.join("baked.ppm");
    let out = run(&host, &root, "1", &["--ppm", &baked.display().to_string()]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(
        ppm(&baked) == ppm(&root.join("sharp.ppm")),
        "the project default selects Sharp"
    );
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_scripted_button_controls_the_tone_in_captured_audio() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, _) = build("e2e-vectrex-input-tone", &input_tone_cart(), None);
    let capture = |name: &str, script: &str, binding: Option<&str>| {
        let path = root.join(name);
        let mut command = relift_proc::command(host.join("sample"));
        command.args(["--headless", "--frames", "3"]);
        if let Some(binding) = binding {
            command.args(["--relift-set", binding]);
        }
        let out = command
            .env("RELIFT_AUDIO", "null")
            .env("RELIFT_AUDIO_WAV", &path)
            .env("RELIFT_INPUT_SCRIPT", script)
            .output()
            .expect("the program runs");
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let wav = std::fs::read(path).expect("the stream was captured");
        assert_eq!(
            (&wav[0..4], &wav[8..12], &wav[36..40]),
            (&b"RIFF"[..], &b"WAVE"[..], &b"data"[..])
        );
        assert!(wav.len() > 44, "the stream has samples");
        assert_eq!(
            u32::from_le_bytes(wav[40..44].try_into().unwrap()) as usize,
            wav.len() - 44
        );
        let (samples, trailing) = wav[44..].as_chunks::<2>();
        assert!(trailing.is_empty());
        samples
            .iter()
            .copied()
            .map(i16::from_le_bytes)
            .collect::<Vec<_>>()
    };
    let idle = capture("idle.wav", "", None);
    let pressed = capture("pressed.wav", "0+3:p1.button1", None);
    let default_key = capture("default-key.wav", "0+3:key.z", None);
    let binding = Some("bind.p1.button1=key:f");
    let old_key = capture("old-key.wav", "0+3:key.z", binding);
    let new_key = capture("new-key.wav", "0+3:key.f", binding);
    assert!(
        pressed == default_key && pressed == new_key,
        "both bindings reach the guest"
    );
    assert!(idle == old_key, "rebinding releases the old key");
    assert_eq!(idle.len(), pressed.len());
    assert!(idle.iter().all(|&s| s == 0));
    assert!(
        pressed.windows(2).any(|s| s[0] != s[1]),
        "the button enables an audible tone"
    );
    let _ = std::fs::remove_dir_all(root);
}

#[test]
fn a_call_into_the_system_rom_with_none_stops_naming_the_target() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, _) = build("e2e-vectrex-rom-call", &rom_call_cart(), None);
    let external = std::fs::read_to_string(host.join("external.txt")).expect("external.txt");
    assert!(external.contains("f1af"), "{external}");
    let report = root.display().to_string();
    let cache = root.join("cache").display().to_string();
    let out = tiny::relift_env(
        &root.join("sample"),
        &[
            "--cache-dir",
            &cache,
            "run",
            "--",
            "--headless",
            "--frames",
            "3",
            "--no-audio",
        ],
        &[("RELIFT_REPORT_DIR", &report)],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("system ROM needed"), "{stderr}");
    assert!(stderr.contains("0xf1af"), "{stderr}");
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_stand_in_system_rom_resets_into_the_cartridge() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let (root, host, stderr) = build("e2e-vectrex-rom", &bare_cart(), Some(&system_rom()));
    assert!(stderr.contains("0 not lifted"), "{stderr}");
    check_box(&root, &host);
    let _ = std::fs::remove_dir_all(&root);
    let (root, host, _) = build("e2e-vectrex-bare", &bare_cart(), None);
    let seg = root.join("segs.txt");
    let out = run(
        &host,
        &root,
        "2",
        &["--segments", &seg.display().to_string()],
    );
    assert!(out.status.success());
    assert!(
        frames(&seg).iter().all(|f| moving(f).is_empty()),
        "without the ROM's setup nothing is drawn"
    );
    let _ = std::fs::remove_dir_all(&root);
}
