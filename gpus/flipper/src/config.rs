//! The configuration of a draw that decides the generated programs (the
//! shader key): which vertex attributes come in, the lighting channels'
//! modes, the texture coordinate generators, the TEV stages' selects and
//! operations. Values that are only data (colours, matrices, constants)
//! are not part of it: the programs read them from the register files.
//!
//! Register layouts from YAGCD and libogc's `gx.h` (zlib); facts only.

use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;

use crate::state::State;
use crate::{CP_VAT_A, CP_VCD_LO};

/// A configuration the generator does not draw yet, named, so the guest
/// stops with a report instead of drawing wrong.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unsupported(pub String);

impl core::fmt::Display for Unsupported {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "not drawn yet: {}", self.0)
    }
}

/// A lighting channel's mode (XF 0x100E to 0x1011).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Channel {
    /// The material comes from the vertex colour (else the register).
    pub mat_vertex: bool,
    /// Lighting is on.
    pub lit: bool,
    /// The lights it sums, bit n for light n.
    pub lights: u8,
    /// The ambient comes from the vertex colour (else the register).
    pub amb_vertex: bool,
    /// The diffuse function: 0 none (1.0), 1 signed, 2 clamped.
    pub diffuse: u8,
    /// The attenuation: 0 none, 1 specular, 2 spotlight and distance.
    pub attn: u8,
}

impl Channel {
    fn of(v: u32) -> Result<Channel, Unsupported> {
        // Bit 9 enables the attenuation, bit 10 picks the spotlight and
        // distance function (clear: the specular one).
        let attn = match (v >> 9 & 1 != 0, v >> 10 & 1 != 0) {
            (false, _) => 0,
            (true, false) => 1,
            (true, true) => 2,
        };
        Ok(Channel {
            mat_vertex: v & 1 != 0,
            lit: v >> 1 & 1 != 0,
            lights: ((v >> 2 & 0xF) | (v >> 11 & 0xF) << 4) as u8,
            amb_vertex: v >> 6 & 1 != 0,
            diffuse: (v >> 7 & 3) as u8,
            attn,
        })
    }
}

/// A texture coordinate generator (XF 0x1040 + n).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct TexGen {
    /// The kind: 0 regular, 1 emboss, 2 and 3 the colour of channel 0
    /// and 1 (s and t from its red and green).
    pub kind: u8,
    /// The post-transform matrix (XF 0x1050 + n: bits 0-5), when dual
    /// texture transforms are on (XF 0x1012).
    pub post: Option<u8>,
    /// Normalize the transformed coordinate before the post matrix
    /// (XF 0x1050 + n bit 8).
    pub normalize: bool,
    /// Three rows of the matrix (STQ) or two (ST).
    pub stq: bool,
    /// The input is (A, B, C, 1) rather than (A, B, 1, 1).
    pub abc1: bool,
    /// Regular source row: 0 position, 1 normal, 3/4 binormal/tangent,
    /// 5 to 12 texture coordinates. For emboss, the prior texgen instead.
    pub source: u8,
    /// Light selected for emboss (zero for other kinds).
    pub emboss_light: u8,
}

/// An indirect lookup (RAS1_IREF and RAS1_SS0/1), before the TEV stages.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct IndirectMap {
    /// Texture unit.
    pub texmap: u8,
    /// Resolved generator.
    pub texcoord: u8,
    /// Arithmetic right shift for each axis.
    pub scale: [u8; 2],
}

/// The coordinate and bump operations of a TEV stage (IND_CMD).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Indirect {
    /// Indirect lookup index.
    pub lookup: u8,
    /// Component precision: 8, 5, 4 or 3 bits.
    pub format: u8,
    /// S, T and U bias enables.
    pub bias: u8,
    /// Zero or the one-based component to route to raster alpha bump.
    pub bump: u8,
    /// Zero or the one-based index of the matrix and its exponent.
    pub matrix: u8,
    /// 0: two rows of coefficients, 1/2: scale by S/T.
    pub mode: u8,
    /// Per axis: unchanged, 256 through 16 texels, or zero.
    pub wrap: [u8; 2],
    /// Use unmodified coordinates for LOD.
    pub original_lod: bool,
    /// Accumulate the preceding TEV stage's result.
    pub add_prev: bool,
}

