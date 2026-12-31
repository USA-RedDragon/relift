//! End to end for the Commodore 64 guest: a synthetic KERNAL, BASIC and
//! character generator assembled here (none is a real ROM: the KERNAL sets
//! up the VIC-II and CIA1, takes the raster IRQ through the `$0314` vector
//! and starts BASIC or a cartridge, the BASIC waits for the keyboard buffer
//! and runs a `RUN` or a `SYS` by reading the program's number), imported
//! and built through the `relift` CLI with discovery alone and run
//! headless. The first program is a PRG with a `SYS` stub that draws a
//! known screen, started by the runtime's `RUN` injection; its captured
//! frame is compared pixel by pixel with the frame derived here. The
//! second is a type 0 cartridge that the KERNAL starts through its `CBM80`
//! signature. The third jumps through a computed pointer to RAM nothing
//! lifts and stops with the shared stop report. Skipped with a note when
//! clang is not on `PATH`.

mod tiny;

use std::collections::HashMap;
use std::path::{Path, PathBuf};

const SEI: u8 = 0x78;
const CLI: u8 = 0x58;
const CLD: u8 = 0xD8;
const CLC: u8 = 0x18;
const SEC: u8 = 0x38;
const TXS: u8 = 0x9A;
const TXA: u8 = 0x8A;
const TYA: u8 = 0x98;
const TAX: u8 = 0xAA;
const TAY: u8 = 0xA8;
const PHA: u8 = 0x48;
const PLA: u8 = 0x68;
const RTI: u8 = 0x40;
const INX: u8 = 0xE8;
const DEX: u8 = 0xCA;
const LDA_IMM: u8 = 0xA9;
const LDA_ZP: u8 = 0xA5;
const LDA_ABS: u8 = 0xAD;
const LDA_ABX: u8 = 0xBD;
const LDA_INY: u8 = 0xB1;
const LDX_IMM: u8 = 0xA2;
const LDY_IMM: u8 = 0xA0;
const STA_ZP: u8 = 0x85;
const STA_ABS: u8 = 0x8D;
const STA_ABX: u8 = 0x9D;
const CMP_IMM: u8 = 0xC9;
const CMP_ABX: u8 = 0xDD;
const CPX_IMM: u8 = 0xE0;
const SBC_IMM: u8 = 0xE9;
const ADC_ZP: u8 = 0x65;
const ASL_ZP: u8 = 0x06;
const ROL_ZP: u8 = 0x26;
const INC_ZP: u8 = 0xE6;
const BNE: u8 = 0xD0;
const BEQ: u8 = 0xF0;
const BPL: u8 = 0x10;
const BCC: u8 = 0x90;
const BCS: u8 = 0xB0;
const JMP_ABS: u8 = 0x4C;
const JMP_IND: u8 = 0x6C;

#[derive(Clone, Copy)]
enum Fix {
    Abs,
    Rel,
    Lo,
    Hi,
}

struct Asm {
    base: u16,
    bytes: Vec<u8>,
    labels: HashMap<&'static str, u16>,
    fixes: Vec<(usize, &'static str, Fix)>,
}

impl Asm {
    fn new(base: u16) -> Asm {
        Asm {
            base,
            bytes: Vec::new(),
            labels: HashMap::new(),
            fixes: Vec::new(),
        }
    }

    fn here(&self) -> u16 {
        self.base + self.bytes.len() as u16
    }

    fn label(&mut self, name: &'static str) {
        self.labels.insert(name, self.here());
    }

    fn org(&mut self, addr: u16) {
        assert!(
            addr >= self.here(),
            "org {addr:#x} is behind {:#x}",
            self.here()
        );
        self.bytes.resize(usize::from(addr - self.base), 0);
    }

    fn op(&mut self, bytes: &[u8]) {
        self.bytes.extend_from_slice(bytes);
    }

    fn jump(&mut self, op: u8, label: &'static str) {
        self.bytes.push(op);
        self.fixes.push((self.bytes.len(), label, Fix::Abs));
        self.bytes.extend_from_slice(&[0, 0]);
    }

    fn branch(&mut self, op: u8, label: &'static str) {
        self.bytes.push(op);
        self.fixes.push((self.bytes.len(), label, Fix::Rel));
        self.bytes.push(0);
    }

    fn imm_of(&mut self, op: u8, label: &'static str, part: Fix) {
        self.bytes.push(op);
        self.fixes.push((self.bytes.len(), label, part));
        self.bytes.push(0);
    }

