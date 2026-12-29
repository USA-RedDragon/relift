//! End to end for the Nintendo 3DS GPU: a 3DSX built at test time from
//! hand-encoded ARM words copies a PICA200 command list and its vertices
//! into VRAM, starts the list through the GPU's command-list registers
//! (WriteHWRegs on gsp::Gpu), copies the rendered colour buffer to the top
//! screen's framebuffer with a display transfer and exits. The vertex
//! shader is assembled with devkitPro's picasso from source at test time
//! (no binaries are committed) and its program words, operand descriptors
//! and output map go into the list as a program would upload them. The
//! triangle covers half the render target in red; the test checks the
//! capture: every top-screen pixel is red or black, and half of them are
//! red, and the red half is the bottom-right one: clip x = -1 is the
//! screen's bottom and clip y = +1 its left (the LCD shows framebuffer row
//! 0, the render target's top row, on the left). A second program colours the triangle with the procedural texture
//! (texture unit 3) from a texture coordinate equal to the position: U
//! clamped to the edge, a two-entry colour table, green below u = 0.5 and
//! blue above, so a sixteenth of the triangle is blue. A third fills the
//! target with two triangles sampling a cube texture of six solid faces
//! by the direction (x + 0.2, 0.8 y + 0.1, w), w 0.5 on one triangle and
//! -0.4 on the other, so every face shows with its own pixel count; each
//! count must match `texture::cube_face` over the same directions. Skipped with a note
//! without clang or a Vulkan device; without picasso it fails, naming the
//! paths searched.

#[path = "tiny/pica_wrap.rs"]
mod pica_wrap;
mod tiny;

use relift_3ds_formats::synth::{X3dsxSpec, x3dsx};
use relift_gpu_pica::framebuffer::{self as fb, ColorFormat};

const SHADER: &str = "\
.out outpos position
.out outclr color
.alias inpos v0
.alias inclr v1
.proc main
    mov outpos, inpos
    mov outclr, inclr
    end
.end
";

const RESTART_UNIFORMS: &str = "\
.out outpos position
.out outclr color
.alias inpos v0
.proc main
    mov outpos, inpos
    mov outclr, c0
    end
.end
.proc alternate
    mov outpos, inpos
    mov outclr, c1
    end
.end
";

const SHADER_PT: &str = "\
.out outpos position
.out outclr color
.out outtc0 texcoord0
.alias inpos v0
.alias inclr v1
.proc main
    mov outpos, inpos
    mov outclr, inclr
    mov outtc0, inpos
    end
.end
";

const SHADER_CUBE: &str = "\
.out outpos position
.out outclr color
.out outtc0 texcoord0
.out outw texcoord0w
.alias inpos v0
.alias inclr v1
.proc main
    mov outpos, inpos
    mov outclr, inclr
    mov outtc0, inclr
    mov outw, inclr.zzzz
    end
.end
";

/// The cube variant's face colours, in +X, -X, +Y, -Y, +Z, -Z order.
const FACE_RGB: [[u8; 3]; 6] = [
    [255, 0, 0],
    [0, 255, 0],
    [0, 0, 255],
    [255, 255, 0],
    [0, 255, 255],
    [255, 0, 255],
];
const TEX_AT: u32 = 0x1000;
const CUBE_W: [f32; 2] = [0.5, -0.4];

/// What a draw shows.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Kind {
    Plain,
    /// Inverted copy of red, then XOR with red, yielding white.
    Logic,
    UnaryLogic(u32),
    Procedural,
    Cube,
    Border([u32; 2]),
    Mip(u32),
    BorderProbe(u16, u16),
    ExactBorder(u16, bool),
    Wrap(u16, u16),
    /// Two additive draws of [`Kind::src`] into a colour target of the
    /// given raw format, over [`Kind::background`].
    Blend(u32),
    /// Two additive RGB565 draws sharing colour memory but not depth, with a flush between them.
    FlushBlend,
    /// One unblended draw of [`Kind::src`] into a target of the format.
    Narrow(u32),
    /// A red draw at a depth, then a green one a 24-bit step nearer with
    /// the less-than test, into a D16 depth buffer.
    Depth16,
    DepthOffset(u32),
    EarlyDepthTest2(bool),
    EarlyDepthFlat(u32, bool, bool),
    EarlyDepthVertex(u32, bool, bool),
    ShadowProbe(u8),
    GasProbe(u8),
    GasAcc(u8),
    LinearShadowProbe(u8),
    ShadowMap(u8),
    CommandJump,
    Restart {
        fan: bool,
        case: u8,
    },
}

const RGBA4: u32 = 4;
const RGB565: u32 = 3;

impl Kind {
    fn color_format(self) -> u32 {
        match self {
            Kind::Blend(f) | Kind::Narrow(f) => f,
            Kind::FlushBlend => RGB565,
            _ => 0,
        }
    }

    /// The display transfer's input format for the target (3dbrew's
    /// framebuffer numbering: RGB565 is 2 there, 3 in the colour buffer).
    fn transfer_format(self) -> u32 {
        match self.color_format() {
            RGB565 => 2,
            f => f,
        }
    }

    fn color_addr(self) -> u32 {
        if self.background().is_some() {
            BLOB + BG_AT
        } else {
            COLOR
        }
    }

    fn draws(self) -> usize {
        match self {
            Kind::Blend(_)
            | Kind::FlushBlend
            | Kind::Depth16
            | Kind::Logic
            | Kind::Border(_)
            | Kind::Mip(_) => 2,
            Kind::ExactBorder(..) => 4,
            _ => 1,
        }
    }

    /// The vertex colour of the blend and narrow kinds, in 8-bit units.
    fn src(self) -> [u8; 4] {
        match self {
            Kind::Blend(RGBA4) => [24, 40, 56, 24],
            Kind::Blend(_) | Kind::FlushBlend => [28, 22, 36, 255],
            Kind::Narrow(_) => [15, 30, 47, 255],
            _ => [255, 0, 0, 255],
        }
    }

    /// The render target's tiled pixels before the list runs: zero under
    /// the triangle and a pattern elsewhere, so the untouched half checks
    /// the round trip through the renderer.
    fn background(self) -> Option<Vec<u8>> {
        let f = ColorFormat::from_raw(self.color_format())?;
        if let Kind::GasAcc(mode) = self {
            let seed = if mode == 2 { 0xF73B_F83Bu32 } else { 0 };
            return Some(seed.to_le_bytes().repeat((W * H) as usize));
        }
        if let Kind::ShadowMap(mode) = self {
            let seed = if mode == 2 { 0xFF00_0040u32 } else { u32::MAX };
            return Some(seed.to_le_bytes().repeat((W * H) as usize));
        }
        if matches!(self, Kind::UnaryLogic(_)) {
            return Some(fb::tile_color(
                f,
                W,
                H,
                &[37, 86, 147, 211].repeat((W * H) as usize),
            ));
        }
        if f == ColorFormat::Rgba8 {
            return None;
        }
        let mut rgba = vec![0u8; (4 * W * H) as usize];
        for y in 0..H {
            for x in 0..W {
                if !covered(x, y) {
                    let v = (x * 37 + y * 101) as u8;
                    let i = 4 * (y * W + x) as usize;
                    rgba[i..i + 4].copy_from_slice(&[v, v ^ 0x5a, v.wrapping_mul(3), 255]);
                }
            }
        }
        Some(fb::tile_color(f, W, H, &rgba))
    }
}

/// Whether window pixel (x, y) of the target is on the side of the
/// diagonal of the triangle with clip corners (-1, -1), (1, -1), (-1, 1).
fn covered(x: u32, y: u32) -> bool {
    edge(x, y) < 0.0
}

/// The pixel's signed distance in pixels from the diagonal, negative
/// inside the triangle.
fn edge(x: u32, y: u32) -> f32 {
    let (u, v) = (
        (x as f32 + 0.5) / W as f32 * 2.0 - 1.0,
        (y as f32 + 0.5) / H as f32 * 2.0 - 1.0,
    );
    (u + v) / (2.0 / W as f32 + 2.0 / H as f32)
}

const DATA: u32 = 0x0010_1000;
const VRAM: u32 = 0x1F00_0000;
const FB_TOP: u32 = VRAM;
const BLOB: u32 = VRAM + 0x20_0000;
const VERTS_AT: u32 = 0x800;
const COLOR: u32 = VRAM + 0x30_0000;
/// Where a kind with a background puts its target: in the blob, which the
/// program copies to VRAM.
const BG_AT: u32 = 0x4000;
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

