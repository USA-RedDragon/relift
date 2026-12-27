//! End to end for the Nintendo 3DS GPU's geometry stage: as e2e_3ds_draw,
//! a 3DSX built at test time from hand-encoded ARM words runs a PICA200
//! command list, here with a vertex shader and a point-mode geometry
//! shader (both assembled by devkitPro's picasso from source at test
//! time, into one SHBIN with two entry points, as citro3d's samples
//! are). The vertex shader passes position and colour through; the
//! geometry shader takes the triangle's six registers and emits it
//! twice: as given (red) and rotated by half a turn with its colour
//! from a geometry-unit constant (green). The input triangle covers half
//! the render target, so the capture must be half red and half green,
//! with no black: the second half exists only if the geometry program ran.
//! A second geometry shader uses two byte-sized loop bounds (4 × 250
//! iterations) to emit that pair 1000 times, red until the last pass,
//! 2000 triangles from one invocation. The last pair is green:
//! the capture is green only if every triangle was kept.
//! Skipped with a note without clang or a Vulkan device; without picasso
//! it fails, naming the paths searched.

mod tiny;

use relift_3ds_formats::synth::{X3dsxSpec, x3dsx};
use relift_gpu_pica::shbin::{Constant, Stage};

const VSH: &str = "\
.out outpos position
.out outclr color
.alias inpos v0
.alias inclr v1
.entry vmain
.proc vmain
    mov outpos, inpos
    mov outclr, inclr
    end
.end
";

const GSH: &str = "\
.gsh point c0
.constf flip(-1.0, -1.0, 1.0, 1.0)
.constf green(0.0, 1.0, 0.0, 1.0)
.out outpos position
.out outclr color
.entry gmain
.proc gmain
    setemit 0
    mov outpos, v0
    mov outclr, v1
    emit
    setemit 1
    mov outpos, v2
    emit
    setemit 2, prim
    mov outpos, v4
    emit
    setemit 0
    mul outpos, flip, v0
    mov outclr, green
    emit
    setemit 1
    mul outpos, flip, v2
    emit
    setemit 2, prim
    mul outpos, flip, v4
    emit
    end
.end
";

const LOOP_GSH: &str = "\
.gsh point c0
.constf flip(-1.0, -1.0, 1.0, 1.0)
.constf k(0.0, 1.0, 999.0, 0.0)
.consti outer(3, 0, 1, 0)
.consti inner(249, 0, 1, 0)
.out outpos position
.out outclr color
.entry gmain
.proc gmain
    mov r0, k.xxxx
    for outer
        for inner
            sge r1, r0, k.zzzz
            add r2, k.yyyy, -r1
            mov outclr.x, r2
            mov outclr.y, r1
            mov outclr.z, k.x
            mov outclr.w, k.y
            setemit 0
            mov outpos, v0
            emit
            setemit 1
            mov outpos, v2
            emit
            setemit 2, prim
            mov outpos, v4
            emit
            setemit 0
            mul outpos, flip, v0
            emit
            setemit 1
            mul outpos, flip, v2
            emit
            setemit 2, prim
            mul outpos, flip, v4
            emit
            add r0, k.yyyy, r0
        .end
        nop
    .end
    end
.end
";

const DATA: u32 = 0x0010_1000;
const VRAM: u32 = 0x1F00_0000;
const FB_TOP: u32 = VRAM;
const BLOB: u32 = VRAM + 0x20_0000;
const VERTS_AT: u32 = 0x800;
const COLOR: u32 = VRAM + 0x30_0000;
const DEPTH: u32 = VRAM + 0x40_0000;
const W: u32 = 240;
const H: u32 = 400;

fn phys(va: u32) -> u32 {
    va - VRAM + 0x1800_0000
}

/// The f24 encoding of `v` (a normal value or zero).
fn f24(v: f32) -> u32 {
    if v == 0.0 {
        return 0;
    }
    let b = v.to_bits();
    let e = (b >> 23 & 0xff) + 63 - 127;
    (b >> 31) << 23 | e << 16 | (b & 0x7f_ffff) >> 7
}

/// A command list.
#[derive(Default)]
struct List(Vec<u32>);