    fn word_of(&mut self, label: &'static str) {
        self.fixes.push((self.bytes.len(), label, Fix::Abs));
        self.bytes.extend_from_slice(&[0, 0]);
    }

    fn image(mut self, len: usize) -> Vec<u8> {
        for (at, label, fix) in std::mem::take(&mut self.fixes) {
            let target = *self
                .labels
                .get(label)
                .unwrap_or_else(|| panic!("no label {label}"));
            let [lo, hi] = target.to_le_bytes();
            match fix {
                Fix::Abs => {
                    self.bytes[at] = lo;
                    self.bytes[at + 1] = hi;
                }
                Fix::Lo => self.bytes[at] = lo,
                Fix::Hi => self.bytes[at] = hi,
                Fix::Rel => {
                    let from = i32::from(self.base) + at as i32 + 1;
                    let off = i32::from(target) - from;
                    assert!(
                        (-128..128).contains(&off),
                        "branch to {label} is {off} away"
                    );
                    self.bytes[at] = off as u8;
                }
            }
        }
        assert!(
            self.bytes.len() <= len,
            "{} bytes of {len}",
            self.bytes.len()
        );
        self.bytes.resize(len, 0);
        self.bytes
    }
}

const BORDER: u8 = 14;
const BACKGROUND: u8 = 6;
const CBM80: [u8; 5] = [0xC3, 0xC2, 0xCD, 0x38, 0x30];

fn store(a: &mut Asm, value: u8, addr: u16) {
    let [lo, hi] = addr.to_le_bytes();
    a.op(&[LDA_IMM, value, STA_ABS, lo, hi]);
}

fn kernal() -> Vec<u8> {
    let mut a = Asm::new(0xE000);
    a.label("reset");
    a.op(&[SEI, LDX_IMM, 0xFF, TXS, CLD]);
    store(&mut a, BORDER, 0xD020);
    store(&mut a, BACKGROUND, 0xD021);
    store(&mut a, 0x15, 0xD018);
    store(&mut a, 0x1B, 0xD011);
    store(&mut a, 0xC8, 0xD016);
    a.op(&[LDX_IMM, 0]);
    a.label("clear");
    a.op(&[LDA_IMM, 0]);
    for page in [0x04, 0x05, 0x06, 0x07] {
        a.op(&[STA_ABX, 0x00, page]);
    }
    a.op(&[LDA_IMM, 1]);
    for page in [0xD8, 0xD9, 0xDA, 0xDB] {
        a.op(&[STA_ABX, 0x00, page]);
    }
    a.op(&[INX]);
    a.branch(BNE, "clear");
    store(&mut a, 0x7F, 0xDC0D);
    store(&mut a, 0x7F, 0xDD0D);
    store(&mut a, 0x25, 0xDC04);
    store(&mut a, 0x40, 0xDC05);
    store(&mut a, 0x11, 0xDC0E);
    a.op(&[LDA_ABS, 0x0D, 0xDC]);
    a.imm_of(LDA_IMM, "irq_user", Fix::Lo);
    a.op(&[STA_ABS, 0x14, 0x03]);
    a.imm_of(LDA_IMM, "irq_user", Fix::Hi);
    a.op(&[STA_ABS, 0x15, 0x03]);
    store(&mut a, 0xFA, 0xD012);
    store(&mut a, 0xFF, 0xD019);
    store(&mut a, 0x01, 0xD01A);
    a.op(&[CLI, LDX_IMM, 4]);
    a.label("check");
    a.op(&[LDA_ABX, 0x04, 0x80]);
    a.jump(CMP_ABX, "signature");
    a.branch(BNE, "no_cartridge");
    a.op(&[DEX]);
    a.branch(BPL, "check");
    a.op(&[JMP_IND, 0x00, 0x80]);
    a.label("no_cartridge");
    a.op(&[JMP_IND, 0x00, 0xA0]);
    a.label("signature");
    a.op(&CBM80);
    a.org(0xE100);
    a.label("irq_entry");
    a.op(&[PHA, TXA, PHA, TYA, PHA, JMP_IND, 0x14, 0x03]);
    a.org(0xE150);
    a.label("irq_user");
    a.op(&[LDA_IMM, 0xFF, STA_ABS, 0x19, 0xD0, INC_ZP, 0xA2]);
    a.op(&[PLA, TAY, PLA, TAX, PLA, RTI]);
    a.org(0xE200);
    a.label("nmi");
    a.op(&[RTI]);
    a.org(0xFFFA);
    a.word_of("nmi");
    a.word_of("reset");
    a.word_of("irq_entry");
    a.image(0x2000)
}

fn basic() -> Vec<u8> {
    let mut a = Asm::new(0xA000);
    a.word_of("cold");
    a.label("cold");
    store(&mut a, 0, 0x0800);
    a.op(&[LDA_IMM, 1, STA_ZP, 0x2B, LDA_IMM, 8, STA_ZP, 0x2C]);
    a.op(&[LDA_IMM, 3, STA_ZP, 0x2D, LDA_IMM, 8, STA_ZP, 0x2E]);
    a.label("wait");
    a.op(&[LDA_ZP, 0xC6, STA_ABS, 0x3F, 0xD0]);
    a.branch(BEQ, "wait");
    a.op(&[LDA_ABS, 0x77, 0x02, CMP_IMM, b'R']);
    a.branch(BEQ, "run");
    a.op(&[LDA_IMM, 0x7A, STA_ZP, 0xFB, LDA_IMM, 0x02, STA_ZP, 0xFC]);
    a.jump(JMP_ABS, "parse");
    a.label("run");
    a.op(&[LDA_IMM, 0x06, STA_ZP, 0xFB, LDA_IMM, 0x08, STA_ZP, 0xFC]);
    a.label("parse");
    a.op(&[LDA_IMM, 0, STA_ZP, 0xFD, STA_ZP, 0xFE]);
    a.label("digit");
    a.op(&[LDY_IMM, 0, LDA_INY, 0xFB, SEC, SBC_IMM, b'0', CMP_IMM, 10]);
    a.branch(BCS, "done");
    a.op(&[STA_ZP, 0x02, ASL_ZP, 0xFD, ROL_ZP, 0xFE]);
    a.op(&[LDA_ZP, 0xFD, STA_ZP, 0x03, LDA_ZP, 0xFE, STA_ZP, 0x04]);
    a.op(&[ASL_ZP, 0x03, ROL_ZP, 0x04, ASL_ZP, 0x03, ROL_ZP, 0x04]);
    a.op(&[CLC, LDA_ZP, 0xFD, ADC_ZP, 0x03, STA_ZP, 0xFD]);
    a.op(&[LDA_ZP, 0xFE, ADC_ZP, 0x04, STA_ZP, 0xFE]);
    a.op(&[CLC, LDA_ZP, 0xFD, ADC_ZP, 0x02, STA_ZP, 0xFD]);
    a.branch(BCC, "carry");
    a.op(&[INC_ZP, 0xFE]);
    a.label("carry");
    a.op(&[INC_ZP, 0xFB]);
    a.branch(BNE, "digit");
    a.op(&[INC_ZP, 0xFC]);
    a.jump(JMP_ABS, "digit");
    a.label("done");
    a.op(&[JMP_IND, 0xFD, 0x00]);
    a.image(0x2000)
}

fn chargen() -> Vec<u8> {
    let mut rom = vec![0u8; 0x1000];
    rom[8..16].fill(0xFF);
    rom
}

const STUB: [u8; 15] = [
    0x0B, 0x08, 0x0A, 0x00, 0x9E, b'2', b'0', b'6', b'4', 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
];

fn prg(code: &[u8]) -> Vec<u8> {
    let mut bytes = vec![0x01, 0x08];
    bytes.extend_from_slice(&STUB);
    bytes.extend_from_slice(code);
    bytes
}

fn spin(a: &mut Asm) {
    a.label("spin");
    a.op(&[STA_ABS, 0x3F, 0xD0]);
    a.jump(JMP_ABS, "spin");
}

/// Each of 1,024 calls discards its return word. The two counters
/// must expire and the PRG must draw without unbounded host recursion.
fn drawing_code() -> Vec<u8> {
    let mut a = Asm::new(0x0810);
    a.op(&[SEI, LDX_IMM, 0, LDY_IMM, 4]);
    a.label("again");
    a.jump(0x20, "discard");
    a.jump(JMP_ABS, "spin");
    a.label("discard");
    a.op(&[PLA, PLA, INX]);
    a.branch(BNE, "again");
    a.op(&[0x88]);
    a.branch(BNE, "again");
    a.op(&[CLI]);
    a.op(&[LDX_IMM, 0]);
    a.label("cell");
    a.op(&[LDA_IMM, 1, STA_ABX, 0xD2, 0x04, STA_ABX, 0xFA, 0x04]);
    a.op(&[LDA_IMM, 5, STA_ABX, 0xD2, 0xD8, STA_ABX, 0xFA, 0xD8]);
    a.op(&[INX, CPX_IMM, 3]);
    a.branch(BNE, "cell");
    spin(&mut a);
    a.image(0x40)
}

fn stray_code() -> Vec<u8> {
    let mut a = Asm::new(0x0810);
    a.op(&[
        LDA_ABS, 0x12, 0xD0, STA_ZP, 0xFB, LDA_IMM, 0xC0, STA_ZP, 0xFC,
    ]);
    a.op(&[JMP_IND, 0xFB, 0x00]);
    a.image(0x20)
}

fn cartridge_rom() -> Vec<u8> {
    let mut a = Asm::new(0x8000);
    a.word_of("start");
    a.word_of("start");
    a.op(&CBM80);
    a.label("start");
    store(&mut a, 2, 0xD020);
    store(&mut a, 0, 0xD021);
    store(&mut a, 1, 0x05F4);
    store(&mut a, 7, 0xD9F4);
    spin(&mut a);
    a.image(0x2000)
}

fn crt(rom: &[u8]) -> Vec<u8> {
    crt_at(rom, 0x8000, false, true)
}

fn crt_at(rom: &[u8], load: u16, exrom: bool, game: bool) -> Vec<u8> {
    let mut bytes = b"C64 CARTRIDGE   ".to_vec();
    bytes.extend_from_slice(&0x40u32.to_be_bytes());
    bytes.extend_from_slice(&[1, 0, 0, 0, u8::from(exrom), u8::from(game), 0, 0]);
    bytes.resize(0x20, 0);
    bytes.extend_from_slice(b"synthetic");
    bytes.resize(0x40, 0);
    bytes.extend_from_slice(b"CHIP");
    bytes.extend_from_slice(&(0x10 + rom.len() as u32).to_be_bytes());
    bytes.extend_from_slice(&[0; 4]);
    bytes.extend_from_slice(&load.to_be_bytes());
    bytes.extend_from_slice(&(rom.len() as u16).to_be_bytes());
    bytes.extend_from_slice(rom);
    bytes
}

struct Built {
    root: PathBuf,
    host: PathBuf,
    stderr: String,
    bindings: Vec<String>,
}

fn build(name: &str, file: &str, image: &[u8], bind: bool) -> Built {
    let (b, status) = build_with(name, file, image, bind, &[]);
    assert!(status.success(), "{}", b.stderr);
    b
}

fn build_with(
    name: &str,
    file: &str,
    image: &[u8],
    bind: bool,
    absent: &[&str],
) -> (Built, std::process::ExitStatus) {
    let root = tiny::scratch(name);
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let roms = root.join("roms");
    std::fs::create_dir_all(&roms).expect("the rom dir is creatable");
    let mut keys = String::new();
    let mut bindings = Vec::new();
    for (key, rom) in [
        ("kernal", kernal()),
        ("basic", basic()),
        ("chargen", chargen()),
    ] {
        if absent.contains(&key) {
            continue;
        }
        let path = roms.join(format!("{key}.rom"));
        relift_cache::write_if_changed(&path, &rom).expect("the rom is writable");
        if bind {
            bindings.extend([
                "--system-file".into(),
                key.into(),
                path.display().to_string(),
            ]);
        } else {
            keys.push_str(&format!("{key} = {:?}\n", path.display().to_string()));
        }
    }
    let input = root.join(file);
    relift_cache::write_if_changed(&input, image).expect("the image is writable");
    let cache = root.join("cache").display().to_string();
    let input = input.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &input]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let manifest = project.join("relift.toml");
    let mut toml = std::fs::read_to_string(&manifest).expect("relift.toml");
    assert!(toml.contains("guest = \"c64\""), "{toml}");
    toml.push_str(&keys);
    toml.push_str("\n[package]\nappimage = \"never\"\n");
    relift_cache::write_if_changed(&manifest, toml.as_bytes()).expect("relift.toml is writable");
    if absent.contains(&"kernal") {
        let dir = root.join("cache/projects/sample/import");
        relift_cache::write_if_changed(&dir.join("kernal.bin"), &kernal()).unwrap();
    }
    let mut args = vec!["--cache-dir", &cache, "-j", "3"];
    args.extend(bindings.iter().map(String::as_str));
    args.push("build");
    let out = tiny::relift(&project, &args);
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    let host = root.join("cache/projects/sample/build/host");
    (
        Built {
            root,
            host,
            stderr,
            bindings,
        },
        out.status,
    )
}