impl Indirect {
    fn decode(v: u32) -> Self {
        Self {
            lookup: (v & 3) as u8,
            format: [8, 5, 4, 3][(v >> 2 & 3) as usize],
            bias: (v >> 4 & 7) as u8,
            bump: (v >> 7 & 3) as u8,
            matrix: (v >> 9 & 3) as u8,
            mode: (v >> 11 & 3) as u8,
            wrap: [(v >> 13 & 7) as u8, (v >> 16 & 7) as u8],
            original_lod: v & (1 << 19) != 0,
            add_prev: v & (1 << 20) != 0,
        }
    }

    pub(crate) fn modifies_coords(self) -> bool {
        self.matrix != 0 || self.wrap != [0, 0] || self.add_prev
    }
}

/// One TEV stage's combiner.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Stage {
    /// Coordinate calculation, even if this stage does not sample directly.
    pub indirect: Indirect,
    /// The texture map, or none.
    pub texmap: Option<u8>,
    /// The texture coordinate it reads.
    pub texcoord: u8,
    /// TREF channel: 0/1 colour with alpha, 5 bump, 6 normalized bump, 7 zero.
    pub channel: u8,
    /// Colour inputs a, b, c, d (0 to 15) and the alpha ones (0 to 7).
    pub color: Combiner,
    /// The alpha combiner.
    pub alpha: Combiner,
    /// The swap tables of the rasterized and the texture colour.
    pub ras_swap: u8,
    /// The texture colour's swap table.
    pub tex_swap: u8,
    /// The constant colour and alpha selects (KSEL).
    pub kcsel: u8,
    /// The constant alpha select.
    pub kasel: u8,
}

/// A combiner: `d op lerp(a, b, c)`, biased, scaled, clamped, into `dest`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Combiner {
    /// The four inputs.
    pub abcd: [u8; 4],
    /// 0 none, 1 +0.5, 2 -0.5, 3 the compare mode (then `sub` is the
    /// equality test and `scale` the compared width: 0 R8, 1 GR16, 2
    /// BGR24, 3 each channel).
    pub bias: u8,
    /// Subtract instead of add (in the compare mode: test equal, else
    /// greater than).
    pub sub: bool,
    /// Clamp to 0..255 (else -1024..1023).
    pub clamp: bool,
    /// 0 x1, 1 x2, 2 x4, 3 x0.5.
    pub scale: u8,
    /// 0 PREV, 1 to 3 the registers.
    pub dest: u8,
}

impl Combiner {
    fn color(v: u32) -> Combiner {
        Combiner {
            abcd: [
                (v >> 12 & 0xF) as u8,
                (v >> 8 & 0xF) as u8,
                (v >> 4 & 0xF) as u8,
                (v & 0xF) as u8,
            ],
            bias: (v >> 16 & 3) as u8,
            sub: v >> 18 & 1 != 0,
            clamp: v >> 19 & 1 != 0,
            scale: (v >> 20 & 3) as u8,
            dest: (v >> 22 & 3) as u8,
        }
    }

    fn alpha(v: u32) -> Combiner {
        Combiner {
            abcd: [
                (v >> 13 & 7) as u8,
                (v >> 10 & 7) as u8,
                (v >> 7 & 7) as u8,
                (v >> 4 & 7) as u8,
            ],
            ..Combiner::color(v)
        }
    }
}