/// The procedural texture state: clamp to edge, function U, nearest, a
/// two-entry colour table (green, blue), the identity RGB map, combiner
/// 0 replacing with texture 3 and combiners 1-5 passing the previous
/// stage on.
fn proctex(l: &mut List) {
    l.one(0x080, 1 << 10 | 1 << 12);
    l.put(0x0A8, &[1 | 1 << 3, 0, 0, 0, 2 << 11, 0], true);
    l.one(0x0AF, 2 << 8);
    let map: Vec<u32> = (0..128).map(|i| (32 * i) | (32 << 12)).collect();
    l.put(0x0B0, &map, false);
    l.one(0x0AF, 4 << 8);
    l.put(0x0B0, &[0xFF00_FF00, 0xFFFF_0000], false);
    l.one(0x0AF, 5 << 8);
    l.put(0x0B0, &[0, 0], false);
    l.put(0x0C0, &[6 | 6 << 16, 0, 0, 0, 0], true);
    for base in [0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8] {
        l.put(base, &[0xF | 0xF << 16, 0, 0, 0, 0], true);
    }
}

/// Texture unit 0 as an 8x8 RGBA8 nearest cube at [`TEX_AT`] in the blob,
/// combiner 0 replacing with texture 0 and combiners 1-5 passing it on.
fn cube(l: &mut List) {
    let face = |k: u32| phys(BLOB + TEX_AT + 256 * k) >> 3;
    l.one(0x080, 1);
    l.put(
        0x081,
        &[
            0,
            8 << 16 | 8,
            1 << 28,
            0,
            face(0),
            face(1) & 0x3F_FFFF,
            face(2) & 0x3F_FFFF,
            face(3) & 0x3F_FFFF,
            face(4) & 0x3F_FFFF,
            face(5) & 0x3F_FFFF,
        ],
        true,
    );
    l.one(0x08E, 0);
    l.put(0x0C0, &[3 | 3 << 16, 0, 0, 0, 0], true);
    for base in [0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8] {
        l.put(base, &[0xF | 0xF << 16, 0, 0, 0, 0], true);
    }
}

const PROBE_BORDER: [u8; 4] = [24, 48, 72, 120];
const PROBE_BASE: [u8; 4] = [200, 0, 0, 200];
const PROBE_MIP: [u8; 4] = [0, 160, 0, 80];

fn border_probe(l: &mut List, unit: u16, mode: u16) {
    let i = usize::from(unit);
    let base = [0x081, 0x091, 0x099][i];
    let format = [0x08E, 0x096, 0x09E][i];
    let filter = match mode {
        1 => 6,
        14 => 2,
        4 | 7 => 1 << 24,
        _ => 0,
    };
    let bias = match mode {
        3 => 0x100,
        4 => 0x80,
        5 | 10 | 11 => 0x300,
        6 => 0x1D00,
        7 => 0x380,
        _ => 0,
    };
    let minimum = match mode {
        12 => 1,
        13 => 3,
        _ => 0,
    };
    if mode >= 10 {
        l.one(0x064, u32::from(matches!(mode, 11 | 13)));
    }
    let kind = if matches!(mode, 8 | 9) { 3 << 28 } else { 0 };
    let wrap = if mode == 9 {
        2 << 12 | 1 << 8
    } else {
        1 << 12 | 2 << 8
    };
    l.one(0x080, 1 << unit);
    l.put(
        base,
        &[
            u32::from_le_bytes(PROBE_BORDER),
            16 << 16 | 16,
            kind | wrap | filter,
            minimum << 24 | 1 << 16 | bias,
            phys(BLOB + TEX_AT) >> 3,
        ],
        true,
    );
    l.one(format, 0);
    let src = 3 + u32::from(unit);
    l.put(0x0C0, &[src | src << 16, 0, 0, 0, 0], true);
    for base in [0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8] {
        l.put(base, &[0xF | 0xF << 16, 0, 0, 0, 0], true);
    }
}

const EXACT_BORDER_B: [u8; 4] = [32, 64, 96, 128];
const EXACT_BORDER_RGBA: [[u8; 4]; 4] =
    [PROBE_BORDER, PROBE_BASE, EXACT_BORDER_B, [116, 32, 48, 164]];

fn exact_border(l: &mut List, unit: u16, show_alpha: bool) {
    border_probe(l, unit, 0);
    if show_alpha {
        l.one(0x0C1, 2);
    }
    let base = [0x081, 0x091, 0x099][usize::from(unit)];
    for (band, wrap, filter) in [
        (0, 1 << 12, 0),
        (1, 2 << 12, 0),
        (2, 1 << 8, 0),
        (3, 1 << 8, 6),
    ] {
        if band == 2 {
            l.one(base, u32::from_le_bytes(EXACT_BORDER_B));
        }
        l.one(base + 2, wrap | filter);
        jump_draw(l, band);
    }
}

fn probe_texels() -> impl Iterator<Item = u32> {
    std::iter::repeat_n(u32::from_be_bytes(PROBE_BASE), 16 * 16)
        .chain(std::iter::repeat_n(u32::from_be_bytes(PROBE_MIP), 8 * 8))
}

fn probe_shader(unit: u16) -> String {
    SHADER_PT
        .replace(" texcoord0", &format!(" texcoord{unit}"))
        .replace("mov outtc0, inpos", "mov outtc0, inclr")
}

/// The six faces as RGBA8 words in PICA200 byte order.
fn cube_texels() -> Vec<u32> {
    FACE_RGB
        .iter()
        .flat_map(|&[r, g, b]| std::iter::repeat_n(u32::from_be_bytes([r, g, b, 255]), 64))
        .collect()
}

fn shadow_texels(mode: u8) -> Vec<u32> {
    if mode >= 3 {
        return (0..6)
            .flat_map(|face| {
                let density = 19 + 24 * face;
                let depth = if face == 3 { 128 } else { 192 };
                std::iter::repeat_n(u32::from_be_bytes([density, 0, 0, depth]), 64)
            })
            .collect();
    }
    (0..64)
        .map(|i| {
            u32::from_be_bytes(if i & 16 == 0 {
                [97, 0, 0, 128]
            } else {
                [173, 0, 0, 192]
            })
        })
        .collect()
}

fn shadow_probe(l: &mut List, mode: u8) {
    l.one(0x080, 1);
    if mode >= 3 {
        cube(l);
        l.one(0x083, 4 << 28 | 1 << 20);
        l.one(0x08B, if mode == 4 { 0x20_0000 } else { 0 });
        return;
    }
    l.put(
        0x082,
        &[8 << 16 | 8, 2 << 28 | 1 << 20, 0, phys(BLOB + TEX_AT) >> 3],
        true,
    );
    l.one(
        0x08B,
        u32::from(mode != 1) | if mode == 2 { 0x20_0000 } else { 0 },
    );
    l.one(0x08E, 0);
    l.put(0x0C0, &[3 | 3 << 16, 0, 0, 0, 0], true);
    for base in [0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8] {
        l.put(base, &[0xF | 0xF << 16, 0, 0, 0, 0], true);
    }
}

const GAS_TEXEL: [[u16; 2]; 3] = [[0x3B77, 0x3A66], [0x3800, 0x3880], [0xBD00, 0xBB80]];
const GAS_EXPECT: [[u8; 3]; 6] = [
    [234, 122, 46],
    [208, 80, 72],
    [116, 26, 134],
    [138, 32, 128],
    [0, 0, 40],
    [0, 0, 40],
];

fn linear_shadow_texels(mode: u8) -> impl Iterator<Item = u32> {
    let taps = if mode == 0 {
        [159, 50, 0, 159]
    } else {
        [31, 50, 50, 159]
    };
    (0u32..64).map(move |i| {
        let x = (i & 1) | (i >> 1 & 2) | (i >> 2 & 4);
        let y = (i >> 1 & 1) | (i >> 2 & 2) | (i >> 3 & 4);
        let d = if (3..=4).contains(&x) && (3..=4).contains(&y) {
            taps[((4 - y) * 2 + x - 3) as usize]
        } else {
            31
        };
        let (r, z) = if d == 0 { (251, 128) } else { (d, 192) };
        u32::from_be_bytes([r, 0, 0, z])
    })
}

fn gas_texel(mode: u8) -> u32 {
    let [p, d] = GAS_TEXEL[usize::from(mode / 2)];
    (u32::from(p) << 16 | u32::from(d)).swap_bytes()
}

