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

fn check_reply_word(a: &mut Asm, d: &mut Data, offset: u32, wanted: u32) {
    a.ldr(0, 5, 0x80 + offset);
    a.ldr(1, 4, d.slot(wanted));
    a.emit(0xE150_0001);
    a.branch(1, false, "fail");
}

fn boss_prop(a: &mut Asm, d: &mut Data, session: u32, id: u32, value: u32, put: bool) {
    let buffer = d.words(&[if put { value } else { 0xF1E2_D3C4 }, 0xABCD_EF01]);
    let desc = if put { 0x4A } else { 0x4C };
    let op = if put { 0x0014 } else { 0x0016 };
    let cmd = d.words(&[(op << 16) | 0x82, id, 4, desc, buffer]);
    a.send(session, d.slot(cmd), 5);
    check_reply_word(a, d, 0, (op << 16) | if put { 0x42 } else { 0x82 });
    check_reply_word(a, d, 4, 0);
    if !put {
        check_reply_word(a, d, 8, 4);
    }
    let offset = if put { 8 } else { 12 };
    check_reply_word(a, d, offset, desc);
    check_reply_word(a, d, offset + 4, buffer);
    a.ldr(0, 4, buffer - DATA);
    a.ldr(1, 4, d.slot(value));
    a.emit(0xE150_0001);
    a.branch(1, false, "fail");
    a.ldr(0, 4, buffer - DATA + 4);
    a.ldr(1, 4, d.slot(0xABCD_EF01));
    a.emit(0xE150_0001);
    a.branch(1, false, "fail");
}