fn run(b: &Built, frames: &str, dump: Option<&Path>) -> std::process::Output {
    let cache = b.root.join("cache");
    let project = b.root.join("sample");
    let mut args = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "3"];
    args.extend(b.bindings.iter().map(String::as_str));
    args.extend(["run", "--", "--headless", "--frames", frames, "--no-audio"]);
    if let Some(path) = dump {
        args.extend(["--dump", path.to_str().unwrap()]);
    }
    tiny::relift_env(
        &project,
        &args,
        &[("RELIFT_REPORT_DIR", b.root.to_str().unwrap())],
    )
}

fn read(host: &Path, f: &str) -> String {
    std::fs::read_to_string(host.join(f)).unwrap_or_else(|e| panic!("{f}: {e}"))
}

fn no_clang() -> bool {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return true;
    }
    false
}

const WIDTH: usize = 384;
const HEIGHT: usize = 272;
const WINDOW_W: usize = 320;
const WINDOW_H: usize = 200;

struct Frame {
    width: usize,
    height: usize,
    pixels: Vec<u8>,
}

fn frame(path: &Path) -> Frame {
    let bytes = std::fs::read(path).expect("the frame dump");
    let width = u32::from_le_bytes(bytes[0..4].try_into().unwrap()) as usize;
    let height = u32::from_le_bytes(bytes[4..8].try_into().unwrap()) as usize;
    assert_eq!(bytes.len(), 8 + width * height, "dump size");
    Frame {
        width,
        height,
        pixels: bytes[8..].to_vec(),
    }
}