fn gas_probe(l: &mut List, mode: u8) {
    shadow_probe(l, 0);
    l.one(0x083, 0);
    l.one(0x08B, 0);
    l.one(0x0E0, 7 | u32::from(mode & 1) << 3);
    l.put(0x0E4, &[0x3A66, 0x38CC, 0], true);
    l.one(0x122, 0);
    let colors: [[i32; 3]; 9] = [
        [0, 0, 40],
        [30, 10, 90],
        [90, 20, 140],
        [160, 40, 120],
        [220, 90, 60],
        [250, 160, 30],
        [255, 220, 120],
        [255, 255, 230],
        [255, 255, 255],
    ];
    let pack = |rgb: [u32; 3]| rgb[0] | rgb[1] << 8 | rgb[2] << 16;
    let mut table = [0; 16];
    for i in 0..8 {
        table[i + 8] = pack(colors[i].map(|v| v as u32));
        table[i] = pack(std::array::from_fn(|c| {
            let d = (colors[i + 1][c] - colors[i][c]) / 2;
            d.unsigned_abs() | u32::from(d < 0) << 7
        }));
    }
    l.one(0x123, 0);
    l.put(0x124, &table, false);
    let fog = |i: u32| {
        let x = i as f32 / 128.0;
        ((0.95 - 0.9 * x * x * (3.0 - 2.0 * x)) * 2047.0 + 0.5) as i32
    };
    let table: [u32; 128] = std::array::from_fn(|i| {
        let i = i as u32;
        (fog(i) as u32) << 13 | ((fog(i + 1) - fog(i)) as u32 & 0x1FFF)
    });
    l.put(0x0E8, &table, false);
}

fn command_list(shbin: &[u8], kind: Kind) -> Vec<u32> {
    let s = relift_gpu_pica::parse(shbin).expect("picasso's SHBIN parses");
    let d = &s.dvles[0];
    let (total, outmap) = d.outmap();
    let used = d.outputs.iter().fold(0u32, |m, o| m | 1 << o.reg);
    let mut l = List::default();
    l.one(0x2CB, 0);
    l.put(0x2CC, &s.program.code, false);
    l.one(0x2D5, 0);
    l.put(0x2D6, &s.program.descs, false);
    l.one(0x2BA, 0x7FFF_0000 | d.main);
    l.one(0x2BD, used);
    l.one(0x04F, total);
    l.put(0x050, &outmap[..total as usize], true);
    l.one(0x2BB, 0x10);
    l.one(0x2BC, 0);
    l.one(0x200, phys(BLOB + VERTS_AT) >> 3);
    l.one(0x201, 0xFF);
    l.one(0x202, 1 << 28);
    l.put(0x203, &[0, 0x10, 2 << 28 | 32 << 16], true);
    let cf = kind.color_format();
    l.one(0x11D, phys(kind.color_addr()) >> 3);
    l.one(0x11C, phys(DEPTH) >> 3);
    l.one(0x117, cf << 16 | [2, 1, 0, 0, 0][cf as usize]);
    l.one(0x116, if kind == Kind::Depth16 { 0 } else { 3 });
    l.one(0x11E, (H - 1) << 12 | W);
    let depth_access = if matches!(
        kind,
        Kind::Depth16
            | Kind::EarlyDepthTest2(_)
            | Kind::EarlyDepthFlat(..)
            | Kind::EarlyDepthVertex(..)
    ) {
        3
    } else {
        0
    };
    l.put(0x112, &[0xF, 0xF, depth_access, depth_access], true);
    l.one(0x107, if kind == Kind::Depth16 { 0x1F11 } else { 0xF00 });
    if let Kind::Blend(_) | Kind::FlushBlend = kind {
        l.one(0x100, 0x00E4_0100);
        l.one(0x101, 1 << 16 | 1 << 20 | 1 << 24 | 1 << 28);
    } else {
        l.one(0x100, 0x00E4_0000);
    }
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
    match kind {
        Kind::UnaryLogic(op) => l.one(0x102, op),
        Kind::Plain
        | Kind::CommandJump
        | Kind::Restart { .. }
        | Kind::Logic
        | Kind::Blend(_)
        | Kind::FlushBlend
        | Kind::Narrow(_)
        | Kind::Depth16 => {}
        Kind::EarlyDepthFlat(func, far, second) | Kind::EarlyDepthVertex(func, far, second) => {
            l.one(0x107, 0x1F11);
            if matches!(kind, Kind::EarlyDepthVertex(..)) {
                l.one(0x04C, 1);
            } else {
                l.put(0x04C, &[1, 0, f24(if far { 0.8125 } else { 0.1875 })], true);
            }
            l.one(0x061, func);
            l.one(0x062, 1);
            l.one(0x118, u32::from(second));
            l.one(0x06A, 0x800000);
            l.one(0x063, 1);
        }
        Kind::EarlyDepthTest2(on) => {
            l.one(0x107, 0x1F11);
            l.one(0x061, 3);
            l.one(0x062, 1);
            l.one(0x06A, 0x200000);
            l.one(0x063, 1);
            l.one(0x062, 0);
            l.one(0x118, u32::from(on));
        }
        Kind::DepthOffset(mode) => {
            l.one(0x06D, mode);
            l.put(0x04C, &[1, 0, f24(0.75)], true);
        }
        Kind::ShadowMap(mode) => {
            l.one(0x100, 0x00E4_0103);
            l.one(0x130, if mode == 1 { 0x3C00 } else { 0x8000_3C00 });
        }
        Kind::ShadowProbe(mode) => shadow_probe(&mut l, mode),
        Kind::GasProbe(mode) => gas_probe(&mut l, mode),
        Kind::GasAcc(mode) => {
            l.one(0x100, 0x00E4_0101);
            l.one(0x126, if mode == 0 { 0x100 } else { 0x0100_0100 });
        }
        Kind::LinearShadowProbe(mode) => {
            shadow_probe(&mut l, u8::from(mode >= 2));
            l.one(0x083, 2 << 28 | 1 << 20 | 3 << 1);
        }
        Kind::Procedural => proctex(&mut l),
        Kind::BorderProbe(unit, mode) => border_probe(&mut l, unit, mode),
        Kind::ExactBorder(..) => {}
        Kind::Wrap(unit, s) => {
            pica_wrap::list(&mut l, unit, s);
            return l.0;
        }
        Kind::Cube => cube(&mut l),
        Kind::Mip(_) => {
            cube(&mut l);
            l.one(0x082, 16 << 16 | 16);
            l.one(0x084, 1 << 16);
        }
        Kind::Border(_) => {
            cube(&mut l);
            l.one(0x083, 1 << 12);
        }
    }
    l.one(0x25E, 0);
    if kind == Kind::CommandJump {
        return jump_lists(l);
    }
    if let Kind::ExactBorder(unit, show_alpha) = kind {
        exact_border(&mut l, unit, show_alpha);
        l.one(0x110, 1);
        l.one(0x010, 0x1234_5678);
        return l.0;
    }
    if let Kind::Restart { fan, case } = kind {
        if case >= 5 {
            let change = (case - 5) % 4;
            let set = |l: &mut List, index: u32, color: [f32; 4]| {
                l.one(0x2C0, 0x8000_0000 | index);
                l.put(
                    0x2C1,
                    &[color[3], color[2], color[1], color[0]].map(f32::to_bits),
                    false,
                );
            };
            let green = [0.0, 1.0, 0.0, 1.0];
            set(&mut l, 0, [1.0, 0.0, 0.0, 1.0]);
            set(&mut l, 1, green);
            if change == 2 {
                l.one(0x04C, 1);
            }
            l.one(0x25E, if case >= 9 { 0 } else { 0x100 });
            l.one(0x228, 3);
            l.one(0x22A, 0);
            l.one(0x22E, 1);
            match change {
                0 => set(&mut l, 0, green),
                1 => set(&mut l, 2, green),
                2 => l.one(0x04D, f24(-0.5)),
                _ => {
                    assert_eq!(s.program.code.len(), 6);
                    l.one(0x2BA, 0x7FFF_0000 | ((d.main + 3) % 6));
                }
            }
            l.one(0x22A, 3);
            l.one(0x22E, 1);
            l.one(0x110, 1);
            l.one(0x010, 0x1234_5678);
            return l.0;
        }
        l.one(0x25E, if fan { 0x200 } else { 0x100 });
        l.one(0x040, 2);
        l.one(0x228, if case == 0 { 4 } else { 3 });
        l.one(0x22A, 0);
        l.one(0x22E, 1);
        if matches!(case, 1..=3) {
            if case != 1 {
                l.one(0x25F, if case == 2 { 0 } else { 0xA5A5_5A5A });
            }
            l.one(0x228, 1);
            l.one(0x22A, 3);
            l.one(0x22E, 1);
        }
        l.one(0x110, 1);
        l.one(0x010, 0x1234_5678);
        return l.0;
    }
    let per_draw = vertices(kind).len() as u32 / 8 / if kind == Kind::Depth16 { 2 } else { 1 };
    for n in 0..kind.draws() as u32 {
        if let Kind::Mip(lod) = kind {
            l.one(0x083, (1 - n) << 24);
            if n == 1 {
                l.one(0x084, 1 << 16 | lod);
            }
        }
        if let Kind::Border(colors) = kind {
            l.one(0x081, colors[n as usize]);
        }
        if kind == Kind::Logic {
            l.one(0x102, if n == 0 { 5 } else { 11 });
        }
        if kind == Kind::FlushBlend && n == 1 {
            l.one(0x110, 1);
            l.one(0x11C, phys(DEPTH + 0x10_0000) >> 3);
        }
        if kind == Kind::Depth16 && n == 1 {
            l.one(0x107, 0x1F41);
        }
        l.one(0x228, per_draw);
        l.one(
            0x22A,
            if kind == Kind::Depth16 {
                n * per_draw
            } else {
                0
            },
        );
        l.one(0x22E, 1);
    }
    l.one(0x110, 1);
    l.one(0x010, 0x1234_5678);
    l.0
}