fn apt_startup_argument_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("APT:U");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"APT READY\n");
    let done = d.put(b"APT ARGS OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    a.emit(0xE24D_8010);
    a.mov(9, 0xA5);
    a.str(9, 8, 0);
    a.str(9, 8, 4);
    a.str(9, 8, 8);
    let desc = d.words(&[0x0002_0002]);
    a.ldr(10, 4, d.slot(desc));
    a.ldr(10, 10, 0);
    a.str(10, 5, 0x180);
    a.str(8, 5, 0x184);
    let query = d.words(&[0x0051_0080, 8, 0]);
    a.send(7, d.slot(query), 3);
    check_reply_word(&mut a, &mut d, 0, 0x0051_0082);
    check_reply_word(&mut a, &mut d, 4, 0);
    check_reply_word(&mut a, &mut d, 8, 0);
    check_reply_word(&mut a, &mut d, 12, 0x0002_0002);
    a.ldr(0, 5, 0x90);
    a.emit(0xE150_0008);
    a.branch(1, false, "fail");
    for (offset, expected) in [(0, 0), (4, 0), (8, 0xA5)] {
        a.ldr(0, 8, offset);
        a.emit(0xE350_0000 | expected);
        a.branch(1, false, "fail");
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_reads_absent_apt_startup_argument() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-apt-startup-argument");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &apt_startup_argument_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted APT startup-argument probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("APT READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("APT ARGS OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn boss_property_probe(rejected: Option<(u32, u32, u32)>) -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("boss:U");
    let open = d.words(&[0x0005_0100, name[0], name[1], 6, 0]);
    let init = d.words(&[0x0001_0082, 0, 0, 0x20, 0]);
    let ready = d.put(b"BOSS READY\n");
    let values = d.put(b"BOSS VALUES OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    for reg in [7, 8] {
        a.send(6, d.slot(open), 5);
        check_reply_word(&mut a, &mut d, 4, 0);
        a.ldr(reg, 5, 0x8C);
        a.send(reg, d.slot(init), 5);
        check_reply_word(&mut a, &mut d, 0, 0x0001_0040);
        check_reply_word(&mut a, &mut d, 4, 0);
    }
    a.emit(0xE157_0008);
    a.branch(0, false, "fail");
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 11);
    a.svc(0x3D);
    for (session, id, value, put) in [
        (7, 3, 60, true),
        (7, 4, 0x1234_5678, true),
        (8, 3, 120, true),
        (7, 3, 60, false),
        (7, 4, 0x1234_5678, false),
        (8, 3, 120, false),
    ] {
        boss_prop(&mut a, &mut d, session, id, value, put);
    }
    a.ldr(0, 4, d.slot(values));
    a.mov(1, 15);
    a.svc(0x3D);
    if let Some((op, id, size)) = rejected {
        let buffer = d.space(8);
        let perm = if op == 0x0014 { 0xA } else { 0xC };
        let cmd = d.words(&[(op << 16) | 0x82, id, size, size << 4 | perm, buffer]);
        a.send(8, d.slot(cmd), 5);
    }
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

fn check_boss_property_probe(label: &str, rejected: Option<(u32, u32, u32)>, reason: &str) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch(label);
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &boss_property_probe(rejected))
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted BOSS probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("BOSS READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("BOSS VALUES OK"), "{stdout}\n{stderr}");
    if let Some((op, _, _)) = rejected {
        let command = if op == 0x0014 {
            "SendProperty"
        } else {
            "ReceiveProperty"
        };
        let stop =
            format!("service boss:U: command 0x{op:04x} ({command}): {reason} is not implemented");
        assert_eq!(out.status.code(), Some(70), "{stdout}\n{stderr}");
        assert!(stderr.contains(&stop), "{stdout}\n{stderr}");
    } else {
        assert!(out.status.success(), "{stdout}\n{stderr}");
    }
}

#[test]
fn lifted_boss_properties_round_trip_between_independent_sessions() {
    check_boss_property_probe("3ds-boss-property-roundtrip", None, "");
}

#[test]
fn lifted_boss_properties_stop_for_an_unsupported_id() {
    check_boss_property_probe(
        "3ds-boss-property-id",
        Some((0x0014, 2, 4)),
        "unsupported BOSS property ID",
    );
}

#[test]
fn lifted_boss_properties_stop_for_an_unsupported_size() {
    check_boss_property_probe(
        "3ds-boss-property-size",
        Some((0x0014, 3, 8)),
        "expected one matching four-byte BOSS property buffer",
    );
}

#[test]
fn lifted_boss_properties_stop_when_not_written_in_that_session() {
    check_boss_property_probe(
        "3ds-boss-property-unwritten",
        Some((0x0016, 4, 4)),
        "BOSS property has not been written in this session",
    );
}

fn y2r_weight_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("y2r:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"Y2R READY\n");
    let done = d.put(b"Y2R WEIGHTS OK\n");
    let get = d.words(&[0x0025_0000]);
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    for base in [0x0001_0000, 0x0011_0010] {
        let weights: [u32; 8] = std::array::from_fn(|i| base + (i as u32) * 0x0002_0002);
        let mut set = vec![0x0024_0200];
        set.extend(weights);
        let set = d.words(&set);
        a.send(7, d.slot(set), 9);
        check_reply_word(&mut a, &mut d, 0, 0x0024_0040);
        check_reply_word(&mut a, &mut d, 4, 0);
        let sentinel = d.slot(0xBBAB_CDDC);
        a.ldr(0, 4, sentinel);
        a.str(0, 5, 0xA8);
        a.send(7, d.slot(get), 1);
        check_reply_word(&mut a, &mut d, 0, 0x0025_0240);
        check_reply_word(&mut a, &mut d, 4, 0);
        for (i, weight) in weights.into_iter().enumerate() {
            check_reply_word(&mut a, &mut d, 8 + (i as u32) * 4, weight);
        }
        check_reply_word(&mut a, &mut d, 40, 0xBBAB_CDDC);
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 15);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_round_trips_y2r_dithering_weights() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-y2r-weight-roundtrip");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &y2r_weight_probe()).expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted Y2R probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("Y2R READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("Y2R WEIGHTS OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn y2r_package_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("y2r:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"Y2R READY\n");
    let done = d.put(b"Y2R PACKAGE OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    let set = d.words(&[
        0x0029_01C0,
        0x0103_0201,
        0x0008_0010,
        0x00AB_0002,
        0,
        0,
        0,
        0,
    ]);
    a.send(7, d.slot(set), 8);
    check_reply_word(&mut a, &mut d, 0, 0x0029_0040);
    check_reply_word(&mut a, &mut d, 4, 0);
    for (op, value) in [
        (2, 1),
        (4, 2),
        (6, 3),
        (8, 1),
        (0x1B, 16),
        (0x1D, 8),
        (0x23, 0xAB),
    ] {
        let get = d.words(&[op << 16]);
        a.send(7, d.slot(get), 1);
        check_reply_word(&mut a, &mut d, 0, (op << 16) | 0x80);
        check_reply_word(&mut a, &mut d, 4, 0);
        check_reply_word(&mut a, &mut d, 8, value);
    }
    let coefficients = d.words(&[0x001F_0000]);
    a.send(7, d.slot(coefficients), 1);
    check_reply_word(&mut a, &mut d, 0, 0x001F_0140);
    check_reply_word(&mut a, &mut d, 4, 0);
    for (i, value) in [0x0198_012A, 0x0064_00D0, 0xE422_0204, 0xDD65_10F2]
        .into_iter()
        .enumerate()
    {
        check_reply_word(&mut a, &mut d, 8 + (i as u32) * 4, value);
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 15);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_sets_y2r_package_registers() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-y2r-package");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &y2r_package_probe()).expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted Y2R probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("Y2R READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("Y2R PACKAGE OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn y2r_completion_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("y2r:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"Y2R READY\n");
    let done = d.put(b"Y2R STATUS OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    let src = d.words(&[0x0102_0304; 4]);
    let dst = d.words(&[0xF1E2_D3C4; 9]);
    let begin = d.words(&[0x0026_0000]);
    let clear_coeffs = d.words(&[0x001E_0100, 0, 0, 0, 0]);
    for input in [4, 0] {
        let set = d.words(&[0x0029_01C0, input, 0x0001_0008, 0x00AB_0000, 0, 0, 0, 0]);
        a.send(7, d.slot(set), 8);
        check_reply_word(&mut a, &mut d, 4, 0);
        a.send(7, d.slot(clear_coeffs), 5);
        check_reply_word(&mut a, &mut d, 4, 0);
        let planes: &[(u32, u32, u32)] = if input == 4 {
            &[(0x13, src, 16), (0x18, dst, 32)]
        } else {
            &[
                (0x10, src, 8),
                (0x11, src + 8, 4),
                (0x12, src + 12, 4),
                (0x18, dst, 32),
            ]
        };
        let guard = d.slot(0xF1E2_D3C4);
        for off in (0..32).step_by(4) {
            a.ldr(0, 4, guard);
            a.str(0, 4, dst - DATA + off);
        }
        for &(id, addr, size) in planes {
            let dma = d.words(&[((id << 16) | 0x102), addr, size, size, 0, 0, 0xFFFF_8001]);
            a.send(7, d.slot(dma), 7);
            check_reply_word(&mut a, &mut d, 4, 0);
        }
        a.send(7, d.slot(begin), 1);
        check_reply_word(&mut a, &mut d, 0, 0x0026_0040);
        check_reply_word(&mut a, &mut d, 4, 0);
        let pixel = d.slot(0xAB);
        for off in (0..=32).step_by(4) {
            a.ldr(0, 4, dst - DATA + off);
            a.ldr(1, 4, if off == 32 { guard } else { pixel });
            a.emit(0xE150_0001);
            a.branch(1, false, "fail");
        }
        let status: &[u32] = if input == 4 {
            &[0x14, 0x19]
        } else {
            &[0x15, 0x16, 0x17, 0x19]
        };
        for &id in status {
            let get = d.words(&[id << 16]);
            a.send(7, d.slot(get), 1);
            check_reply_word(&mut a, &mut d, 0, (id << 16) | 0x80);
            check_reply_word(&mut a, &mut d, 4, 0);
            check_reply_word(&mut a, &mut d, 8, 1);
        }
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 14);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_reports_completed_y2r_transfers() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-y2r-completion");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &y2r_completion_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted Y2R probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("Y2R READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("Y2R STATUS OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn camera_idle_status_probe() -> Vec<u8> {
    let mut d = Data::default();
    let port = d.put(b"srv:\0");
    let name = name_words("cam:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let init = d.words(&[0x0039_0000]);
    let done = d.words(&[0x003A_0000]);
    let ready = d.put(b"CAM READY\n");
    let verified = d.put(b"CAM STATUS OK\n");
    let (port, open, init, done, ready, verified) = (
        d.slot(port),
        d.slot(open),
        d.slot(init),
        d.slot(done),
        d.slot(ready),
        d.slot(verified),
    );
    let mut queries = Vec::new();
    for (mask, wanted) in [(1, 0), (2, 0), (3, 0), (0, 1)] {
        let cmd = d.words(&[0x0003_0040, mask]);
        queries.push((d.slot(cmd), d.slot(wanted)));
    }
    let reply = d.slot(0x0003_0080);
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, port);
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, open, 5);
    a.ldr(6, 5, 0x8C);
    a.send(6, init, 1);
    a.ldr(0, 5, 0x84);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    a.ldr(0, 4, ready);
    a.mov(1, 10);
    a.svc(0x3D);
    for (cmd, wanted) in queries {
        a.send(6, cmd, 2);
        a.ldr(0, 5, 0x80);
        a.ldr(1, 4, reply);
        a.emit(0xE150_0001);
        a.branch(1, false, "fail");
        a.ldr(0, 5, 0x84);
        a.emit(0xE350_0000);
        a.branch(1, false, "fail");
        a.ldr(0, 5, 0x88);
        a.ldr(1, 4, wanted);
        a.emit(0xE150_0001);
        a.branch(1, false, "fail");
    }
    a.send(6, done, 1);
    a.ldr(0, 5, 0x84);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    a.ldr(0, 4, verified);
    a.mov(1, 14);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_reads_idle_camera_port_status() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-camera-idle-status");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &camera_idle_status_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted camera probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("CAM READY"), "{stdout}\n{stderr}");
    assert!(
        out.status.success() && stdout.contains("CAM STATUS OK"),
        "{stdout}\n{stderr}"
    );
}

fn camera_auto_controls_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("cam:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"CAM READY\n");
    let done = d.put(b"CAM AUTO OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    let initialize = d.words(&[0x0039_0000]);
    a.send(7, d.slot(initialize), 1);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    for (id, camera, flag) in [(0x19, 1, 1), (0x19, 2, 0), (0x1B, 1, 0), (0x1B, 2, 1)] {
        let set = d.words(&[(id << 16) | 0x80, camera, flag]);
        a.send(7, d.slot(set), 3);
        check_reply_word(&mut a, &mut d, 0, (id << 16) | 0x40);
        check_reply_word(&mut a, &mut d, 4, 0);
    }
    for (id, camera, flag) in [(0x1A, 1, 1), (0x1A, 2, 0), (0x1C, 1, 0), (0x1C, 2, 1)] {
        let get = d.words(&[(id << 16) | 0x40, camera]);
        a.send(7, d.slot(get), 2);
        check_reply_word(&mut a, &mut d, 0, (id << 16) | 0x80);
        check_reply_word(&mut a, &mut d, 4, 0);
        check_reply_word(&mut a, &mut d, 8, flag);
    }
    let finalize = d.words(&[0x003A_0000]);
    a.send(7, d.slot(finalize), 1);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_round_trips_camera_auto_controls_without_capture() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-cam-auto-controls");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &camera_auto_controls_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted camera auto-control probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("CAM READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("CAM AUTO OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn camera_scalar_setup_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("cam:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"CAM READY\n");
    let done = d.put(b"CAM CONF OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    let initialize = d.words(&[0x0039_0000]);
    a.send(7, d.slot(initialize), 1);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    for (id, camera, value) in [
        (0x20, 1, 8),
        (0x28, 2, 1),
        (0x16, 4, 3),
        (0x21, 1, 3),
        (0x23, 2, 6),
        (0x24, 4, 2),
        (0x20, 2, 12),
        (0x28, 2, 0),
    ] {
        let set = d.words(&[(id << 16) | 0x80, camera, value]);
        a.send(7, d.slot(set), 3);
        check_reply_word(&mut a, &mut d, 0, (id << 16) | 0x40);
        check_reply_word(&mut a, &mut d, 4, 0);
    }
    let finalize = d.words(&[0x003A_0000]);
    a.send(7, d.slot(finalize), 1);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_configures_camera_scalars_without_capture() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-cam-scalar-setup");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &camera_scalar_setup_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted camera scalar setup probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("CAM READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("CAM CONF OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn apt_capture_policy_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("APT:U");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"APT READY\n");
    let done = d.put(b"APT POST OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    let initialize = d.words(&[0x0002_0080, 0x300, 0]);
    a.send(7, d.slot(initialize), 3);
    check_reply_word(&mut a, &mut d, 4, 0);
    let enable = d.words(&[0x0003_0040, 0]);
    a.send(7, d.slot(enable), 2);
    check_reply_word(&mut a, &mut d, 4, 0);
    let get = d.words(&[0x0056_0000]);
    for permission in [3, 1, 2] {
        let set = d.words(&[0x0055_0040, permission]);
        a.send(7, d.slot(set), 2);
        check_reply_word(&mut a, &mut d, 0, 0x0055_0040);
        check_reply_word(&mut a, &mut d, 4, 0);
        a.send(7, d.slot(get), 1);
        check_reply_word(&mut a, &mut d, 0, 0x0056_0080);
        check_reply_word(&mut a, &mut d, 4, 0);
        check_reply_word(&mut a, &mut d, 8, permission);
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_round_trips_apt_capture_post_policy() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-apt-capture-post-policy");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &apt_capture_policy_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted APT capture-post policy probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("APT READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("APT POST OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn apt_registry_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("APT:U");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let ready = d.put(b"APT READY\n");
    let done = d.put(b"APT REG  OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 10);
    a.svc(0x3D);
    let absent = d.words(&[0x0006_0040, 0x300]);
    a.send(7, d.slot(absent), 2);
    check_reply_word(&mut a, &mut d, 0, 0x0006_0040);
    check_reply_word(&mut a, &mut d, 4, 0xC880_CFFA);
    let initialize = d.words(&[0x0002_0080, 0x300, 0x20]);
    a.send(7, d.slot(initialize), 3);
    check_reply_word(&mut a, &mut d, 4, 0);
    let enable = d.words(&[0x0003_0040, 0]);
    a.send(7, d.slot(enable), 2);
    check_reply_word(&mut a, &mut d, 4, 0);
    let get_attr = d.words(&[0x000A_0040, 0x300]);
    a.send(7, d.slot(get_attr), 2);
    check_reply_word(&mut a, &mut d, 0, 0x000A_0080);
    check_reply_word(&mut a, &mut d, 4, 0);
    check_reply_word(&mut a, &mut d, 8, 0x20);
    let finalize = d.words(&[0x0004_0040, 0x300]);
    a.send(7, d.slot(finalize), 2);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.send(7, d.slot(absent), 2);
    check_reply_word(&mut a, &mut d, 0, 0x0006_0040);
    check_reply_word(&mut a, &mut d, 4, 0xC880_CFFA);
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_queries_foreground_applet_registration() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-apt-registry");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &apt_registry_probe()).expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted APT registry probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("APT READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("APT REG  OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn fs_archive_query_probe() -> Vec<u8> {
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("fs:USER");
    let open = d.words(&[0x0005_0100, name[0], name[1], 7, 0]);
    let ready = d.put(b"FS READY\n");
    let done = d.put(b"FS ARCH  OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    let init = d.words(&[0x0801_0002, 0x20, 0]);
    a.send(7, d.slot(init), 3);
    check_reply_word(&mut a, &mut d, 4, 0);
    let empty = d.put(&[0]);
    let open_archive = d.words(&[0x080C_00C2, 3, 1, 1, sdesc(1, 0), empty]);
    a.send(7, d.slot(open_archive), 6);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(8, 5, 0x88);
    a.ldr(9, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 9);
    a.svc(0x3D);
    let check = d.words(&[0x0870_00C2, 3, 1, 1, sdesc(1, 0), empty]);
    a.send(7, d.slot(check), 6);
    check_reply_word(&mut a, &mut d, 0, 0x0870_0040);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.send(7, d.slot(open_archive), 6);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(10, 5, 0x88);
    a.ldr(11, 5, 0x8C);
    a.emit(0xE288_0001);
    a.emit(0xE150_000A);
    a.branch(1, false, "fail");
    for (lo, hi, priority) in [(8, 9, 0x21), (10, 11, 0x36)] {
        let set = d.words(&[0x085A_00C0, 0, 0, priority]);
        a.ldr(1, 4, d.slot(set));
        a.str(lo, 1, 4);
        a.str(hi, 1, 8);
        a.send(7, d.slot(set), 4);
        check_reply_word(&mut a, &mut d, 0, 0x085A_0040);
        check_reply_word(&mut a, &mut d, 4, 0);
    }
    for (lo, hi, priority) in [(8, 9, 0x21), (10, 11, 0x36)] {
        let get = d.words(&[0x085B_0080, 0, 0]);
        a.ldr(1, 4, d.slot(get));
        a.str(lo, 1, 4);
        a.str(hi, 1, 8);
        a.send(7, d.slot(get), 3);
        check_reply_word(&mut a, &mut d, 0, 0x085B_0080);
        check_reply_word(&mut a, &mut d, 4, 0);
        check_reply_word(&mut a, &mut d, 8, priority);
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 12);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        romfs: Some(romfs_level3(&[("owned", vec![0xA5])])),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_checks_and_prioritizes_romfs_archives() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-fs-archive-query");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &fs_archive_query_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted FS archive query probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("FS READY"), "{stdout}\n{stderr}");
    assert!(stdout.contains("FS ARCH  OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn romfs_bucket_probe(romfs: Vec<u8>) -> Vec<u8> {
    let mut d = Data::default();
    let port = d.put(b"srv:\0");
    let empty = d.put(&[0; 4]);
    let zero12 = d.put(&[0; 12]);
    let fsn = name_words("fs:USER");
    let get_fs = d.words(&[0x0005_0100, fsn[0], fsn[1], 7, 0]);
    let init = d.words(&[0x0801_0002, 0x20, 0]);
    let open = d.words(&[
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
    let size = u32::try_from(romfs.len()).expect("small fixture");
    assert!(size < 1024);
    let buf = d.space(size as usize);
    let read = d.words(&[0x0802_00C2, 0, 0, size, 0xC | size << 4, buf]);
    let miss = d.put(b"MISS");
    let fail = d.put(b"FAIL");
    let (port, get_fs, init, open, read) = (
        d.slot(port),
        d.slot(get_fs),
        d.slot(init),
        d.slot(open),
        d.slot(read),
    );
    let (buf, miss, fail, seed, len) = (
        d.slot(buf),
        d.slot(miss),
        d.slot(fail),
        d.slot(123_456_789),
        d.slot(size),
    );
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, port);
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, get_fs, 5);
    a.ldr(6, 5, 0x8C);
    a.send(6, init, 3);
    a.send(6, open, 13);
    a.ldr(8, 5, 0x8C);
    a.send(8, read, 6);
    a.ldr(0, 5, 0x84);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    a.ldr(0, 5, 0x88);
    a.ldr(1, 4, len);
    a.emit(0xE150_0001);
    a.branch(1, false, "fail");
    a.ldr(7, 4, buf);
    a.ldr(0, 7, 0);
    a.emit(0xE350_0028);
    a.branch(1, false, "fail");
    a.mov(0, 0);
    a.mov(1, u32::from(b'n'));
    a.mov(2, 0);
    a.branch(0xE, true, "lookup");
    a.emit(0xE370_0001);
    a.branch(0, false, "fail");
    a.emit(0xE1A0_9000);
    for name in *b"adg" {
        a.emit(0xE1A0_0009);
        a.mov(1, u32::from(name));
        a.branch(0xE, true, "report_file");
    }
    a.svc(0x03);
    a.label("report_file");
    a.emit(0xE92D_4000);
    a.mov(2, 1);
    a.branch(0xE, true, "lookup");
    a.emit(0xE370_0001);
    a.branch(0, false, "report_miss");
    a.ldr(0, 1, 8);
    a.ldr(3, 1, 0x10);
    a.emit(0xE353_0004);
    a.branch(1, false, "fail");
    a.ldr(1, 7, 0x24);
    a.emit(0xE080_0001);
    a.emit(0xE087_0000);
    a.branch(0xE, false, "print");
    a.label("report_miss");
    a.ldr(0, 4, miss);
    a.label("print");
    a.mov(1, 4);
    a.svc(0x3D);
    a.emit(0xE8BD_8000);
    a.label("fail");
    a.ldr(0, 4, fail);
    a.mov(1, 4);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("lookup");
    a.ldr(12, 4, seed);
    a.emit(0xE020_300C);
    a.emit(0xE021_32E3);
    a.emit(0xE352_0000);
    a.branch(0, false, "directory");
    a.ldr(2, 7, 0x14);
    a.ldr(8, 7, 0x18);
    a.ldr(6, 7, 0x1C);
    a.mov(10, 0x1C);
    a.mov(11, 0x18);
    a.branch(0xE, false, "table");
    a.label("directory");
    a.ldr(2, 7, 4);
    a.ldr(8, 7, 8);
    a.ldr(6, 7, 0xC);
    a.mov(10, 0x14);
    a.mov(11, 0x10);
    a.label("table");
    a.emit(0xE087_2002);
    a.emit(0xE087_6006);
    a.emit(0xE1A0_8128);
    a.mov(12, 0);
    for _ in 0..32 {
        a.emit(0xE1B0_3083);
        a.emit(0xE0AC_C00C);
        a.emit(0xE15C_0008);
        a.emit(0x204C_C008);
    }
    a.emit(0xE792_310C);
    a.label("entry");
    a.emit(0xE373_0001);
    a.branch(0, false, "absent");
    a.emit(0xE086_2003);
    a.ldr(12, 2, 0);
    a.emit(0xE15C_0000);
    a.branch(1, false, "next");
    a.emit(0xE792_C00A);
    a.emit(0xE35C_0002);
    a.branch(1, false, "next");
    a.emit(0xE28A_C004);
    a.emit(0xE192_C0BC);
    a.emit(0xE15C_0001);
    a.branch(1, false, "next");
    a.emit(0xE1A0_0003);
    a.emit(0xE1A0_1002);
    a.emit(0xE12F_FF1E);
    a.label("next");
    a.emit(0xE792_300B);
    a.branch(0xE, false, "entry");
    a.label("absent");
    a.emit(0xE3E0_0000);
    a.emit(0xE12F_FF1E);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy_command");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy_command");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    let code = a.finish();
    assert!(code.len() * 4 <= 0x1000);
    d.align();
    let data = d
        .bytes
        .as_chunks::<4>()
        .0
        .iter()
        .copied()
        .map(u32::from_le_bytes)
        .collect();
    x3dsx(&X3dsxSpec {
        code,
        data,
        romfs: Some(romfs),
        ..Default::default()
    })
}

fn camera_transfer_limit_probe() -> Vec<u8> {
    let mut d = Data::default();
    let port = d.put(b"srv:\0");
    let name = name_words("cam:u");
    let open = d.words(&[0x0005_0100, name[0], name[1], 5, 0]);
    let init = d.words(&[0x0039_0000]);
    let done = d.words(&[0x003A_0000]);
    let ready = d.put(b"CAM READY\n");
    let verified = d.put(b"CAM LIMITS OK\n");
    let (port, open, init, done, ready, verified) = (
        d.slot(port),
        d.slot(open),
        d.slot(init),
        d.slot(done),
        d.slot(ready),
        d.slot(verified),
    );
    let mut queries = Vec::new();
    for (width, height, wanted) in [(400, 240, 2560), (176, 144, 2304)] {
        let cmd = d.words(&[0x000D_0080, width, height]);
        queries.push((d.slot(cmd), d.slot(wanted)));
    }
    let reply = d.slot(0x000D_0080);
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, port);
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, open, 5);
    a.ldr(6, 5, 0x8C);
    a.send(6, init, 1);
    a.ldr(0, 5, 0x84);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    a.ldr(0, 4, ready);
    a.mov(1, 10);
    a.svc(0x3D);
    for (cmd, wanted) in queries {
        a.send(6, cmd, 3);
        a.ldr(0, 5, 0x80);
        a.ldr(1, 4, reply);
        a.emit(0xE150_0001);
        a.branch(1, false, "fail");
        a.ldr(0, 5, 0x84);
        a.emit(0xE350_0000);
        a.branch(1, false, "fail");
        a.ldr(0, 5, 0x88);
        a.ldr(1, 4, wanted);
        a.emit(0xE150_0001);
        a.branch(1, false, "fail");
    }
    a.send(6, done, 1);
    a.ldr(0, 5, 0x84);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    a.ldr(0, 4, verified);
    a.mov(1, 14);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_gets_camera_transfer_limits_without_capture() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-3ds-camera-transfer-limits");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &camera_transfer_limit_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted camera probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("CAM READY"), "{stdout}\n{stderr}");
    assert!(
        out.status.success() && stdout.contains("CAM LIMITS OK"),
        "{stdout}\n{stderr}"
    );
}

#[test]
fn a_lifted_3dsx_follows_its_served_romfs_name_buckets() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let clean = romfs_level3(&[("n/a", b"LEFT".to_vec()), ("n/d", b"RGHT".to_vec())]);
    let word = |at: usize| u32::from_le_bytes(clean[at..at + 4].try_into().expect("word"));
    let buckets = word(0x14) as usize;
    let meta = word(0x1C) as usize;
    let head = (0..word(0x18) as usize)
        .step_by(4)
        .map(|at| word(buckets + at))
        .find(|&at| at != u32::MAX)
        .expect("occupied bucket");
    let link = meta + head as usize + 0x18;
    let tail = word(link);
    assert_ne!(tail, u32::MAX, "the two files must collide");
    assert_eq!(word(meta + tail as usize + 0x18), u32::MAX);
    let tail_name = clean[meta + tail as usize + 0x20];
    let expected_damaged = match tail_name {
        b'a' => b"MISSRGHTMISS",
        b'd' => b"LEFTMISSMISS",
        _ => panic!("unexpected collision tail"),
    };
    let mut damaged = clean.clone();
    damaged[link..link + 4].fill(0xFF);
    for (case, romfs, expected) in [
        ("intact", clean, b"LEFTRGHTMISS"),
        ("damaged", damaged, expected_damaged),
    ] {
        let root = tiny::scratch(&format!("e2e-3ds-romfs-buckets-{case}"));
        let project = root.join("probe");
        std::fs::create_dir_all(&project).expect("create project");
        let image = root.join("probe.3dsx");
        relift_cache::write_if_changed(&image, &romfs_bucket_probe(romfs.clone()))
            .expect("write authored fixture");
        let cache = root.join("cache");
        let cache_arg = cache.to_str().expect("cache path");
        let out = tiny::relift(
            &project,
            &[
                "--cache-dir",
                cache_arg,
                "import",
                image.to_str().expect("input path"),
            ],
        );
        assert!(
            out.status.success(),
            "{case}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success() && err.contains(", 0 not lifted"),
            "{case}: {err}"
        );
        let host = cache.join("projects/probe/build/host");
        assert_eq!(
            std::fs::read(host.join("romfs.bin")).expect("staged RomFS"),
            romfs
        );
        let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
            .args(["--headless", "--debug-out", "-"])
            .env_remove("RELIFT_ROMFS")
            .output()
            .expect("run lifted probe");
        assert_eq!(
            out.status.code(),
            Some(0),
            "{case}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        assert_eq!(
            out.stdout,
            expected,
            "{case}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
}

fn romfs_file_available_probe() -> Vec<u8> {
    let romfs = romfs_level3(&[("owned", vec![0xA5; 21])]);
    let len = u32::try_from(romfs.len()).expect("small RomFS");
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("fs:USER");
    let open_fs = d.words(&[0x0005_0100, name[0], name[1], 7, 0]);
    let init = d.words(&[0x0801_0002, 0x20, 0]);
    let empty = d.put(&[0]);
    let binary = d.put(&[0; 12]);
    let open_file = d.words(&[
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
        binary,
    ]);
    let ready = d.put(b"FS FILE READY\n");
    let done = d.put(b"FS FILE AVAILABLE OK\n");
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open_fs), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.send(7, d.slot(init), 3);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.send(7, d.slot(open_file), 13);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(8, 5, 0x8C);
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 14);
    a.svc(0x3D);
    for (offset, requested, expected) in [(1, 5, 5), (len - 7, 15, 7), (len - 4, 4, 4)] {
        let cmd = d.words(&[0x0C01_0100, offset, 0, requested, 0]);
        a.send(8, d.slot(cmd), 5);
        a.emit(0xE350_0000);
        a.branch(1, false, "fail");
        check_reply_word(&mut a, &mut d, 0, 0x0C01_00C0);
        check_reply_word(&mut a, &mut d, 4, 0);
        check_reply_word(&mut a, &mut d, 8, expected);
        check_reply_word(&mut a, &mut d, 12, 0);
    }
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 21);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        romfs: Some(romfs),
        ..Default::default()
    })
}

#[test]
fn a_lifted_3dsx_queries_romfs_file_availability() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("3ds-fs-file-available");
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &romfs_file_available_probe())
        .expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let out = relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .output()
        .expect("run lifted FS file probe");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("FS FILE READY"), "{stdout}\n{stderr}");
    assert!(
        stdout.contains("FS FILE AVAILABLE OK"),
        "{stdout}\n{stderr}"
    );
    assert!(out.status.success(), "{stdout}\n{stderr}");
}

fn ext_icon_probe(mode: u8) -> Vec<u8> {
    const SIZE: u32 = 0x36C0;
    let mut d = Data::default();
    let srv = d.put(b"srv:\0");
    let name = name_words("fs:USER");
    let open_fs = d.words(&[0x0005_0100, name[0], name[1], 7, 0]);
    let init = d.words(&[0x0801_0002, 0x20, 0]);
    let ready = d.put(b"FS ICON READY\n");
    let done = d.put(b"FS ICON OK\n");
    let create = d.words(&[
        0x0851_0242,
        1,
        0x3571,
        0,
        0,
        2,
        3,
        u32::MAX,
        u32::MAX,
        SIZE,
        SIZE << 4 | 0xA,
        0,
    ]);
    let alt = d.words(&[
        0x0851_0242,
        1,
        0x3571,
        0,
        0,
        2,
        3,
        u32::MAX,
        u32::MAX,
        SIZE,
        SIZE << 4 | 0xA,
        0,
    ]);
    let delete = d.words(&[0x0852_0100, 1, 0x3571, 0, 0]);
    let ext_path = d.words(&[1, 0x3571, 0]);
    let open = d.words(&[0x080C_00C2, 6, 2, 12, sdesc(12, 0), ext_path]);
    let persistent = d.put(b"FS ICON PERSISTENT\n");
    let unsupported = d.put(b"FS ICON LEGACY\n");
    let deleting = d.put(b"FS ICON DELETE\n");
    let stale = d.put(b"FS ICON RECREATE\n");
    let write_failed = d.put(b"FS ICON IO\n");
    let read = d.words(&[0x0853_0142, 1, 0x3571, 0, 0, SIZE, SIZE << 4 | 0xC, 0]);
    let sentinel = d.slot(0x789A_BCDE);
    let limit = d.slot(SIZE);
    let src = d.slot(0);
    let dst = d.slot(0);
    let mut a = Asm::default();
    a.emit(0xE3A0_4601);
    a.emit(0xE384_4A01);
    a.emit(0xEE1D_5F70);
    a.ldr(1, 4, d.slot(srv));
    a.svc(0x2D);
    a.emit(0xE1A0_6001);
    a.send(6, d.slot(open_fs), 5);
    check_reply_word(&mut a, &mut d, 4, 0);
    a.ldr(7, 5, 0x8C);
    a.send(7, d.slot(init), 3);
    check_reply_word(&mut a, &mut d, 4, 0);
    if mode == 0 {
        for (id, medium, quota, reserved, size) in [
            (1, 1, 0x1000, 0, SIZE),
            (2, 0, u32::MAX, 0, SIZE),
            (3, 1, u32::MAX, 1, SIZE),
            (4, 1, u32::MAX, 0, 16),
        ] {
            let legacy = d.words(&[
                0x0851_0242,
                medium,
                id,
                0,
                reserved,
                2,
                3,
                quota,
                if quota == u32::MAX { u32::MAX } else { 0 },
                size,
                size << 4 | 0xA,
                0,
            ]);
            a.ldr(1, 4, d.slot(legacy));
            a.ldr(0, 4, src);
            a.str(0, 1, 44);
            a.ldr(0, 4, d.slot(unsupported));
            a.mov(1, 15);
            a.svc(0x3D);
            a.send(7, d.slot(legacy), 12);
            check_reply_word(&mut a, &mut d, 4, 0);
        }
        a.branch(0xE, false, "done");
    } else if mode == 1 {
        a.send(7, d.slot(open), 6);
        a.ldr(0, 5, 0x84);
        a.emit(0xE350_0000);
        a.branch(1, false, "seed");
        a.ldr(0, 4, d.slot(persistent));
        a.mov(1, 19);
        a.svc(0x3D);
        a.branch(0xE, false, "read");
        a.label("seed");
        a.send(7, d.slot(create), 12);
        check_reply_word(&mut a, &mut d, 4, 0);
        for command in [create, alt] {
            a.ldr(0, 4, d.slot(deleting));
            a.mov(1, 15);
            a.svc(0x3D);
            a.send(7, d.slot(delete), 5);
            check_reply_word(&mut a, &mut d, 4, 0);
            a.send(7, d.slot(command), 12);
            check_reply_word(&mut a, &mut d, 4, 0);
        }
        a.send(7, d.slot(create), 12);
        check_reply_word(&mut a, &mut d, 4, 0);
    } else {
        a.ldr(0, 4, d.slot(stale));
        a.mov(1, 17);
        a.svc(0x3D);
        a.send(7, d.slot(create), 12);
        a.ldr(0, 5, 0x84);
        a.emit(0xE350_0000);
        a.branch(0, false, "read");
        a.ldr(0, 4, d.slot(write_failed));
        a.mov(1, 11);
        a.svc(0x3D);
        a.svc(0x03);
    }
    a.label("read");
    a.ldr(0, 4, d.slot(ready));
    a.mov(1, 14);
    a.svc(0x3D);
    a.send(7, d.slot(read), 8);
    a.emit(0xE350_0000);
    a.branch(1, false, "fail");
    check_reply_word(&mut a, &mut d, 0, 0x0853_0082);
    check_reply_word(&mut a, &mut d, 4, 0);
    check_reply_word(&mut a, &mut d, 8, SIZE);
    a.ldr(0, 4, src);
    a.ldr(1, 4, dst);
    a.ldr(2, 4, limit);
    a.label("compare");
    a.emit(0xE490_3004);
    a.emit(0xE491_C004);
    a.emit(0xE153_000C);
    a.branch(1, false, "fail");
    a.emit(0xE252_2004);
    a.branch(1, false, "compare");
    a.ldr(2, 1, 0);
    a.ldr(3, 4, sentinel);
    a.emit(0xE152_0003);
    a.branch(1, false, "fail");
    a.label("done");
    a.ldr(0, 4, d.slot(done));
    a.mov(1, 11);
    a.svc(0x3D);
    a.svc(0x03);
    a.label("fail");
    a.mov(0, 1);
    a.svc(0x3C);
    a.label("send");
    a.emit(0xE285_3080);
    a.label("copy");
    a.emit(0xE491_C004);
    a.emit(0xE483_C004);
    a.emit(0xE252_2001);
    a.branch(1, false, "copy");
    a.svc(0x32);
    a.emit(0xE12F_FF1E);
    let mut icon = vec![0; SIZE as usize];
    icon[..4].copy_from_slice(b"SMDH");
    for (i, pixel) in icon[0x2040..].as_chunks_mut::<2>().0.iter_mut().enumerate() {
        pixel.copy_from_slice(&(i as u16).wrapping_mul(31).to_le_bytes());
    }
    let icon_addr = d.put(&icon);
    icon[0x2040] ^= 0xF1;
    let alt_addr = d.put(&icon);
    let out_addr = d.space(SIZE as usize);
    d.put(&0x789A_BCDEu32.to_le_bytes());
    for (offset, address) in [
        (src, if mode == 1 { alt_addr } else { icon_addr }),
        (alt - DATA + 44, alt_addr),
        (dst, out_addr),
        (create - DATA + 44, icon_addr),
        (read - DATA + 28, out_addr),
    ] {
        let at = offset as usize;
        d.bytes[at..at + 4].copy_from_slice(&address.to_le_bytes());
    }
    d.align();
    x3dsx(&X3dsxSpec {
        code: a.finish(),
        data: d
            .bytes
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        ..Default::default()
    })
}

fn run_ext_icon_probe(mode: u8, label: &str) {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch(label);
    let project = root.join("probe");
    std::fs::create_dir_all(&project).expect("create project");
    let image = root.join("probe.3dsx");
    relift_cache::write_if_changed(&image, &ext_icon_probe(mode)).expect("write authored fixture");
    let cache = root.join("cache");
    let cache_arg = cache.to_str().expect("cache path");
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "import",
            image.to_str().expect("input path"),
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", cache_arg, "-j", "1", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(
        out.status.success() && err.contains(", 0 not lifted"),
        "{err}"
    );
    let host = cache.join("projects/probe/build/host");
    let run = || {
        relift_proc::command(host.join(format!("probe{}", std::env::consts::EXE_SUFFIX)))
            .args(["--headless", "--debug-out", "-"])
            .current_dir(&root)
            .env("RELIFT_SAVE", root.join("data"))
            .output()
            .expect("run lifted FS icon probe")
    };
    let out = run();
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stdout.contains("FS ICON OK"), "{stdout}\n{stderr}");
    assert!(out.status.success(), "{stdout}\n{stderr}");
    if mode == 1 {
        let again = run();
        let stdout = String::from_utf8_lossy(&again.stdout);
        let stderr = String::from_utf8_lossy(&again.stderr);
        assert!(
            again.status.success()
                && stdout.contains("FS ICON PERSISTENT")
                && stdout.contains("FS ICON OK"),
            "{stdout}\n{stderr}"
        );
        assert!(!stdout.contains("FS ICON DELETE"), "{stdout}\n{stderr}");
    } else if mode == 2 {
        let icon = find(&root.join("data"), "00003571").expect("stored icon");
        let title = icon.parent().unwrap().parent().unwrap();
        let archive = title.join("extdata/1-0000000000003571");
        std::fs::remove_dir(&archive).expect("simulate old archive-only cleanup");
        let again = run();
        let stdout = String::from_utf8_lossy(&again.stdout);
        let stderr = String::from_utf8_lossy(&again.stderr);
        assert!(
            again.status.success() && stdout.contains("FS ICON OK"),
            "{stdout}\n{stderr}"
        );
        std::fs::remove_dir(&archive).expect("remove synthetic archive");
        std::fs::remove_file(&icon).expect("remove synthetic icon");
        let backing = icon.parent().unwrap();
        std::fs::remove_dir(backing).expect("remove icon directory");
        relift_cache::write_if_changed(backing, b"blocked").expect("obstruct icon storage");
        let refused = run();
        let stdout = String::from_utf8_lossy(&refused.stdout);
        let stderr = String::from_utf8_lossy(&refused.stderr);
        assert!(
            refused.status.success() && stdout.contains("FS ICON IO"),
            "{stdout}\n{stderr}"
        );
        assert!(!archive.exists(), "failed icon write published an archive");
    }
}

#[test]
fn ext_icon_preserves_legacy_create_forms() {
    run_ext_icon_probe(0, "ext-icon-legacy-create");
}

#[test]
fn ext_icon_delete_recreate_and_relaunch() {
    run_ext_icon_probe(1, "ext-icon-delete-recreate");
}

#[test]
fn ext_icon_recreate_ignores_orphaned_metadata() {
    run_ext_icon_probe(2, "ext-icon-stale-metadata");
}