fn expected(
    border: u8,
    background: u8,
    origin: (usize, usize),
    cells: &[(usize, usize, u8)],
) -> Vec<u8> {
    let mut pixels = vec![border; WIDTH * HEIGHT];
    for y in 0..WINDOW_H {
        for x in 0..WINDOW_W {
            pixels[(origin.1 + y) * WIDTH + origin.0 + x] = background;
        }
    }
    for &(col, row, color) in cells {
        for y in 0..8 {
            for x in 0..8 {
                pixels[(origin.1 + row * 8 + y) * WIDTH + origin.0 + col * 8 + x] = color;
            }
        }
    }
    pixels
}

fn window_origin(f: &Frame, border: u8) -> (usize, usize) {
    let inside = |i: usize| f.pixels[i] != border;
    let xs: Vec<usize> = (0..f.pixels.len())
        .filter(|&i| inside(i))
        .map(|i| i % f.width)
        .collect();
    let ys: Vec<usize> = (0..f.pixels.len())
        .filter(|&i| inside(i))
        .map(|i| i / f.width)
        .collect();
    let (x0, x1) = (*xs.iter().min().unwrap(), *xs.iter().max().unwrap());
    let (y0, y1) = (*ys.iter().min().unwrap(), *ys.iter().max().unwrap());
    assert_eq!(
        (x1 - x0 + 1, y1 - y0 + 1),
        (WINDOW_W, WINDOW_H),
        "the display window"
    );
    (x0, y0)
}