const JUMP_A: u32 = 0x1000;
const JUMP_B: u32 = 0x1100;
const JUMP_BACK: u32 = 0x1200;
const JUMP_COLORS: [[u8; 3]; 4] = [[255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 0]];

fn jump_color(l: &mut List, band: u32, rgb: [u8; 3]) {
    l.one(0x0C3, u32::from_le_bytes([rgb[0], rgb[1], rgb[2], 255]));
    jump_draw(l, band);
}

fn jump_draw(l: &mut List, band: u32) {
    l.one(0x228, 6);
    l.one(0x22A, 6 * band);
    l.one(0x22E, 1);
}

fn jump_to(l: &mut List, slot: u16, dst: u32, words: &[u32], trailing: Option<[u8; 3]>) {
    assert_eq!(words.len() % 4, 0);
    l.one(0x238 + slot, words.len() as u32 / 2);
    l.one(0x23A + slot, phys(BLOB + dst) >> 3);
    if !l.0.len().is_multiple_of(4) {
        l.one(0, 0);
    }
    l.one(0x23C + slot, if slot == 0 { 1 } else { 2 });
    if let Some([r, g, b]) = trailing {
        l.one(0x0C3, u32::from_le_bytes([r, g, b, 255]));
    } else {
        l.one(0, 0);
    }
}

fn jump_lists(mut root: List) -> Vec<u32> {
    let mut end = List::default();
    jump_color(&mut end, 3, JUMP_COLORS[3]);
    end.one(0x110, 1);
    end.one(0x010, 0x1234_5678);
    let mut back = List::default();
    jump_color(&mut back, 2, JUMP_COLORS[2]);
    jump_to(&mut back, 0, JUMP_B, &end.0, None);
    let mut first = List::default();
    jump_draw(&mut first, 1);
    jump_to(&mut first, 1, JUMP_BACK, &back.0, None);
    root.put(0x0C0, &[0x000E_000E, 0, 0, 0, 0], true);
    for base in [0x0C8, 0x0D0, 0x0D8, 0x0F0, 0x0F8] {
        root.put(base, &[0x000F_000F, 0, 0, 0, 0], true);
    }
    jump_color(&mut root, 0, JUMP_COLORS[0]);
    root.one(0x23D, 0);
    jump_to(&mut root, 0, JUMP_A, &first.0, Some(JUMP_COLORS[1]));
    jump_color(&mut root, 0, [255; 3]);
    root.one(0x110, 1);
    root.one(0x010, 0x1234_5678);
    for list in [&mut root, &mut end] {
        if !list.0.len().is_multiple_of(4) {
            list.one(0, 0);
        }
    }
    let mut out = vec![root.0.len() as u32];
    out.extend(root.0);
    for (at, list) in [(JUMP_A, first), (JUMP_B, end), (JUMP_BACK, back)] {
        out.resize(1 + at as usize / 4, 0);
        out.extend(list.0);
    }
    out
}

/// The cube variant's direction at (x, y) of the triangle with w `w`.
fn cube_dir(x: f32, y: f32, w: f32) -> [f32; 3] {
    [x + 0.2, 0.8 * y + 0.1, w]
}

fn vertices(kind: Kind) -> Vec<u32> {
    if matches!(kind, Kind::Wrap(..)) {
        return pica_wrap::vertices();
    }
    let red = [1.0f32, 0.0, 0.0, 1.0];
    if let Kind::Restart { fan, case } = kind {
        if case >= 5 {
            return [
                [-1.0f32, -1.0],
                [-0.25, -1.0],
                [-1.0, 1.0],
                [0.25, -1.0],
                [1.0, -1.0],
                [1.0, 1.0],
            ]
            .into_iter()
            .flat_map(|[x, y]| [x, y, -0.5, 1.0, 1.0, 0.0, 0.0, 1.0].map(f32::to_bits))
            .collect();
        }
        let quad = [[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0], [1.0, 1.0]];
        let order = if fan { [0, 1, 3, 2] } else { [0, 1, 2, 3] };
        return order
            .into_iter()
            .flat_map(|i| {
                let [x, y] = quad[i];
                [x, y, -0.5, 1.0, 1.0, 0.0, 0.0, 1.0].map(f32::to_bits)
            })
            .collect();
    }
    if matches!(kind, Kind::CommandJump | Kind::ExactBorder(..)) {
        return (0..4)
            .flat_map(|band| {
                let x0 = band as f32 * 0.5 - 1.0;
                let x1 = x0 + 0.5;
                let quad = [[x0, -1.0], [x1, -1.0], [x0, 1.0], [x1, 1.0]];
                [0, 1, 2, 2, 1, 3].map(|i| {
                    let [x, y] = quad[i];
                    let (s, t) = match kind {
                        Kind::ExactBorder(..) => {
                            [(-0.25, 0.5), (-0.25, 0.5), (0.5, -0.25), (0.5, 0.0)][band]
                        }
                        _ => (1.0, 0.0),
                    };
                    [x, y, -0.5, 1.0, s, t, 0.0, 1.0]
                })
            })
            .flatten()
            .map(f32::to_bits)
            .collect();
    }
    if kind == Kind::Cube {
        let tris = [
            ([[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0]], CUBE_W[0]),
            ([[1.0, -1.0], [1.0, 1.0], [-1.0, 1.0]], CUBE_W[1]),
        ];
        return tris
            .iter()
            .flat_map(|&(t, w)| {
                t.into_iter().flat_map(move |[x, y]| {
                    let [dx, dy, dz] = cube_dir(x, y, w);
                    [x, y, -0.5, 1.0, dx, dy, dz, 1.0]
                })
            })
            .map(f32::to_bits)
            .collect();
    }
    if matches!(kind, Kind::ShadowProbe(3..=4)) {
        return (0..6)
            .flat_map(|face| {
                let x0 = face as f32 / 3.0 - 1.0;
                let x1 = (face + 1) as f32 / 3.0 - 1.0;
                let quad = [[x0, -1.0], [x1, -1.0], [x0, 1.0], [x1, 1.0]];
                let mut dir = [0.0f32; 3];
                dir[face / 2] = if face % 2 == 0 { 0.625 } else { -0.625 };
                [0, 1, 2, 2, 1, 3].map(|i| {
                    let [x, y] = quad[i];
                    [x, y, -0.5, 1.0, dir[0], dir[1], dir[2], 1.0]
                })
            })
            .flatten()
            .map(f32::to_bits)
            .collect();
    }
    if matches!(kind, Kind::GasAcc(_)) {
        return vertices(Kind::ShadowMap(0));
    }
    if let Kind::ShadowMap(mode) = kind {
        let mut vs = vertices(Kind::ShadowProbe(0));
        for v in vs.as_chunks_mut::<8>().0 {
            let green = if mode == 1 { 0.5 } else { 0.0 };
            v[4..].copy_from_slice(&[1.0f32, green, 0.0, 1.0].map(f32::to_bits));
        }
        return vs;
    }
    if let Kind::LinearShadowProbe(mode) = kind {
        let mut vs = vertices(Kind::ShadowProbe(0));
        for v in vs.as_chunks_mut::<8>().0 {
            let scale = if mode >= 2 { 0.625f32 } else { 1.0 };
            let s = if mode & 1 == 0 { 0.46875 } else { 0.40625 };
            v[4] = (s * scale).to_bits();
            v[5] = (0.40625 * scale).to_bits();
        }
        return vs;
    }
    if matches!(kind, Kind::GasProbe(_)) {
        return vertices(Kind::ShadowProbe(0));
    }
    if let Kind::ShadowProbe(mode) = kind {
        let quad = [[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0], [1.0, 1.0]];
        return [0, 1, 2, 2, 1, 3]
            .into_iter()
            .flat_map(|i| {
                let [x, y] = quad[i];
                let s = x * 0.25 + if mode == 1 { 0.375 } else { 0.5 };
                let q = if mode == 2 { -0.625 } else { 0.625 };
                [x, y, -0.5, 1.0, s, 0.5, q, 1.0]
            })
            .map(f32::to_bits)
            .collect();
    }
    let tri = [[-1.0f32, -1.0], [1.0, -1.0], [-1.0, 1.0]];
    if matches!(kind, Kind::DepthOffset(_)) {
        return tri
            .iter()
            .flat_map(|&[x, y]| [x * 2.0, y * 2.0, -0.5, 2.0].into_iter().chain(red))
            .map(f32::to_bits)
            .collect();
    }
    if kind == Kind::Depth16 {
        let green = [0.0f32, 1.0, 0.0, 1.0];
        return [(DEPTH_FAR, red), (DEPTH_NEAR, green)]
            .iter()
            .flat_map(|&(z, c)| {
                tri.iter()
                    .flat_map(move |&[x, y]| [x, y, -z, 1.0].into_iter().chain(c))
            })
            .map(f32::to_bits)
            .collect();
    }
    if let Kind::BorderProbe(_, mode) = kind {
        return tri
            .iter()
            .flat_map(|&[x, y]| {
                if matches!(mode, 8 | 9) {
                    let (s, t) = if mode == 8 {
                        (0.75, 0.25)
                    } else {
                        (0.25, 0.75)
                    };
                    return [x, y, -0.5, 1.0, s, t, 1.0 + x * 0.5, 1.0];
                }
                let s = match mode {
                    1 | 14 => 0.0,
                    10..=13 => 0.5,
                    7 => x * 0.5,
                    _ => x,
                };
                let t = match mode {
                    5 => y * 3.125,
                    6 | 10 | 11 | 14 => y * 100.0,
                    7 => y * 1.5625,
                    2..=4 => y * 12.5,
                    _ => 0.5,
                };
                [x, y, -0.5, 1.0, s, t, 0.0, 1.0]
            })
            .map(f32::to_bits)
            .collect();
    }
    let z = match kind {
        Kind::EarlyDepthVertex(_, true, _) => -0.8125,
        Kind::EarlyDepthVertex(_, false, _) => -0.1875,
        _ => -0.5,
    };
    let color = if kind.color_format() == 0 {
        red
    } else {
        kind.src().map(|v| f32::from(v) / 255.0)
    };
    tri.iter()
        .flat_map(|&[x, y]| [x, y, z, 1.0].into_iter().chain(color))
        .map(f32::to_bits)
        .collect()
}