impl List {
    /// Writes `values` to register `reg` (all of them to `reg` unless
    /// `seq`, then to `reg`, `reg + 1`, ...).
    fn put(&mut self, reg: u16, values: &[u32], seq: bool) {
        for chunk in values.chunks(256) {
            let n = chunk.len() as u32;
            self.0.push(chunk[0]);
            self.0
                .push(u32::from(reg) | 0xF << 16 | (n - 1) << 20 | u32::from(seq) << 31);
            self.0.extend_from_slice(&chunk[1..]);
            if self.0.len() % 2 == 1 {
                self.0.push(0);
            }
        }
    }

    fn one(&mut self, reg: u16, v: u32) {
        self.put(reg, &[v], false);
    }
}

/// Four f24 values (x in the low bits) as the three words of a float
/// uniform upload.
fn pack_f24(v: [u32; 4]) -> [u32; 3] {
    let [x, y, z, w] = v;
    [
        w << 8 | z >> 16,
        (z & 0xffff) << 16 | y >> 8,
        (y & 0xff) << 24 | x,
    ]
}

fn command_list(shbin: &[u8]) -> Vec<u32> {
    let s = relift_gpu_pica::parse(shbin).expect("picasso's SHBIN parses");
    let vs = s
        .dvles
        .iter()
        .find(|d| d.stage == Stage::Vertex)
        .expect("a vertex entry");
    let gs = s
        .dvles
        .iter()
        .find(|d| d.stage == Stage::Geometry)
        .expect("a geometry entry");
    let (total, outmap) = gs.outmap();
    let (vtotal, _) = vs.outmap();
    let vused = vs.outputs.iter().fold(0u32, |m, o| m | 1 << o.reg);
    let gused = gs.outputs.iter().fold(0u32, |m, o| m | 1 << o.reg);
    let mut l = List::default();
    l.one(0x229, 2);
    l.one(0x244, 1);
    l.one(0x2CB, 0);
    l.put(0x2CC, &s.program.code, false);
    l.one(0x2D5, 0);
    l.put(0x2D6, &s.program.descs, false);
    l.one(0x29B, 0);
    l.put(0x29C, &s.program.code, false);
    l.one(0x2A5, 0);
    l.put(0x2A6, &s.program.descs, false);
    l.one(0x2BA, 0x7FFF_0000 | vs.main);
    l.one(0x2BD, vused);
    l.one(0x24A, vtotal - 1);
    l.one(0x28A, 0x7FFF_0000 | gs.main);
    l.one(0x28D, gused);
    for c in &gs.constants {
        match *c {
            Constant::Float { reg, value } => {
                let w = pack_f24(value);
                l.put(0x290, &[u32::from(reg), w[0], w[1], w[2]], true);
            }
            Constant::Int { reg, value } => {
                l.one(0x281 + u16::from(reg), u32::from_le_bytes(value))
            }
            Constant::Bool { .. } => {}
        }
    }
    l.one(0x04F, total);
    l.put(0x050, &outmap[..total as usize], true);
    l.one(0x289, 0x0800_0000 | (3 * vtotal - 1));
    l.put(0x28B, &[0x7654_3210, 0xFEDC_BA98], true);
    l.one(0x252, 0);
    l.one(0x254, 0);
    l.one(0x2BB, 0x10);
    l.one(0x2BC, 0);
    l.one(0x200, phys(BLOB + VERTS_AT) >> 3);
    l.one(0x201, 0xFF);
    l.one(0x202, 1 << 28);
    l.put(0x203, &[0, 0x10, 2 << 28 | 32 << 16], true);
    l.one(0x11D, phys(COLOR) >> 3);
    l.one(0x11C, phys(DEPTH) >> 3);
    l.one(0x117, 2);
    l.one(0x116, 3);
    l.one(0x11E, (H - 1) << 12 | W);
    l.put(0x112, &[0xF, 0xF, 0, 0], true);
    l.one(0x107, 0xF00);
    l.one(0x100, 0x00E4_0000);
    l.one(0x102, 3);
    l.one(0x041, f24(W as f32 / 2.0));
    l.one(0x043, f24(H as f32 / 2.0));
    l.one(0x068, 0);
    l.one(0x06D, 1);
    l.one(0x04D, f24(-1.0));
    l.one(0x04E, 0);
    l.one(0x080, 0);
    l.one(0x040, 0);
    l.one(0x065, 0);
    l.put(0x0C0, &[0, 0, 0, 0, 0], true);
    l.one(0x25E, 3 << 8);
    l.one(0x228, 3);
    l.one(0x22A, 0);
    l.one(0x22E, 1);
    l.one(0x110, 1);
    l.one(0x010, 0x1234_5678);
    l.0
}