/// The key of a draw's programs.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Config {
    /// The vertex descriptor's low and high words and the format's three
    /// attribute table words: which inputs exist and how many components.
    pub vcd: [u32; 2],
    /// The format's attribute table words.
    pub vat: [u32; 3],
    /// The colour and alpha modes of channels 0 and 1.
    pub channels: Vec<(Channel, Channel)>,
    /// The texture coordinate generators.
    pub texgens: Vec<TexGen>,
    /// Indirect samples, indexed by IND_CMD.
    pub indirect: Vec<IndirectMap>,
    /// The TEV stages.
    pub stages: Vec<Stage>,
    /// The swap tables: four entries, each R, G, B, A sources.
    pub swaps: [[u8; 4]; 4],
    /// Alpha compare: the two ops (0 never to 7 always) and the logic op.
    pub alpha_test: (u8, u8, u8),
    /// Z texture: format (0 A, 1 AR, 2 RGB) and whether to add the plane depth.
    pub z_texture: Option<(u8, bool)>,
    /// Orthographic projection (XF 0x1026), else perspective.
    pub ortho: bool,
    /// Fog: its type (2 linear, 4 exponential, 5 squared exponential, 6
    /// and 7 their reverses) and whether its depth is orthographic.
    pub fog: Option<(u8, bool)>,
    /// Adjust eye-space depth by horizontal distance and the BP range table.
    pub fog_range: bool,
}

/// GX BP registers.
const BP_GENMODE: usize = 0x00;
const BP_TREF0: usize = 0x28;
const BP_TEV_COLOR0: usize = 0xC0;
const BP_ALPHA_COMPARE: usize = 0xF3;
const BP_KSEL0: usize = 0xF6;
const BP_FOG_TYPE: usize = 0xF1;
const BP_IND_CMD0: usize = 0x10;

/// TREF and IREF select coordinate zero for an absent generator. Without
/// any generators the sample is black (Dolphin SW Tev.cpp:414-465).
fn resolve_coord(selector: u32, ntex: usize) -> Option<u8> {
    (ntex != 0).then_some(if (selector as usize) < ntex {
        selector as u8
    } else {
        0
    })
}

#[cfg(test)]
std::thread_local! { pub(crate) static BUILDS: std::cell::Cell<usize> = const { std::cell::Cell::new(0) }; }