/// The two depths of [`Kind::Depth16`]: one f24 step apart at 0.25 (2^-18,
/// 64 units of a 24-bit buffer), both 16384 in a 16-bit one.
const DEPTH_NEAR: f32 = 0.25;
const DEPTH_FAR: f32 = 0.25 + 1.0 / 262_144.0;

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

fn program(list: &[u32], kind: Kind) -> Vec<u8> {
    let (list, secondary) = if kind == Kind::CommandJump {
        let rest = &list[1..];
        rest.split_at(list[0] as usize)
    } else {
        (list, &[][..])
    };
    let list_bytes = 4 * list.len() as u32;
    assert!(list_bytes <= VERTS_AT, "the list fits before the vertices");
    let mut data = vec![u32::from_le_bytes(*b"srv:"), 0];
    let regs_at = DATA + 4 * data.len() as u32;
    data.extend([list_bytes.div_ceil(8), 0, phys(BLOB) >> 3, 0, 1]);
    let xfer_at = DATA + 4 * data.len() as u32;
    data.extend([
        phys(kind.color_addr()) >> 3,
        phys(FB_TOP) >> 3,
        H << 16 | W,
        H << 16 | W,
        kind.transfer_format() << 8 | 1 << 12,
        0,
        1,
        0,
    ]);
    let blob_at = DATA + 4 * data.len() as u32;
    let mut blob = list.to_vec();
    blob.resize(VERTS_AT as usize / 4, 0);
    blob.extend(vertices(kind));
    if kind == Kind::CommandJump {
        assert!(blob.len() <= JUMP_A as usize / 4);
        blob.resize(list.len() + secondary.len(), 0);
        blob[JUMP_A as usize / 4..].copy_from_slice(&secondary[JUMP_A as usize / 4 - list.len()..]);
    }
    if matches!(kind, Kind::Mip(_)) {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(std::iter::repeat_n(0xFF00_00FF, 16 * 16));
        blob.extend(std::iter::repeat_n(0x00FF_00FF, 8 * 8));
    }
    if matches!(kind, Kind::Cube | Kind::Border(_)) {
        assert!(
            blob.len() <= TEX_AT as usize / 4,
            "the vertices fit before the texture"
        );
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(cube_texels());
    }
    if matches!(kind, Kind::BorderProbe(_, _) | Kind::ExactBorder(..)) {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(probe_texels());
    }
    if matches!(kind, Kind::Wrap(..)) {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(pica_wrap::texture());
    }
    if let Kind::ShadowProbe(mode) = kind {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(shadow_texels(mode));
    }
    if let Kind::GasProbe(mode) = kind {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(std::iter::repeat_n(gas_texel(mode), 64));
    }
    if let Kind::LinearShadowProbe(mode) = kind {
        blob.resize(TEX_AT as usize / 4, 0);
        blob.extend(linear_shadow_texels(mode & 1));
    }
    if let Some(bg) = kind.background() {
        assert!(
            blob.len() <= BG_AT as usize / 4,
            "the vertices fit before the target"
        );
        blob.resize(BG_AT as usize / 4, 0);
        blob.extend(
            bg.chunks(4)
                .map(|c| u32::from_le_bytes(c.try_into().expect("4 bytes"))),
        );
    }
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

    let packed = match kind {
        Kind::ShadowMap(mode) => Some([0xFF00_0080, 0x7FFF_FFFF, 0xFF00_0040][mode as usize]),
        Kind::GasAcc(mode) => Some(GAS_ACC[usize::from(mode)]),
        Kind::LinearShadowProbe(mode) => Some(if mode & 1 == 0 {
            0x5858_5858
        } else {
            0x2D2D_2D2D
        }),
        _ => None,
    };
    if let Some(expected) = packed {
        a.mov32(8, DATA);
        a.mov32(0, kind.color_addr());
        a.mov32(1, W * H);
        a.mov32(2, expected);
        a.0.extend([
            0xE490_3004,
            0xE153_0002,
            0x1A00_0001,
            0xE251_1001,
            0x1AFF_FFFA,
            0xE588_1000,
            0xE1A0_0008,
            0xE3A0_1004,
            0xEF00_003D,
        ]);
    }

    if matches!(kind, Kind::Wrap(..)) {
        pica_wrap::dump(&mut a);
    } else {
        a.write_regs(0x40_0C00, 32, xfer_at);
        a.request(6, &[0x0005_0200, 0, 0, FB_TOP, FB_TOP, 720, 0x41, 0, 0]);
    }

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

/// Builds and runs the program of `shader` and returns the top screen's
/// RGB pixels, or `None` when a tool or device is missing.
fn draw(name: &str, shader: &str, kind: Kind) -> Option<Vec<u8>> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let picasso = tiny::picasso();
    let root = tiny::scratch(&format!("e2e-3ds-{name}"));
    let project = root.join("draw");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let src = root.join("tri.v.pica");
    let shbin = root.join("tri.shbin");
    relift_cache::write_if_changed(&src, shader.as_bytes()).expect("the shader is writable");
    let out = relift_proc::command(&picasso)
        .arg("-o")
        .arg(&shbin)
        .arg(&src)
        .output()
        .expect("picasso runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let list = command_list(
        &std::fs::read(&shbin).expect("picasso wrote the SHBIN"),
        kind,
    );
    let image = root.join("draw.3dsx");
    relift_cache::write_if_changed(&image, &program(&list, kind)).expect("the 3DSX is writable");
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
        .args(["--headless", "--debug-out", "-", "--png"])
        .arg(&png)
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let err = String::from_utf8_lossy(&out.stderr);
    if err.contains("no Vulkan device") {
        assert!(
            std::env::var_os("RELIFT_VK_REQUIRE").is_none(),
            "no Vulkan device"
        );
        relift_build::skip_test("no Vulkan device");
        return None;
    }
    assert_eq!(out.status.code(), Some(0), "{err}");
    if matches!(
        kind,
        Kind::ShadowMap(_) | Kind::GasAcc(_) | Kind::LinearShadowProbe(_)
    ) {
        assert_eq!(out.stdout, [0; 4], "{err}");
    }
    if kind == Kind::Logic && err.contains("requires logicOp") {
        assert!(
            !err.contains("Vulkan logic op 12 requires logicOp"),
            "{err}"
        );
        assert!(err.contains("Vulkan logic op 6 requires logicOp"), "{err}");
        assert!(err.contains("1 draws, 1 triangles, 1 not drawn"), "{err}");
        let reason = "3DS Vulkan logicOp pixel comparison requires logicOp";
        assert!(std::env::var_os("RELIFT_VK_REQUIRE").is_none(), "{reason}");
        relift_build::skip_optional_test(reason);
        return None;
    }
    let tris = vertices(kind).len() / 24
        * if matches!(kind, Kind::Depth16 | Kind::ExactBorder(..)) {
            1
        } else {
            kind.draws()
        };
    assert!(
        matches!(kind, Kind::CommandJump | Kind::Restart { .. })
            || err.contains(&format!(
                "{} draws, {tris} triangles, 0 not drawn",
                if matches!(kind, Kind::ShadowMap(_) | Kind::GasAcc(_)) {
                    tris
                } else {
                    kind.draws()
                }
            )),
        "{err}"
    );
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
    Some(px)
}