fn vertices() -> Vec<u32> {
    let red = [1.0f32, 0.0, 0.0, 1.0];
    [[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0]]
        .iter()
        .flat_map(|&[x, y]| [x, y, -0.5, 1.0].into_iter().chain(red))
        .map(f32::to_bits)
        .collect()
}

/// ARM words; requests go into the command buffer (TLS + 0x80, in r7).
#[derive(Default)]
struct Arm(Vec<u32>);

impl Arm {
    fn mov32(&mut self, rd: u32, v: u32) {
        self.0.push(0xE3A0_0000 | rd << 12 | (v & 0xFF));
        for k in 1..4u32 {
            let b = (v >> (8 * k)) & 0xFF;
            if b != 0 {
                self.0
                    .push(0xE380_0000 | rd << 16 | rd << 12 | (16 - 4 * k) << 8 | b);
            }
        }
    }

    fn request(&mut self, session: u32, words: &[u32]) {
        for (i, &w) in words.iter().enumerate() {
            self.mov32(0, w);
            self.0.push(0xE587_0000 | (4 * i as u32));
        }
        self.0.push(0xE1A0_0000 | session);
        self.0.push(0xEF00_0032);
    }

    fn write_regs(&mut self, at: u32, size: u32, from: u32) {
        self.request(6, &[0x0001_0082, at, size, size << 14 | 2, from]);
    }
}

fn program(list: &[u32]) -> Vec<u8> {
    let list_bytes = 4 * list.len() as u32;
    assert!(list_bytes <= VERTS_AT, "the list fits before the vertices");
    let mut data = vec![u32::from_le_bytes(*b"srv:"), 0];
    let regs_at = DATA + 4 * data.len() as u32;
    data.extend([list_bytes.div_ceil(8), 0, phys(BLOB) >> 3, 0, 1]);
    let xfer_at = DATA + 4 * data.len() as u32;
    data.extend([
        phys(COLOR) >> 3,
        phys(FB_TOP) >> 3,
        H << 16 | W,
        H << 16 | W,
        1 << 12,
        0,
        1,
        0,
    ]);
    let blob_at = DATA + 4 * data.len() as u32;
    let mut blob = list.to_vec();
    blob.resize(VERTS_AT as usize / 4, 0);
    blob.extend(vertices());
    let blob_words = blob.len() as u32;
    data.extend(blob);
    let mut a = Arm::default();
    a.0.push(0xEE1D_4F70);
    a.0.push(0xE284_7080);
    a.mov32(1, DATA);
    a.0.push(0xEF00_002D);
    a.0.push(0xE1A0_5001);
    a.request(
        5,
        &[
            0x0005_0100,
            u32::from_le_bytes(*b"gsp:"),
            u32::from_le_bytes(*b":Gpu"),
            8,
            0,
        ],
    );
    a.0.push(0xE597_600C);
    a.mov32(0, blob_at);
    a.mov32(1, BLOB);
    a.mov32(2, blob_words);
    a.0.extend([0xE490_3004, 0xE481_3004, 0xE252_2001, 0x1AFF_FFFB]);
    a.write_regs(0x40_18E0, 16, regs_at);
    a.write_regs(0x40_18F0, 4, regs_at + 16);
    a.write_regs(0x40_0C00, 32, xfer_at);
    a.request(6, &[0x0005_0200, 0, 0, FB_TOP, FB_TOP, 720, 0x41, 0, 0]);
    a.0.push(0xE3A0_0000);
    a.0.push(0xEF00_0003);
    a.0.push(0xEAFF_FFFE);
    assert!(a.0.len() * 4 <= 0x1000, "the code fits its page");
    x3dsx(&X3dsxSpec {
        code: a.0,
        data,
        ..Default::default()
    })
}