impl Config {
    /// Both the host and shader must see indirect-only bindings.
    pub(crate) fn maps(&self) -> impl Iterator<Item = u8> + '_ {
        self.stages
            .iter()
            .filter_map(|s| s.texmap)
            .chain(self.indirect.iter().map(|s| s.texmap))
    }

    /// The configuration of a draw of format `vat` with `st`.
    pub fn of(st: &State, vat: u8) -> Result<Config, Unsupported> {
        #[cfg(test)]
        BUILDS.set(BUILDS.get() + 1);
        let genmode = st.bp[BP_GENMODE];
        let ntex = (genmode & 0xF) as usize;
        let nchan = (genmode >> 4 & 7) as usize;
        let nstages = (genmode >> 10 & 0xF) as usize + 1;
        let nind = (genmode >> 16 & 7) as usize;
        if nind > 4 {
            return Err(Unsupported(format!("{nind} indirect texture stages")));
        }
        let mut indirect = Vec::new();
        for index in 0..nind {
            let order = st.bp[0x27] >> (6 * index);
            let scale = st.bp[0x25 + index / 2] >> (8 * (index % 2));
            if let Some(texcoord) = resolve_coord(order >> 3 & 7, ntex) {
                indirect.push(IndirectMap {
                    texmap: (order & 7) as u8,
                    texcoord,
                    scale: [(scale & 15) as u8, (scale >> 4 & 15) as u8],
                });
            }
        }
        if st.xf(0x1009) as usize != nchan || st.xf(0x103F) as usize != ntex {
            return Err(Unsupported(format!(
                "XF and BP disagree on channels ({} {nchan}) or texgens ({} {ntex})",
                st.xf(0x1009),
                st.xf(0x103F)
            )));
        }
        let mut channels = Vec::new();
        for c in 0..nchan.min(2) {
            channels.push((
                Channel::of(st.xf(0x100E + c as u16))?,
                Channel::of(st.xf(0x1010 + c as u16))?,
            ));
        }
        let mut texgens = Vec::new();
        for t in 0..ntex {
            let v = st.xf(0x1040 + t as u16);
            let kind = (v >> 4 & 7) as u8;
            let source = if kind == 1 {
                let prior = (v >> 12 & 7) as u8;
                if usize::from(prior) >= t {
                    return Err(Unsupported(format!(
                        "emboss texgen {t} needs an earlier texgen, got {prior}"
                    )));
                }
                prior
            } else {
                (v >> 7 & 0x1F) as u8
            };
            if kind > 3 {
                return Err(Unsupported(format!("texgen {t} of kind {kind}")));
            }
            let dual = st.xf(0x1012) & 1 != 0;
            let d = st.xf(0x1050 + t as u16);
            texgens.push(TexGen {
                kind,
                post: dual.then_some((d & 0x3F) as u8),
                normalize: dual && d >> 8 & 1 != 0,
                stq: v >> 1 & 1 != 0,
                abc1: v >> 2 & 1 != 0,
                source,
                emboss_light: if kind == 1 { (v >> 15 & 7) as u8 } else { 0 },
            });
        }
        let mut stages = Vec::new();
        for s in 0..nstages {
            let tref = st.bp[BP_TREF0 + s / 2] >> (12 * (s % 2)) & 0xFFF;
            let cv = st.bp[BP_TEV_COLOR0 + 2 * s];
            let av = st.bp[BP_TEV_COLOR0 + 2 * s + 1];
            let ksel = st.bp[BP_KSEL0 + s / 2] >> (10 * (s % 2));
            let coord = resolve_coord(tref >> 3 & 7, ntex);
            stages.push(Stage {
                indirect: Indirect::decode(st.bp[BP_IND_CMD0 + s]),
                texmap: (coord.is_some() && tref >> 6 & 1 != 0).then_some((tref & 7) as u8),
                texcoord: coord.unwrap_or(0),
                channel: (tref >> 7 & 7) as u8,
                color: Combiner::color(cv),
                alpha: Combiner::alpha(av),
                ras_swap: (av & 3) as u8,
                tex_swap: (av >> 2 & 3) as u8,
                kcsel: ((ksel >> 4) & 0x1F) as u8,
                kasel: ((ksel >> 9) & 0x1F) as u8,
            });
        }
        let mut swaps = [[0u8; 4]; 4];
        for (t, sw) in swaps.iter_mut().enumerate() {
            let lo = st.bp[BP_KSEL0 + 2 * t];
            let hi = st.bp[BP_KSEL0 + 2 * t + 1];
            *sw = [
                (lo & 3) as u8,
                (lo >> 2 & 3) as u8,
                (hi & 3) as u8,
                (hi >> 2 & 3) as u8,
            ];
        }
        let fog = match st.bp[BP_FOG_TYPE] >> 21 & 7 {
            0 => None,
            t @ (2 | 4..=7) => Some((t as u8, st.bp[BP_FOG_TYPE] >> 20 & 1 != 0)),
            t => return Err(Unsupported(format!("fog type {t}"))),
        };
        let mode = st.bp[0xF5] & 15;
        let z_texture = match (mode >> 2, mode & 3) {
            (0, _) => None,
            (op @ 1..=2, fmt @ 0..=2) => Some((fmt as u8, op == 1)),
            _ => return Err(Unsupported(format!("Z texture mode {mode:#x}"))),
        };
        let ac = st.bp[BP_ALPHA_COMPARE];
        let v = (vat & 7) as usize;
        Ok(Config {
            vcd: [st.cp[CP_VCD_LO as usize], st.cp[CP_VCD_LO as usize + 0x10]],
            vat: [
                st.cp[CP_VAT_A as usize + v],
                st.cp[CP_VAT_A as usize + 0x10 + v],
                st.cp[CP_VAT_A as usize + 0x20 + v],
            ],
            channels,
            texgens,
            indirect,
            stages,
            swaps,
            alpha_test: (
                (ac >> 16 & 7) as u8,
                (ac >> 19 & 7) as u8,
                (ac >> 22 & 3) as u8,
            ),
            z_texture,
            ortho: st.xf(0x1026) & 1 != 0,
            fog,
            fog_range: fog.is_some() && st.bp[0xE8] & (1 << 10) != 0,
        })
    }
}