fn count_rgb(frame: &[u8], rgb: [u8; 3]) -> usize {
    frame
        .as_chunks::<3>()
        .0
        .iter()
        .filter(|&&p| p == rgb)
        .count()
}

/// coverage-test: 3ds/gpu pica:0x0238 pica:0x0239 pica:0x023A pica:0x023B pica:0x023C pica:0x023D
#[test]
fn primitive_restart_breaks_a_strip_or_fan_even_when_written_with_zero() {
    for fan in [false, true] {
        let render = |case| {
            draw(
                &format!("restart-{fan}-{case}"),
                SHADER,
                Kind::Restart { fan, case },
            )
        };
        let Some(whole) = render(0) else { return };
        let first = render(4).expect("first-triangle control renders");
        let painted = |frame: &[u8]| count_rgb(frame, [255, 0, 0]);
        assert!(painted(&whole) > 80_000, "uncut topology paints the screen");
        assert!(
            (45_000..51_000).contains(&painted(&first)),
            "reference paints one triangle"
        );
        let split = render(1).expect("split topology renders");
        assert!(
            split == whole,
            "split topology lost an active primitive (fan={fan})"
        );
        for case in [2, 3] {
            let restarted = render(case).expect("restarted topology renders");
            assert!(
                restarted == first,
                "restart retained a previous primitive (fan={fan}, case={case})"
            );
        }
    }
}

#[test]
fn strip_draws_after_vertex_state_changes_keep_the_two_complete_triangles() {
    for (change, name) in ["used", "unused", "depthmap", "shader"]
        .into_iter()
        .enumerate()
    {
        let case = 5 + change as u8;
        let render = |case| {
            draw(
                &format!("restart-{name}-{case}"),
                RESTART_UNIFORMS,
                Kind::Restart { fan: false, case },
            )
        };
        let Some(want) = render(case + 4) else { return };
        assert!(count_rgb(&want, [255, 0, 0]) > 15_000);
        if change == 0 || change == 3 {
            assert!(count_rgb(&want, [0, 255, 0]) > 15_000);
        } else {
            assert!(count_rgb(&want, [255, 0, 0]) > 30_000);
            assert_eq!(count_rgb(&want, [0, 255, 0]), 0);
        }
        let actual = render(case).expect("both complete strips render");
        assert!(
            actual == want,
            "{name} vertex-state change lost or joined the independent triangles"
        );
    }
}

#[test]
fn command_lists_jump_back_after_executing_the_rest_of_the_fetch_block() {
    let Some(top) = draw("command-jump", SHADER, Kind::CommandJump) else {
        return;
    };
    let samples: Vec<_> = (0..4)
        .map(|band| &top[(30 + 60 * band) * H as usize * 3..][..3])
        .collect();
    for (y, row) in top.as_chunks::<{ H as usize * 3 }>().0.iter().enumerate() {
        let expected = JUMP_COLORS[3 - y / 60];
        assert!(
            row.as_chunks::<3>().0.iter().all(|&p| p == expected),
            "jump strip {y}: expected {expected:?}, got {:?}; center samples {samples:?}",
            &row[..3]
        );
    }
}

#[test]
fn shadow_map_writes_packed_depth_or_density_only_in_front() {
    for (mode, want) in [(0, [255, 0, 0]), (1, [127, 255, 255]), (2, [255, 0, 0])] {
        let Some(top) = draw(&format!("shadow-map-{mode}"), SHADER, Kind::ShadowMap(mode)) else {
            return;
        };
        assert!(top.as_chunks::<3>().0.iter().all(|&p| p == want));
    }
}

#[test]
fn linear_shadow_filters_four_depth_comparisons_with_pica_rounding() {
    for (mode, want) in [(0, 88), (1, 45), (2, 88), (3, 45)] {
        let Some(top) = draw(
            &format!("linear-shadow-{mode}"),
            SHADER_CUBE,
            Kind::LinearShadowProbe(mode),
        ) else {
            return;
        };
        assert!(
            top.as_chunks::<3>().0.iter().all(|&p| p == [want; 3]),
            "mode {mode}"
        );
    }
}

const GAS_ACC: [u32; 3] = [0x0000_F83B, 0xF73B_F83B, 0xF73F_F83F];

#[test]
fn gas_accumulation_packs_plain_and_weighted_half_densities() {
    for (mode, want) in GAS_ACC.into_iter().enumerate() {
        let Some(top) = draw(&format!("gas-acc-{mode}"), SHADER, Kind::GasAcc(mode as u8)) else {
            return;
        };
        assert!(
            top.as_chunks::<3>()
                .0
                .iter()
                .all(|p| p == &want.to_be_bytes()[..3])
        );
    }
}

#[test]
fn gas_shading_selects_signed_density_for_rgb() {
    for (mode, want) in GAS_EXPECT.into_iter().enumerate() {
        let Some(top) = draw(
            &format!("gas-{mode}"),
            SHADER_CUBE,
            Kind::GasProbe(mode as u8),
        ) else {
            return;
        };
        assert!(
            top.as_chunks::<3>().0.iter().all(|&p| p == want),
            "mode {mode}"
        );
    }
}

#[test]
fn shadow_2d_nearest_projects_and_compares_packed_depth() {
    for (mode, low, high) in [(0, 0, 48_000), (1, 0, 60_000), (2, 48_000, 48_000)] {
        let Some(top) = draw(
            &format!("shadow-{mode}"),
            SHADER_CUBE,
            Kind::ShadowProbe(mode),
        ) else {
            return;
        };
        let pixels = top.as_chunks::<3>().0;
        let n = |v| pixels.iter().filter(|&&p| p == [v; 3]).count();
        assert_eq!((n(97), n(173), n(0)), (low, high, 96_000 - low - high));
    }
}

#[test]
fn shadow_cube_nearest_compares_against_all_six_major_axes() {
    for mode in [3, 4] {
        let Some(top) = draw(
            &format!("shadow-cube-{mode}"),
            SHADER_CUBE,
            Kind::ShadowProbe(mode),
        ) else {
            return;
        };
        let pixels = top.as_chunks::<3>().0;
        for face in 0..6 {
            let density = if face == 3 && mode == 3 {
                0
            } else {
                19 + 24 * face
            };
            let n = pixels.iter().filter(|&&p| p == [density; 3]).count();
            assert_eq!(n, 16_000, "mode {mode} face {face}");
        }
    }
}

#[test]
fn fresh_early_depth_compares_before_always_depth() {
    let Some(off) = draw("early-control", SHADER, Kind::EarlyDepthTest2(false)) else {
        return;
    };
    assert!(off.contains(&255));
    for (name, far, second) in [("early-near", false, false), ("early-far", true, true)] {
        let top = draw(name, SHADER, Kind::EarlyDepthFlat(3, far, second))
            .expect("the same renderer is available for both cases");
        let mapped = draw(
            &format!("{name}-vertex"),
            SHADER,
            Kind::EarlyDepthVertex(3, far, second),
        )
        .expect("the same renderer is available for mapped Z");
        assert!(mapped == top, "constant vertex Z differs from flat offset");
        if far {
            assert_eq!(top.len(), off.len());
            assert!(top.iter().all(|&c| c == 0));
        } else {
            assert_eq!(top, off);
        }
    }
}