#[test]
fn a_prg_with_cli_firmware_bindings_draws_its_screen() {
    if no_clang() {
        return;
    }
    let b = build("e2e-c64-prg", "draw.prg", &prg(&drawing_code()), true);
    assert!(b.stderr.contains("0 not lifted"), "{}", b.stderr);
    let unresolved = read(&b.host, "unresolved.txt");
    assert!(unresolved.contains("02:a080"), "{unresolved}");
    assert!(
        unresolved
            .lines()
            .all(|l| l.starts_with("02:") || l.starts_with("03:")),
        "nothing unresolved in the program's own RAM code: {unresolved}"
    );
    assert!(read(&b.host, "unlifted.txt").is_empty());
    let dump = b.root.join("frame.bin");
    let out = run(&b, "90", Some(&dump));
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(stdout.starts_with("frames 90 hash "), "{stdout}");
    let f = frame(&dump);
    assert_eq!((f.width, f.height), (WIDTH, HEIGHT));
    let origin = window_origin(&f, BORDER);
    let cells: Vec<(usize, usize, u8)> = (10..13)
        .flat_map(|col| [(col, 5, 5u8), (col, 6, 5u8)])
        .collect();
    assert_eq!(f.pixels, expected(BORDER, BACKGROUND, origin, &cells));
    let count = |c: u8| f.pixels.iter().filter(|&&p| p == c).count();
    assert_eq!(count(5), 6 * 64);
    assert_eq!(count(BACKGROUND), WINDOW_W * WINDOW_H - 6 * 64);
    assert_eq!(count(BORDER), WIDTH * HEIGHT - WINDOW_W * WINDOW_H);
    let _ = std::fs::remove_dir_all(&b.root);
}

