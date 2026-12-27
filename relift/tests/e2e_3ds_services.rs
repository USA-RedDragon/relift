//! End to end for the Nintendo 3DS system services: a 3DSX built at test
//! time from hand-assembled ARM words (no SDK), with a RomFS made by the
//! formats crate, goes through `relift import` and `relift build` and runs
//! headless. Through `srv:` the program opens `fs:USER`, reads a file of its
//! RomFS (the RomFS archive's image, at the file's offset), writes the text
//! to a file on the SD card, reads that file back and prints it with
//! `svcOutputDebugString`; then it opens `hid:USER`, maps the HID shared
//! memory and polls the pad ring until Start is held, which the input script
//! presses, and prints "start", then polls the touch ring until the scripted
//! pen is down at the centre of the bottom screen and prints "touch". Before
//! the SD card it lists the RomFS root through `OpenDirectory` and prints the
//! entry count and the short names of the first two entries (the
//! subdirectory, then the file). The test checks the debug output, the host
//! file in the SD card directory, the exit status and that no stop report
//! was written. Skipped with a note when clang is not on `PATH`.

mod tiny;

use relift_3ds_formats::RomFs;
use relift_3ds_formats::romfs::Kind;
use relift_3ds_formats::synth::{X3dsxSpec, romfs_level3, x3dsx};

const TEXT: &[u8] = b"text from the romfs\n";
const DATA: u32 = 0x0010_1000;