/// The geometry stage's run: picasso assembles `gsh` with the vertex
/// shader, the 3DSX draws with it, and the run's log and the top screen's
/// pixels (RGB) come back; `None` when the run is skipped.
fn capture(name: &str, gsh: &str) -> Option<(String, Vec<u8>)> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let picasso = tiny::picasso();
    let root = tiny::scratch(name);
    let project = root.join("draw");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let vsrc = root.join("tri.v.pica");
    let gsrc = root.join("tri.g.pica");
    let shbin = root.join("tri.shbin");
    relift_cache::write_if_changed(&vsrc, VSH.as_bytes()).expect("the shader is writable");
    relift_cache::write_if_changed(&gsrc, gsh.as_bytes()).expect("the shader is writable");
    let out = relift_proc::command(&picasso)
        .arg("-o")
        .arg(&shbin)
        .arg(&vsrc)
        .arg(&gsrc)
        .output()
        .expect("picasso runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let list = command_list(&std::fs::read(&shbin).expect("picasso wrote the SHBIN"));
    let image = root.join("draw.3dsx");
    relift_cache::write_if_changed(&image, &program(&list)).expect("the 3DSX is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let host = root.join("cache/projects/draw/build/host");
    let png = root.join("screens.png");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("draw{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--png"])
        .arg(&png)
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr).into_owned();
    if err.contains("no Vulkan device") {
        relift_build::skip_test("no Vulkan device");
        return None;
    }
    assert_eq!(out.status.code(), Some(0), "{err}");
    let left = std::fs::read_dir(&reports).map_or(0, Iterator::count);
    assert_eq!(left, 0, "{err}");
    let file = std::fs::File::open(&png).expect("the capture was written");
    let mut reader = png::Decoder::new(std::io::BufReader::new(file))
        .read_info()
        .expect("the capture is a PNG");
    let mut px = vec![0u8; reader.output_buffer_size().expect("a size")];
    let info = reader.next_frame(&mut px).expect("the capture decodes");
    assert_eq!((info.width, info.height), (400, 480));
    px.truncate(400 * 240 * 3);
    Some((err, px))
}

/// Red, green and black pixels of a capture; any other colour fails.
fn census(top: &[u8]) -> (usize, usize, usize) {
    let (mut red, mut green, mut black) = (0usize, 0usize, 0usize);
    for (i, p) in top.chunks(3).enumerate() {
        match p {
            [255, 0, 0] => red += 1,
            [0, 255, 0] => green += 1,
            [0, 0, 0] => black += 1,
            _ => panic!("pixel ({}, {}) is {p:?}", i % 400, i / 400),
        }
    }
    (red, green, black)
}

#[test]
fn a_geometry_shader_doubles_a_triangle_on_the_pica200() {
    let Some((err, top)) = capture("e2e-3ds-geometry", GSH) else {
        return;
    };
    assert!(err.contains("1 draws, 2 triangles, 0 not drawn"), "{err}");
    let (red, green, black) = census(&top);
    let half = 400 * 240 / 2;
    assert!(
        red.abs_diff(half) < half / 100 && green.abs_diff(half) < half / 100,
        "{red} red and {green} green pixels, about {half} each expected"
    );
    assert!(black < half / 100, "{black} black pixels");
}

/// Two 256-iteration loops cost more than 65536 dispatches before
/// either primitive, even with a single block as the inner body.
fn delayed_geometry(repetitions: u8) -> String {
    GSH.replace(
        ".proc gmain",
        &format!(
            ".consti times({repetitions}, 0, 1, 0)\n.consti full(255, 0, 1, 0)\n.proc gmain\n\
             for times\n    for full\n        for full\n            nop\n        .end\n        nop\n    .end\n    nop\n.end"
        ),
    )
}

#[test]
fn a_geometry_shader_can_emit_after_65536_steps() {
    let Some((err, top)) = capture("e2e-3ds-geometry-long", &delayed_geometry(0)) else {
        return;
    };
    assert!(err.contains("1 draws, 2 triangles, 0 not drawn"), "{err}");
    let (red, green, black) = census(&top);
    assert!(red > 47000 && green > 47000 && black < 480, "{err}");
}

#[test]
fn exhausted_geometry_reports_the_limit_instead_of_a_short_draw() {
    let Some((err, _)) = capture("e2e-3ds-geometry-budget", &delayed_geometry(16)) else {
        return;
    };
    assert!(err.contains("geometry shader step limit"), "{err}");
    assert!(err.contains("0 triangles, 1 not drawn"), "{err}");
}

#[test]
fn a_looping_geometry_shader_draws_all_2000_of_its_triangles() {
    let Some((err, top)) = capture("e2e-3ds-geometry-loop", LOOP_GSH) else {
        return;
    };
    let (red, green, black) = census(&top);
    eprintln!("{red} red, {green} green, {black} black\n{err}");
    assert!(
        err.contains("1 draws, 2000 triangles, 0 not drawn"),
        "{err}"
    );
    let all = 400 * 240;
    assert!(
        green > all - all / 100,
        "{green} green, {red} red and {black} black pixels: the last pair is green"
    );
}