#[test]
fn a_type_0_cartridge_is_started_by_the_kernal_through_its_signature() {
    if no_clang() {
        return;
    }
    let (b, status) = build_with(
        "e2e-c64-crt",
        "start.crt",
        &crt(&cartridge_rom()),
        false,
        &["basic"],
    );
    assert!(status.success(), "{}", b.stderr);
    assert!(b.stderr.contains("0 not lifted"), "{}", b.stderr);
    let dump = b.root.join("frame.bin");
    let out = run(&b, "40", Some(&dump));
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(
        out.status.success(),
        "{stdout}\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let f = frame(&dump);
    let origin = window_origin(&f, 2);
    assert_eq!(f.pixels, expected(2, 0, origin, &[(20, 12, 7)]));
    let count = |c: u8| f.pixels.iter().filter(|&&p| p == c).count();
    assert_eq!(count(7), 64);
    assert_eq!(count(0), WINDOW_W * WINDOW_H - 64);
    let _ = std::fs::remove_dir_all(&b.root);
}

#[test]
fn a_computed_jump_to_code_nothing_lifted_stops_with_the_report() {
    if no_clang() {
        return;
    }
    let b = build("e2e-c64-stray", "stray.prg", &prg(&stray_code()), false);
    let unresolved = read(&b.host, "unresolved.txt");
    assert!(unresolved.contains("00:0819"), "{unresolved}");
    let out = run(&b, "90", None);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "{stderr}");
    assert!(stderr.contains("0xc0"), "{stderr}");
    let _ = std::fs::remove_dir_all(&b.root);
}

#[test]
fn a_non_ultimax_cartridge_needs_a_kernal() {
    let (b, status) = build_with(
        "e2e-c64-no-kernal",
        "start.crt",
        &crt(&cartridge_rom()),
        false,
        &["kernal"],
    );
    assert!(!status.success());
    assert!(
        b.stderr.contains("game.kernal") && b.stderr.contains("Ultimax"),
        "{}",
        b.stderr
    );
    std::fs::remove_dir_all(&b.root).unwrap();
}

#[test]
fn starting_a_program_needs_basic() {
    let (b, status) = build_with(
        "e2e-c64-no-basic",
        "draw.prg",
        &prg(&drawing_code()),
        false,
        &["basic"],
    );
    assert!(!status.success());
    assert!(
        b.stderr.contains("game.basic") && b.stderr.contains("program"),
        "{}",
        b.stderr
    );
    std::fs::remove_dir_all(&b.root).unwrap();
}

#[test]
fn an_ultimax_cartridge_needs_no_firmware() {
    if no_clang() {
        return;
    }
    let mut rom = vec![0; 0x2000];
    rom[..3].copy_from_slice(&[JMP_ABS, 0, 0xE0]);
    rom[0x1FFA..].copy_from_slice(&[0, 0xE0, 0, 0xE0, 0, 0xE0]);
    let (b, status) = build_with(
        "e2e-c64-ultimax",
        "start.crt",
        &crt_at(&rom, 0xE000, true, false),
        false,
        &["kernal", "basic", "chargen"],
    );
    assert!(status.success(), "{}", b.stderr);
    assert!(
        b.root
            .join("cache/projects/sample/import/kernal.bin")
            .is_file()
    );
    for key in ["kernal", "basic", "chargen"] {
        assert!(!b.host.join(format!("c/{key}.bin")).exists());
    }
    let out = run(&b, "2", None);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).starts_with("frames 2 hash "));
    std::fs::remove_dir_all(&b.root).unwrap();
}