/// A tiny ARM assembler: the instructions the program needs, with labels.
#[derive(Default)]
struct Asm {
    words: Vec<u32>,
    labels: Vec<(&'static str, usize)>,
    fixups: Vec<(usize, &'static str, u32)>,
}

impl Asm {
    fn emit(&mut self, w: u32) {
        self.words.push(w);
    }
    fn label(&mut self, name: &'static str) {
        self.labels.push((name, self.words.len()));
    }
    /// A branch with condition bits `cond` (0xE always), linking when `link`.
    fn branch(&mut self, cond: u32, link: bool, to: &'static str) {
        let at = self.words.len();
        self.fixups.push((
            at,
            to,
            cond << 28 | if link { 0x0B00_0000 } else { 0x0A00_0000 },
        ));
        self.words.push(0);
    }
    fn mov(&mut self, rd: u32, imm: u32) {
        assert!(imm < 256);
        self.emit(0xE3A0_0000 | rd << 12 | imm);
    }
    fn ldr(&mut self, rd: u32, rn: u32, off: u32) {
        assert!(off < 4096);
        self.emit(0xE590_0000 | rn << 16 | rd << 12 | off);
    }
    fn str(&mut self, rd: u32, rn: u32, off: u32) {
        assert!(off < 4096);
        self.emit(0xE580_0000 | rn << 16 | rd << 12 | off);
    }
    fn svc(&mut self, n: u32) {
        self.emit(0xEF00_0000 | n);
    }
    /// `r0 = handle; r1 = data + tpl; r2 = n; bl send`: copies a command into the command buffer and sends it.
    fn send(&mut self, handle_reg: u32, tpl: u32, n: u32) {
        if handle_reg != 0 {
            self.emit(0xE1A0_0000 | handle_reg);
        }
        self.ldr(1, 4, tpl);
        self.mov(2, n);
        self.branch(0xE, true, "send");
    }
    fn finish(mut self) -> Vec<u32> {
        for (at, to, base) in std::mem::take(&mut self.fixups) {
            let target = self
                .labels
                .iter()
                .find(|(n, _)| *n == to)
                .expect("a label")
                .1;
            let off = (target as i64 - (at as i64 + 2)) as u32 & 0x00FF_FFFF;
            self.words[at] = base | off;
        }
        self.words
    }
}

/// The data segment: bytes, with slots holding the guest addresses of what it holds.
#[derive(Default)]
struct Data {
    bytes: Vec<u8>,
}

impl Data {
    fn align(&mut self) {
        while !self.bytes.len().is_multiple_of(4) {
            self.bytes.push(0);
        }
    }
    fn put(&mut self, b: &[u8]) -> u32 {
        self.align();
        let at = DATA + self.bytes.len() as u32;
        self.bytes.extend_from_slice(b);
        at
    }
    fn words(&mut self, w: &[u32]) -> u32 {
        let b: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
        self.put(&b)
    }
    /// A word slot holding v; its offset from the data base.
    fn slot(&mut self, v: u32) -> u32 {
        self.words(&[v]) - DATA
    }
    fn space(&mut self, n: usize) -> u32 {
        self.put(&vec![0u8; n])
    }
}

fn sdesc(size: u32, index: u32) -> u32 {
    0x2 | index << 10 | size << 14
}

fn name_words(name: &str) -> [u32; 2] {
    let mut b = [0u8; 8];
    b[..name.len()].copy_from_slice(name.as_bytes());
    [
        u32::from_le_bytes(b[..4].try_into().expect("4 bytes")),
        u32::from_le_bytes(b[4..].try_into().expect("4 bytes")),
    ]
}

fn program() -> Vec<u8> {
    let romfs = romfs_level3(&[("hello.txt", TEXT.to_vec()), ("sub/x.bin", vec![1, 2, 3])]);
    let fs = RomFs::parse(&romfs).expect("the synthetic RomFS parses");
    let Some(Kind::File { offset, .. }) = fs.lookup("hello.txt").expect("the lookup reads") else {
        panic!("hello.txt is a file of the RomFS");
    };
    let at = fs.header().data_offset + offset as u32;
    let n = TEXT.len() as u32;
    let mut d = Data::default();
    let port = d.put(b"srv:\0");
    let empty = d.put(&[0, 0, 0, 0]);
    let zero12 = d.put(&[0; 12]);
    let path = d.put(b"/out.txt\0");
    let buf = d.space(0x40);
    let back = d.space(0x40);
    let started = d.put(b"start\n");
    let timeout = d.put(b"timeout\n");
    let touched = d.put(b"touch\n");
    let misplaced = d.put(b"misplaced\n");
    let newline = d.put(b"\n");
    let slash = d.put(b"/\0");
    let digit = d.space(4);
    let list = d.space(4 * 0x228);
    let fsn = name_words("fs:USER");
    let hidn = name_words("hid:USER");
    let get_fs = d.words(&[0x0005_0100, fsn[0], fsn[1], 7, 0]);
    let fs_init = d.words(&[0x0801_0002, 0x20, 0]);
    let romfs_open = d.words(&[
        0x0803_0204,
        0,
        3,
        1,
        1,
        2,
        12,
        1,
        0,
        sdesc(1, 2),
        empty,
        sdesc(12, 0),
        zero12,
    ]);
    let romfs_read = d.words(&[0x0802_00C2, at, 0, n, 0xC | n << 4, buf]);
    let open_sdmc = d.words(&[0x080C_00C2, 9, 1, 1, sdesc(1, 0), empty]);
    let open_out = d.words(&[0x0802_01C2, 0, 0, 0, 3, 9, 6, 0, sdesc(9, 0), path]);
    let open_in = d.words(&[0x0802_01C2, 0, 0, 0, 3, 9, 1, 0, sdesc(9, 0), path]);
    let write = d.words(&[0x0803_0102, 0, 0, n, 0, 0xA | n << 4, buf]);
    let read_back = d.words(&[0x0802_00C2, 0, 0, n, 0xC | n << 4, back]);
    let close = d.words(&[0x0808_0000]);
    let get_hid = d.words(&[0x0005_0100, hidn[0], hidn[1], 8, 0]);
    let hid_handles = d.words(&[0x000A_0000]);
    let open_romfs = d.words(&[0x080C_00C2, 3, 1, 1, sdesc(1, 0), empty]);
    let open_dir = d.words(&[0x080B_0102, 0, 0, 3, 2, sdesc(2, 0), slash]);
    let dir_read = d.words(&[0x0801_0042, 4, 0xC | (4 * 0x228) << 4, list]);
    let dir_close = d.words(&[0x0802_0000]);
    let s = |d: &mut Data, v: u32| d.slot(v);
    let (s_port, s_get_fs, s_fs_init, s_romfs_open, s_romfs_read) = (
        s(&mut d, port),
        s(&mut d, get_fs),
        s(&mut d, fs_init),
        s(&mut d, romfs_open),
        s(&mut d, romfs_read),
    );
    let (s_open_sdmc, s_open_out, s_open_in, s_write, s_read_back, s_close) = (
        s(&mut d, open_sdmc),
        s(&mut d, open_out),
        s(&mut d, open_in),
        s(&mut d, write),
        s(&mut d, read_back),
        s(&mut d, close),
    );
    let (s_get_hid, s_hid_handles, s_back, s_started, s_timeout) = (
        s(&mut d, get_hid),
        s(&mut d, hid_handles),
        s(&mut d, back),
        s(&mut d, started),
        s(&mut d, timeout),
    );
    let (s_open_romfs, s_open_dir, s_dir_read, s_dir_close) = (
        s(&mut d, open_romfs),
        s(&mut d, open_dir),
        s(&mut d, dir_read),
        s(&mut d, dir_close),
    );
    let (s_digit, s_first, s_second, s_newline) = (
        s(&mut d, digit),
        s(&mut d, list + 0x20C),
        s(&mut d, list + 0x228 + 0x20C),
        s(&mut d, newline),
    );
    let (s_touched, s_misplaced, s_centre) = (
        s(&mut d, touched),
        s(&mut d, misplaced),
        s(&mut d, 120 << 16 | 160),
    );
    let s_sleep = d.slot(16_000_000);
    let s_tries = d.slot(900);
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, s_port);
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, s_get_fs, 5);
    a.ldr(7, 5, 0x8C);
    a.send(7, s_fs_init, 3);
    a.send(7, s_romfs_open, 13);
    a.ldr(8, 5, 0x8C);
    a.send(8, s_romfs_read, 6);
    a.send(7, s_open_romfs, 6);
    a.ldr(0, 5, 0x88);
    a.ldr(1, 5, 0x8C);
    a.ldr(2, 4, s_open_dir);
    a.str(0, 2, 4);
    a.str(1, 2, 8);
    a.send(7, s_open_dir, 7);
    a.ldr(8, 5, 0x8C);
    a.send(8, s_dir_read, 4);
    a.ldr(0, 5, 0x88);
    a.emit(0xE280_0030);
    a.ldr(2, 4, s_digit);
    a.str(0, 2, 0);
    a.send(8, s_dir_close, 1);
    a.ldr(0, 4, s_digit);
    a.mov(1, 1);
    a.svc(0x3D);
    a.ldr(0, 4, s_first);
    a.mov(1, 3);
    a.svc(0x3D);
    a.ldr(0, 4, s_second);
    a.mov(1, 5);
    a.svc(0x3D);
    a.ldr(0, 4, s_newline);
    a.mov(1, 1);
    a.svc(0x3D);
    a.send(7, s_open_sdmc, 6);
    a.ldr(0, 5, 0x88);
    a.ldr(1, 5, 0x8C);
    a.ldr(2, 4, s_open_out);
    a.str(0, 2, 8);
    a.str(1, 2, 12);
    a.ldr(2, 4, s_open_in);
    a.str(0, 2, 8);
    a.str(1, 2, 12);
    a.send(7, s_open_out, 10);
    a.ldr(8, 5, 0x8C);
    a.send(8, s_write, 7);
    a.send(8, s_close, 1);
    a.send(7, s_open_in, 10);
    a.ldr(8, 5, 0x8C);
    a.send(8, s_read_back, 6);
    a.send(8, s_close, 1);
    a.ldr(0, 4, s_back);
    a.mov(1, n);
    a.svc(0x3D);
    a.send(6, s_get_hid, 5);
    a.ldr(7, 5, 0x8C);
    a.send(7, s_hid_handles, 1);
    a.ldr(0, 5, 0x8C);
    a.emit(0xE3A0_1201);
    a.mov(2, 1);
    a.emit(0xE3A0_3201);
    a.svc(0x1F);
    a.emit(0xE3A0_9201);
    a.mov(8, 0);
    a.ldr(10, 4, s_tries);
    a.label("poll");
    a.ldr(0, 9, 0x10);
    a.emit(0xE1A0_0200);
    a.emit(0xE080_0009);
    a.ldr(0, 0, 0x28);
    a.emit(0xE310_0008);
    a.branch(0x1, false, "seen");
    a.ldr(0, 4, s_sleep);
    a.mov(1, 0);
    a.svc(0x0A);
    a.emit(0xE288_8001);
    a.emit(0xE158_000A);
    a.branch(0xB, false, "poll");
    a.ldr(0, 4, s_timeout);
    a.mov(1, 8);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("seen");
    a.ldr(0, 4, s_started);
    a.mov(1, 6);
    a.svc(0x3D);
    a.mov(8, 0);
    a.label("tpoll");
    a.ldr(0, 9, 0xB8);
    a.emit(0xE1A0_0180);
    a.emit(0xE080_0009);
    a.ldr(1, 0, 0xCC);
    a.emit(0xE311_0001);
    a.branch(0x1, false, "pen");
    a.ldr(0, 4, s_sleep);
    a.mov(1, 0);
    a.svc(0x0A);
    a.emit(0xE288_8001);
    a.emit(0xE158_000A);
    a.branch(0xB, false, "tpoll");
    a.ldr(0, 4, s_timeout);
    a.mov(1, 8);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("pen");
    a.ldr(1, 0, 0xC8);
    a.ldr(2, 4, s_centre);
    a.emit(0xE151_0002);
    a.branch(0x0, false, "touched");
    a.ldr(0, 4, s_misplaced);
    a.mov(1, 10);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("touched");
    a.ldr(0, 4, s_touched);
    a.mov(1, 6);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(0x1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    let code = a.finish();
    assert!(code.len() * 4 <= 0x1000, "the code fits one page");
    d.align();
    let data = d
        .bytes
        .chunks(4)
        .map(|w| u32::from_le_bytes(w.try_into().expect("a word")))
        .collect();
    x3dsx(&X3dsxSpec {
        code,
        data,
        romfs: Some(romfs),
        ..Default::default()
    })
}

fn find(dir: &std::path::Path, name: &str) -> Option<std::path::PathBuf> {
    for e in std::fs::read_dir(dir).ok()?.flatten() {
        let p = e.path();
        if p.is_dir() {
            if let Some(f) = find(&p, name) {
                return Some(f);
            }
        } else if p.file_name().is_some_and(|n| n == name) {
            return Some(p);
        }
    }
    None
}

#[test]
fn a_synthetic_3dsx_lists_and_reads_its_romfs_writes_the_sd_card_and_sees_start_and_touch() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-services");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join("sample.3dsx");
    relift_cache::write_if_changed(&image, &program()).expect("the 3DSX is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let host = root.join("cache/projects/sample/build/host");
    let reports = root.join("reports");
    let save = root.join("save");
    std::fs::create_dir_all(&save).expect("the save dir is creatable");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", &reports)
        .env("RELIFT_SAVE", &save)
        .env(
            "RELIFT_INPUT_SCRIPT",
            "20+60:p1.start,40+60:touch.press,40+60:touch.x=0.5,40+60:touch.y=0.5",
        )
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stdout}{err}");
    let expected = format!("2SUBHELLO\n{}start\ntouch\n", String::from_utf8_lossy(TEXT));
    assert_eq!(stdout, expected, "{err}");
    let written = find(&save, "out.txt").expect("the SD card file is on the host");
    let place = written.strip_prefix(&save).expect("inside the save dir");
    let parts: Vec<_> = place.iter().map(|p| p.to_string_lossy()).collect();
    assert_eq!(parts.len(), 3, "{}", written.display());
    assert!(parts[0].starts_with("3ds-"), "{}", written.display());
    assert_eq!(parts[1], "sdmc", "{}", written.display());
    assert_eq!(std::fs::read(&written).expect("it reads"), TEXT);
    let left = std::fs::read_dir(&reports).map_or(0, Iterator::count);
    assert_eq!(left, 0, "{err}");
}