#[test]
fn early_depth_test2_alone_draws_like_disabled() {
    let Some(off) = draw("earlydepth-off", SHADER, Kind::EarlyDepthTest2(false)) else {
        return;
    };
    let on = draw("earlydepth-test2", SHADER, Kind::EarlyDepthTest2(true))
        .expect("the same renderer is available for both cases");
    assert_eq!(on, off);
    let pixels = on.as_chunks::<3>().0;
    let red = pixels.iter().filter(|&&p| p == [255, 0, 0]).count();
    assert!((47_800..48_200).contains(&red), "red pixels: {red}");
}

#[test]
fn a_synthetic_3dsx_draws_a_triangle_through_the_pica200() {
    let Some(top) = draw("draw", SHADER, Kind::Plain) else {
        return;
    };
    let mut red = 0usize;
    for (i, p) in top.chunks(3).enumerate() {
        match p {
            [255, 0, 0] => red += 1,
            [0, 0, 0] => {}
            _ => panic!("pixel ({}, {}) is {p:?}", i % 400, i / 400),
        }
    }
    let half = 400 * 240 / 2;
    assert!(
        red.abs_diff(half) < half / 100,
        "{red} red pixels, about {half} expected"
    );
    let at = |x: usize, y: usize| top[3 * (400 * y + x)] == 255;
    assert!(
        at(399, 239) && !at(0, 0),
        "the triangle is the screen's bottom-right half: top-left {}, bottom-right {}",
        at(0, 0),
        at(399, 239)
    );
    let wrong = (0..400 * 240)
        .filter(|&i| {
            let (x, y) = (i % 400, i / 400);
            let want = (y as f32 + 0.5) / 240.0 + (x as f32 + 0.5) / 400.0 > 1.0;
            at(x, y) != want
        })
        .count();
    assert!(wrong < 1000, "{wrong} pixels off the bottom-right half");
}

/// A tenfold coordinate gradient gives a mip level of log2(10 * 16 / 120),
/// between zero and one half. Level zero is red and level one is green.
#[test]
fn changing_the_mipmap_filter_selects_the_nearest_level() {
    let shader = SHADER_PT.replace(
        "mov outtc0, inpos",
        "add r0, inpos, inpos\n    add r1, r0, r0\n    add r1, r1, r1\n    add outtc0, r1, r0",
    );
    let mut failures = Vec::new();
    for (label, lod, want) in [
        ("mip", 0, [255, 0, 0]),
        ("mipbias", 0x100, [0, 255, 0]),
        ("mipnegative", 0x1F00, [255, 0, 0]),
        ("mipmin", 1 << 24 | 0x1F00, [0, 255, 0]),
    ] {
        let Some(top) = draw(label, &shader, Kind::Mip(lod)) else {
            return;
        };
        let count = top.chunks(3).filter(|p| *p == want).count();
        if count.abs_diff(400 * 240 / 2) >= 200 {
            failures.push((label, count));
        }
    }
    assert!(failures.is_empty(), "{failures:?}");
}

#[test]
fn border_color_changes_without_reuploading_the_texture() {
    check_border("border", [0, u32::MAX], [255; 3]);
}

#[test]
fn arbitrary_border_color_changes_without_reuploading_the_texture() {
    check_border("customborder", [0xFF66_5544, 0xFF33_2211], [17, 34, 51]);
}

fn check_border(name: &str, colors: [u32; 2], want: [u8; 3]) {
    let Some(top) = draw(name, SHADER_PT, Kind::Border(colors)) else {
        return;
    };
    let mut border = 0usize;
    let mut red = 0usize;
    for p in top.chunks(3) {
        match p {
            p if p == want => border += 1,
            [255, 0, 0] => red += 1,
            [0, 0, 0] => {}
            _ => panic!("unexpected texture pixel {p:?}"),
        }
    }
    let tri = 400 * 240 / 2;
    assert!(
        border.abs_diff(tri * 3 / 4) < tri / 100,
        "{border} border pixels"
    );
    assert!(red.abs_diff(tri / 4) < tri / 100, "{red} red");
}

#[test]
fn texture_lod_enable_selects_bias_filters_and_clamped_levels() {
    for unit in 0..3 {
        let shader = probe_shader(unit);
        for (mode, expected) in [
            (10, [200, 0, 0]),
            (11, [0, 160, 0]),
            (12, [0, 160, 0]),
            (13, [0, 160, 0]),
            (14, [112, 24, 36]),
        ] {
            let name = format!("lod-controls-{unit}-{mode}");
            let Some(top) = draw(&name, &shader, Kind::BorderProbe(unit, mode)) else {
                return;
            };
            let pixels = top.as_chunks::<3>().0;
            let n = pixels.iter().filter(|&&p| p == expected).count();
            assert!((47_800..48_200).contains(&n), "{name}: {n}");
            assert!(pixels.iter().all(|&p| p == expected || p == [0; 3]));
        }
    }
}

#[test]
fn all_texture_units_filter_arbitrary_border_color() {
    for unit in 0..3 {
        let shader = probe_shader(unit);
        for (mode, inside) in [
            (0, [200, 0, 0]),
            (1, [112, 24, 36]),
            (2, [200, 0, 0]),
            (3, [0, 160, 0]),
            (4, [100, 80, 0]),
        ] {
            let name = format!("border-{unit}-{mode}");
            let Some(top) = draw(&name, &shader, Kind::BorderProbe(unit, mode)) else {
                return;
            };
            let pixels = top.as_chunks::<3>().0;
            let n = pixels.iter().filter(|&&p| p == inside).count();
            if mode == 1 {
                assert!(n > 47_500, "{name}: {n} mixed pixels");
            } else {
                assert!(n > 10_000, "{name}: {n} texture pixels");
                let border = pixels.iter().filter(|&&p| p == [24, 48, 72]).count();
                assert!(border > 35_000, "{name}: {border} border pixels");
            }
        }
    }
}

/// coverage-test: 3ds/gpu pica:0x0081 pica:0x0091 pica:0x0099
#[test]
fn each_texture_unit_uses_programmed_border_rgba_only_in_border_mode() {
    for unit in 0..3 {
        for show_alpha in [false, true] {
            let name = format!("exact-border-{unit}-{show_alpha}");
            let Some(top) = draw(
                &name,
                &probe_shader(unit),
                Kind::ExactBorder(unit, show_alpha),
            ) else {
                return;
            };
            for (y, row) in top.as_chunks::<{ H as usize * 3 }>().0.iter().enumerate() {
                let [r, g, b, a] = EXACT_BORDER_RGBA[3 - y / 60];
                let expected = if show_alpha { [a; 3] } else { [r, g, b] };
                assert!(
                    row.as_chunks::<3>().0.iter().all(|&p| p == expected),
                    "{name}: border strip {y}, expected {expected:?}, got {:?}",
                    &row[..3]
                );
            }
        }
    }
}

#[test]
fn mip_lod_bias_beyond_two_is_applied_without_clamping() {
    for unit in 0..3 {
        let shader = probe_shader(unit);
        for (mode, inside) in [(5, [0, 160, 0]), (6, [200, 0, 0]), (7, [100, 80, 0])] {
            let name = format!("wide-lod-{unit}-{mode}");
            let Some(top) = draw(&name, &shader, Kind::BorderProbe(unit, mode)) else {
                return;
            };
            let pixels = top.as_chunks::<3>().0;
            let n = pixels.iter().filter(|&&p| p == inside).count();
            let border = pixels.iter().filter(|&&p| p == [24, 48, 72]).count();
            assert!(n > 10_000, "{name}: {n} biased texel pixels");
            assert!(border > 35_000, "{name}: {border} border pixels");
        }
    }
}

#[test]
fn projected_texture_divides_each_coordinate_by_varying_q() {
    for mode in 8..=9 {
        let name = format!("projected-{mode}");
        let Some(top) = draw(&name, SHADER_CUBE, Kind::BorderProbe(0, mode)) else {
            return;
        };
        let pixels = top.as_chunks::<3>().0;
        let border = pixels.iter().filter(|&&p| p == [24, 48, 72]).count();
        let inside = pixels.iter().filter(|&&p| p == [200, 0, 0]).count();
        assert!(
            border.abs_diff(21_000) < 200,
            "{name}: {border} border pixels"
        );
        assert!(
            inside.abs_diff(27_000) < 200,
            "{name}: {inside} texture pixels"
        );
    }
}

#[test]
fn the_procedural_texture_colours_a_triangle() {
    let Some(top) = draw("proctex", SHADER_PT, Kind::Procedural) else {
        return;
    };
    let (mut green, mut blue) = (0usize, 0usize);
    for (i, p) in top.chunks(3).enumerate() {
        match p {
            [0, 255, 0] => green += 1,
            [0, 0, 255] => blue += 1,
            [0, 0, 0] => {}
            _ => panic!("pixel ({}, {}) is {p:?}", i % 400, i / 400),
        }
    }
    let tri = 400 * 240 / 2;
    assert!(
        (green + blue).abs_diff(tri) < tri / 100,
        "{green} green and {blue} blue pixels, about {tri} expected"
    );
    let want = tri / 16;
    assert!(
        blue.abs_diff(want) < want / 10,
        "{blue} blue pixels, about {want} expected"
    );
}
#[test]
fn a_cube_texture_shows_each_face_where_its_direction_points() {
    use relift_gpu_pica::texture::cube_face;
    let Some(top) = draw("cube", SHADER_CUBE, Kind::Cube) else {
        return;
    };
    let mut got = [0usize; 6];
    for (i, p) in top.chunks(3).enumerate() {
        match FACE_RGB.iter().position(|c| c == p) {
            Some(k) => got[k] += 1,
            None => panic!("pixel ({}, {}) is {p:?}", i % 400, i / 400),
        }
    }
    let mut want = [0usize; 6];
    for py in 0..H {
        for px in 0..W {
            let x = (px as f32 + 0.5) / W as f32 * 2.0 - 1.0;
            let y = (py as f32 + 0.5) / H as f32 * 2.0 - 1.0;
            let w = CUBE_W[usize::from(x + y >= 0.0)];
            want[cube_face(cube_dir(x, y, w)).0 as usize] += 1;
        }
    }
    let total = (W * H) as usize;
    for k in 0..6 {
        assert!(
            got[k].abs_diff(want[k]) < total / 200,
            "face {k}: {} pixels, about {} expected ({got:?} vs {want:?})",
            got[k],
            want[k]
        );
    }
}

/// The top screen pixel showing window pixel (x, y) of the target: the
/// target's top row is the screen's left column and window x = 0 its
/// bottom row.
fn screen_rgb(top: &[u8], x: u32, y: u32) -> [u8; 3] {
    let (sx, sy) = (H - 1 - y, W - 1 - x);
    let i = 3 * (400 * sy + sx) as usize;
    [top[i], top[i + 1], top[i + 2]]
}

/// What the hardware's merger stores after `draws` draws of `src` over
/// the stored pixel `dst` (in `f`), each blended at 8 bits and written
/// back at the target's precision (`merger::blend`, `framebuffer`).
fn reference(f: ColorFormat, blend: bool, draws: usize, src: [u8; 4], dst: &[u8]) -> [u8; 3] {
    use relift_gpu_pica::merger::{self, BlendEq, Merger};
    let one = BlendEq {
        op: 0,
        src: 1,
        dst: 1,
    };
    let m = Merger {
        blend: true,
        rgb: one,
        alpha: one,
        ..Merger::default()
    };
    let mut stored = dst.to_vec();
    for _ in 0..draws {
        let c = if blend {
            merger::blend(&m, src, fb::decode_color(f, &stored))
        } else {
            src
        };
        stored = fb::encode_color(f, c);
    }
    let c = fb::decode_color(f, &stored);
    [c[0], c[1], c[2]]
}

/// Checks a capture of a blend or narrow kind: under the triangle each
/// pixel is the reference's, away from it the background came back
/// unchanged.
fn check_target(kind: Kind, top: &[u8]) {
    let f = ColorFormat::from_raw(kind.color_format()).expect("a colour format");
    let bg = kind.background().expect("a background");
    let n = f.bytes();
    let mut bad = Vec::new();
    for y in 0..H {
        for x in 0..W {
            let e = edge(x, y);
            if e.abs() < 2.0 {
                continue;
            }
            let o = fb::window_offset(x, y, W, H, n);
            let stored = &bg[o..o + n];
            let want = if e < 0.0 {
                reference(
                    f,
                    matches!(kind, Kind::Blend(_) | Kind::FlushBlend),
                    kind.draws(),
                    kind.src(),
                    stored,
                )
            } else {
                let c = fb::decode_color(f, stored);
                [c[0], c[1], c[2]]
            };
            let got = screen_rgb(top, x, y);
            if got != want {
                bad.push((x, y, got, want));
            }
        }
    }
    assert!(
        bad.is_empty(),
        "{} pixels differ from the hardware's {f:?} result, first (x, y, got, want): {:?}",
        bad.len(),
        &bad[..bad.len().min(8)]
    );
}

#[test]
fn unary_logic_ops_use_the_exact_raster_footprint() {
    let Some(reference) = draw("logic-ref", SHADER, Kind::Plain) else {
        return;
    };
    assert!(reference.contains(&255));
    for (op, rgb) in [(7, [218, 169, 108]), (4, [255; 3]), (5, [0, 255, 255])] {
        let frame = draw(&format!("logic-{op}"), SHADER, Kind::UnaryLogic(op))
            .expect("the same renderer is available for logic operations");
        for (i, (src, got)) in reference
            .as_chunks::<3>()
            .0
            .iter()
            .zip(frame.as_chunks::<3>().0)
            .enumerate()
        {
            let want = match *src {
                [255, 0, 0] => rgb,
                [0, 0, 0] => [37, 86, 147],
                _ => panic!("unexpected reference at {i}: {src:?}"),
            };
            assert_eq!(*got, want, "op {op}, pixel {i}");
        }
    }
}

#[test]
fn logic_ops_invert_and_xor_the_same_triangle() {
    let Some(top) = draw("logic", SHADER, Kind::Logic) else {
        return;
    };
    for y in 0..H {
        for x in 0..W {
            if edge(x, y).abs() >= 2.0 {
                let want = if covered(x, y) { [255; 3] } else { [0; 3] };
                assert_eq!(screen_rgb(&top, x, y), want, "pixel ({x}, {y})");
            }
        }
    }
}

#[test]
fn framebuffer_flush_publishes_colour_to_another_target_in_the_same_list() {
    let Some(top) = draw("flush", SHADER, Kind::FlushBlend) else {
        return;
    };
    check_target(Kind::FlushBlend, &top);
}

#[test]
fn blending_into_an_rgba4_target_keeps_its_precision_between_draws() {
    let Some(top) = draw("blend4", SHADER, Kind::Blend(RGBA4)) else {
        return;
    };
    check_target(Kind::Blend(RGBA4), &top);
}

#[test]
fn blending_into_an_rgb565_target_keeps_its_precision_between_draws() {
    let Some(top) = draw("blend565", SHADER, Kind::Blend(RGB565)) else {
        return;
    };
    check_target(Kind::Blend(RGB565), &top);
}

#[test]
fn an_unblended_draw_into_an_rgba4_target_truncates_to_4_bits() {
    let Some(top) = draw("narrow4", SHADER, Kind::Narrow(RGBA4)) else {
        return;
    };
    check_target(Kind::Narrow(RGBA4), &top);
}

/// At clip w=2, a constant transformed depth of 0.75 lies inside the
/// Z range but becomes 1.5 with W buffering and clips the triangle.
#[test]
fn w_buffering_scales_the_depth_offset() {
    for (name, mode) in [("zoffset", 1), ("woffset", 0)] {
        let Some(top) = draw(name, SHADER, Kind::DepthOffset(mode)) else {
            return;
        };
        let red = top.chunks(3).filter(|p| *p == [255, 0, 0]).count();
        if mode == 1 {
            assert!(red.abs_diff(400 * 240 / 2) < 200, "{red} red pixels");
        } else {
            assert_eq!(red, 0, "W-buffered triangle was not clipped");
        }
    }
}

#[test]
fn a_d16_depth_buffer_tests_at_16_bits() {
    let Some(top) = draw("depth16", SHADER, Kind::Depth16) else {
        return;
    };
    let (mut red, mut green, mut inside) = (0usize, 0usize, 0usize);
    for y in 0..H {
        for x in 0..W {
            if edge(x, y) < -2.0 {
                inside += 1;
                match screen_rgb(&top, x, y) {
                    [255, 0, 0] => red += 1,
                    [0, 255, 0] => green += 1,
                    p => panic!("pixel ({x}, {y}) is {p:?}"),
                }
            }
        }
    }
    assert_eq!(
        (red, green),
        (inside, 0),
        "the nearer draw is equal at 16 bits and fails the less-than test"
    );
}
