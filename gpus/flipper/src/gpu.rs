//! The GPU front end: the command stream in, events out. Each draw becomes
//! its programs (generated once per [`Config`], by key), its vertices as
//! triangle, line or point lists of floats, the register buffer, its
//! texture maps decoded to RGBA8, the viewport and the scissor box; an EFB
//! copy (BP 0x52) and a finish (BP 0x45, PE_DONE) are events of their own.
//!
//! Register layouts from YAGCD (chapter 5, the BP registers) and libogc's
//! `gx.h` (zlib), facts only.

use alloc::{boxed::Box, format, sync::Arc, vec, vec::Vec};
use core::hash::{Hash, Hasher};

#[cfg(feature = "std")]
type CacheState = std::hash::RandomState;
#[cfg(not(feature = "std"))]
type CacheState = core::hash::BuildHasherDefault<siphasher::sip::SipHasher13>;
type HashMap<K, V> = hashbrown::HashMap<K, V, CacheState>;

use crate::config::{Config, Unsupported};
use crate::texture::TexMap;
use crate::vertex::{self, Topology};
use crate::{Command, Decoder, Error, State, setup, shader};

/// A draw's two programs and their key.
#[derive(Debug)]
pub struct Programs {
    /// Equal keys, byte-equal programs.
    pub key: u64,
    /// The vertex program's SPIR-V.
    pub vert: Vec<u32>,
    /// The fragment program's SPIR-V.
    pub frag: Vec<u32>,
}

/// A texture map a draw samples, decoded.
#[derive(Clone, Debug)]
pub struct Map {
    /// The registers.
    pub map: TexMap,
    /// [`TexMap::id`] of its contents.
    pub id: u64,
    /// The levels' RGBA8 texels back to back, each top row first.
    pub rgba: Arc<Vec<u8>>,
    /// Levels held in `rgba`.
    pub levels: u8,
}

/// One draw, ready for a host renderer.
#[derive(Debug)]
pub struct Draw {
    /// The programs.
    pub programs: Arc<Programs>,
    /// What the vertices make: always triangles (lines and points are
    /// set up as triangles, [`setup`]).
    pub topology: Topology,
    /// [`shader::VERTEX_FLOATS`] floats a vertex, three a triangle, as
    /// [`setup::Setup::vertices`].
    pub vertices: Vec<f32>,
    /// The register buffer ([`State::regs_words`]), then the triangles'
    /// records
    /// ([`setup::Setup::records`]).
    pub regs: Vec<u32>,
    /// The maps the programs sample, by map number.
    pub maps: [Option<Map>; 8],
    /// [`setup::VIEWPORT`] (the set-up vertices are in EFB pixels; see
    /// [`viewport`] for the guest's).
    pub viewport: [f32; 6],
    /// See [`scissor`].
    pub scissor: [u32; 4],
}

/// An EFB copy (BP 0x52).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Copy {
    /// The destination's physical address (BP 0x4B shifted back).
    pub dest: u32,
    /// To a texture (BP 0x52 bit 14 clear), else to the XFB.
    pub to_texture: bool,
    /// The EFB source rectangle: x, y, width, height (BP 0x49, 0x4A).
    pub src: [u32; 4],
    /// Clear the colour after the copy (bit 11 and PE_CMODE0's colour
    /// update).
    pub clear_color: bool,
    /// Clear the alpha (bit 11, alpha update, and an EFB format with
    /// alpha: PE_CONTROL format 1, RGBA6_Z24).
    pub clear_alpha: bool,
    /// Clear the depth (bit 11 and PE_ZMODE's update).
    pub clear_z: bool,
    /// The clear colour, R in the top byte then G, B, A (BP 0x4F holds A
    /// and R, 0x50 G and B).
    pub clear_rgba: u32,
    /// The clear depth, 24 bits (BP 0x51).
    pub clear_z_value: u32,
    /// Copies to the XFB so far, this one included.
    pub frame: u64,
    /// The EFB's pixel format (PE_CONTROL, BP 0x43 bits 0-2): how its
    /// colour words are packed.
    pub pixel_format: u32,
    /// Output pitch in bytes (BP 0x4D).
    pub stride: u32,
    /// Copy format with its high bit rotated back into place.
    pub format: u32,
    /// Read Z instead of colour.
    pub depth: u32,
    /// Intensity conversion enabled by both PE_COPY bits.
    pub intensity: u32,
    /// Box filter two by two.
    pub half_scale: u32,
    /// Combined weights of the previous, current and next rows, in 64ths.
    pub filter: [u32; 3],
    /// Top and bottom clamp bits.
    pub clamp: u32,
    /// Gamma selector.
    pub gamma: u32,
    /// Vertical scale register in 8.8 fixed point.
    pub y_scale: u32,
    /// Use reciprocal vertical scale.
    pub invert: u32,
    /// Frame-to-field selector.
    pub field: u32,
    /// PE_CONTROL including the depth compression mode.
    pub pe_control: u32,
    /// GEN_MODE including multisampling.
    pub gen_mode: u32,
}

/// What the stream makes, in stream order.
#[derive(Debug)]
pub enum Event<'a> {
    /// A draw.
    Draw(&'a Draw),
    /// An EFB copy.
    Copy(Copy),
    /// PE_TOKEN: latch the low halfword, optionally requesting an interrupt.
    Token { value: u16, interrupt: bool },
    /// PE_DONE: the stream reached a finish.
    Finish,
    /// A PE feedback register write (BP address and post-mask value).
    Feedback(u8, u32),
}

/// Why a write did not go as sent: the stream could not be decoded (the
/// rest of that write is dropped), or a draw was not drawn.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Fault {
    /// A decode error.
    Stream(Error),
    /// A draw skipped, with what it needs.
    Draw(Unsupported),
}

impl core::fmt::Display for Fault {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            Fault::Stream(e) => write!(f, "stream: {e}"),
            Fault::Draw(u) => write!(f, "draw skipped, {u}"),
        }
    }
}

/// The viewport in EFB pixels, from XF 0x101A to 0x101E and the scissor
/// offset (BP 0x59): x and y of where clip (-1, +1) lands (the top left of
/// the usual viewport), the width, the height downwards (clip y = -1 at
/// y + height), then the depth range 0 to 1. A host flips it into a
/// negative-height Vulkan viewport (y + height, -height). The vertex
/// program already applies XF's own depth range (0x101C, 0x101F).
pub fn viewport(st: &State) -> [f32; 6] {
    let f = |a: u16| f32::from_bits(st.xf(a));
    let off = st.bp[0x59];
    let (xo, yo) = (((off & 0x3FF) * 2) as f32, ((off >> 10 & 0x3FF) * 2) as f32);
    let (sx, sy, ox, oy) = (f(0x101A), f(0x101B), f(0x101D), f(0x101E));
    [ox - xo - sx, oy - yo + sy, 2.0 * sx, -2.0 * sy, 0.0, 1.0]
}

/// The scissor box in EFB pixels, x0 y0 x1 y1 with the ends exclusive
/// (BP 0x20, 0x21 hold the inclusive corners plus 342; BP 0x59 the
/// offset plus 342, halved).
pub fn scissor(st: &State) -> [u32; 4] {
    let (tl, br, off) = (st.bp[0x20], st.bp[0x21], st.bp[0x59]);
    let (xo, yo) = ((off & 0x3FF) as i32 * 2, (off >> 10 & 0x3FF) as i32 * 2);
    let c = |v: u32, o: i32, add: i32| ((v & 0x7FF) as i32 - o + add).clamp(0, 1024) as u32;
    [
        c(tl >> 12, xo, 0),
        c(tl, yo, 0),
        c(br >> 12, xo, 1),
        c(br, yo, 1),
    ]
}

/// The copy BP 0x52 = `v` starts, with the state it reads.
pub fn copy(st: &State, v: u32, frame: u64) -> Copy {
    let bp = &st.bp;
    let tap = |i: u32| (bp[0x53 + (i / 4) as usize] >> (6 * (i % 4))) & 63;
    let clear = v >> 11 & 1 != 0;
    let (ar, gb) = (bp[0x4F], bp[0x50]);
    Copy {
        dest: (bp[0x4B] & 0xFF_FFFF) << 5,
        to_texture: v >> 14 & 1 == 0,
        src: [
            bp[0x49] & 0x3FF,
            bp[0x49] >> 10 & 0x3FF,
            (bp[0x4A] & 0x3FF) + 1,
            (bp[0x4A] >> 10 & 0x3FF) + 1,
        ],
        clear_color: clear && bp[0x41] >> 3 & 1 != 0,
        clear_alpha: clear && bp[0x41] >> 4 & 1 != 0 && bp[0x43] & 7 == 1,
        clear_z: clear && bp[0x40] >> 4 & 1 != 0,
        clear_rgba: (ar & 0xFF) << 24
            | (gb >> 8 & 0xFF) << 16
            | (gb & 0xFF) << 8
            | (ar >> 8 & 0xFF),
        clear_z_value: bp[0x51] & 0xFF_FFFF,
        frame,
        pixel_format: bp[0x43] & 7,
        stride: (bp[0x4d] & 0x3ff) << 5,
        format: (v >> 4 & 7) | (v & 8),
        depth: u32::from(bp[0x43] & 7 == 3),
        intensity: u32::from(v >> 15 & 3 == 3),
        half_scale: v >> 9 & 1,
        filter: [tap(0) + tap(1), tap(2) + tap(3) + tap(4), tap(5) + tap(6)],
        clamp: v & 3,
        gamma: v >> 7 & 3,
        y_scale: bp[0x4e] & 0x1ff,
        invert: v >> 10 & 1,
        field: v >> 12 & 3,
        pe_control: bp[0x43],
        gen_mode: bp[0],
    }
}

/// Main memory as the GPU reads it, by physical address (a cached or
/// uncached virtual address works too).
pub trait Memory {
    /// The bytes from `addr` to the end of the memory holding it; empty
    /// outside memory.
    fn tail(&self, addr: u32) -> &[u8];
}

/// A GameCube's memory, or a Wii's MEM1 alone: physical addresses from 0.
impl Memory for [u8] {
    fn tail(&self, addr: u32) -> &[u8] {
        self.get((addr & 0x3FFF_FFFF) as usize..).unwrap_or(&[])
    }
}

impl<const N: usize> Memory for [u8; N] {
    fn tail(&self, addr: u32) -> &[u8] {
        self.as_slice().tail(addr)
    }
}

impl Memory for Vec<u8> {
    fn tail(&self, addr: u32) -> &[u8] {
        self.as_slice().tail(addr)
    }
}

/// The physical address of a Wii's MEM2.
pub const MEM2: u32 = 0x1000_0000;

/// A Wii's memory: MEM1 from physical 0, MEM2 from [`MEM2`]. Wii games keep
/// display lists, arrays, palettes and textures in either.
#[derive(Clone, Copy)]
pub struct Ram<'a> {
    pub mem1: &'a [u8],
    pub mem2: &'a [u8],
}

impl Memory for Ram<'_> {
    fn tail(&self, addr: u32) -> &[u8] {
        let a = addr & 0x3FFF_FFFF;
        match a.checked_sub(MEM2) {
            Some(off) => self.mem2.get(off as usize..).unwrap_or(&[]),
            None => self.mem1.tail(a),
        }
    }
}

/// `n` bytes of main memory at `addr`; zeros past the end of the memory
/// holding it.
pub fn read<R: Memory + ?Sized>(mem: &R, addr: u32, n: usize) -> Vec<u8> {
    let mut out = vec![0u8; n];
    let t = mem.tail(addr);
    let k = n.min(t.len());
    out[..k].copy_from_slice(&t[..k]);
    out
}

/// The front end: the decoder, the register files, the programs made so
/// far and the textures decoded so far.
pub struct Gpu {
    dec: Decoder,
    config: DrawConfig,
    loader: vertex::Loader,
    depth: setup::DepthPlane,
    normal: [f32; 3],
    st: State,
    pe: shader::Pe,
    programs: ProgramCache,
    textures: Textures,
    frame: u64,
}

/// The textures decoded so far, by [`TexMap::id`], and per texture map the
/// last one sampled with a copy of the bytes it was decoded from.
#[derive(Default)]
struct Textures {
    by_id: HashMap<u64, Arc<Vec<u8>>>,
    last: [Option<Last>; 8],
    /// Image and palette bytes hashed for ids so far.
    hashed: u64,
    /// Image bytes compared with a map's last ones so far.
    compared: u64,
    /// The host's write stamps of main memory ([`Gpu::set_stamps`]).
    stamps: Option<Stamps>,
}

/// A source of write stamps: for a physical range of main memory, a value that
/// changes whenever a byte of it is written, and stays the same otherwise
/// (the runtime's rl_wstamp_arm, which also starts watching the range).
pub type Stamps = Box<dyn FnMut(u32, usize) -> u64 + Send>;

/// A RAM write stamp and a manual residency snapshot are different domains,
/// even if their numeric generations happen to agree.
#[derive(Clone, Copy, PartialEq, Eq)]
enum ImageStamp {
    Ram(u64),
    Tmem([usize; 2], [u64; 2]),
}

/// The last texture a map sampled: its registers, palette and image bytes as
/// they were, and what they decoded to.
struct Last {
    map: TexMap,
    pal: Vec<u8>,
    bytes: Vec<u8>,
    /// The image range's write stamp when `bytes` were read, if the host gives stamps.
    stamp: Option<ImageStamp>,
    id: u64,
    rgba: Arc<Vec<u8>>,
}

/// `n` bytes of `mem` at `addr` (as [`read`]) without a copy when they are
/// all inside it.
pub(crate) fn view<R: Memory + ?Sized>(
    mem: &R,
    addr: u32,
    n: usize,
) -> alloc::borrow::Cow<'_, [u8]> {
    match mem.tail(addr).get(..n) {
        Some(b) => alloc::borrow::Cow::Borrowed(b),
        None => alloc::borrow::Cow::Owned(read(mem, addr, n)),
    }
}

impl Default for Gpu {
    fn default() -> Gpu {
        Gpu {
            dec: Decoder::default(),
            config: DrawConfig::default(),
            loader: vertex::Loader::default(),
            depth: setup::DepthPlane::default(),
            normal: [0.0; 3],
            st: State::default(),
            pe: shader::Pe::Interlock,
            programs: ProgramCache::default(),
            textures: Textures::default(),
            frame: 0,
        }
    }
}

/// Decoded textures kept before the cache starts over.
const TEXTURES_KEPT: usize = 256;

#[derive(Default)]
struct ProgramCache {
    by_config: HashMap<Config, Result<Arc<Programs>, Unsupported>>,
    // Adjacent draws often change only register data (e.g. matrices).
    // Full equality also covers register writes inside display lists.
    last: Option<(Config, Arc<Programs>)>,
    #[cfg(test)]
    lookups: usize,
}

impl ProgramCache {
    fn get(&mut self, c: &Config, pe: shader::Pe) -> Result<Arc<Programs>, Unsupported> {
        if let Some((previous, programs)) = &self.last
            && previous == c
        {
            return Ok(programs.clone());
        }
        #[cfg(test)]
        {
            self.lookups += 1;
        }
        let programs = self
            .by_config
            .entry(c.clone())
            .or_insert_with(|| {
                Ok(Arc::new(Programs {
                    key: key(c),
                    vert: shader::vertex(c)?,
                    frag: shader::fragment(c, pe)?,
                }))
            })
            .clone()?;
        self.last = Some((c.clone(), programs.clone()));
        Ok(programs)
    }
}

impl Gpu {
    /// Select Wii TLUT source addressing instead of the GameCube default.
    pub fn set_hollywood(&mut self, enabled: bool) {
        self.st.hollywood = enabled;
    }

    #[cfg(test)]
    pub(crate) fn program_lookups(&self) -> usize {
        self.programs.lookups
    }

    /// How the fragment programs made from now on reach the EFB (the host's
    /// choice, [`shader::Pe`]); programs made before are dropped.
    pub fn set_pe(&mut self, pe: shader::Pe) {
        if pe != self.pe {
            self.pe = pe;
            self.programs = ProgramCache::default();
        }
    }

    /// Gives the front end write stamps of main memory: a texture map whose
    /// registers, palette and image range's stamp are those of its last draw
    /// is the same texture, with no byte read. Without them each draw
    /// compares the image bytes with the last ones.
    pub fn set_stamps(&mut self, stamps: Option<Stamps>) {
        self.textures.stamps = stamps;
        self.textures.last = Default::default();
    }

    /// Texture image bytes compared with a map's last draw so far.
    pub fn texture_bytes_compared(&self) -> u64 {
        self.textures.compared
    }

    /// Texture bytes (image and palette) hashed to identify contents so far:
    /// a draw whose map has the registers, palette and bytes of that map's
    /// last draw hashes none.
    pub fn texture_bytes_hashed(&self) -> u64 {
        self.textures.hashed
    }

    /// The register files.
    pub fn state(&self) -> &State {
        &self.st
    }

    /// Feeds stream bytes (any length; a command may span calls), reading
    /// display lists, arrays and textures from `mem` (main memory, guest
    /// byte order), and gives `sink` each event in stream order. Returns
    /// the first fault; the stream goes on after it.
    pub fn write<R: Memory + ?Sized>(
        &mut self,
        bytes: &[u8],
        mem: &R,
        sink: &mut dyn FnMut(Event),
    ) -> Result<(), Fault> {
        self.write_scoped(bytes, || mem, sink)
    }

    /// Like [`Self::write`], but borrows main memory only for a fetch or draw
    /// preparation. The guard is dropped before each sink call, including
    /// those inside a display list: the sink may then write copy results.
    pub fn write_scoped<R: Memory + ?Sized, M: core::ops::Deref<Target = R>>(
        &mut self,
        bytes: &[u8],
        mem: impl Fn() -> M,
        sink: &mut dyn FnMut(Event),
    ) -> Result<(), Fault> {
        self.write_scoped_empty(bytes, mem, None, sink)
    }

    /// As [`Self::write_scoped`], with an optional sink for draws with no
    /// output vertices. It receives GEN_MODE and PE_CONTROL in place of a
    /// full draw. Setup still updates depth and the normal latch; there is
    /// no texture fetch, texture validation or register buffer for that draw.
    pub fn write_scoped_empty<R: Memory + ?Sized, M: core::ops::Deref<Target = R>>(
        &mut self,
        bytes: &[u8],
        mem: impl Fn() -> M,
        mut empty: Option<&mut dyn FnMut(u32, u32)>,
        sink: &mut dyn FnMut(Event),
    ) -> Result<(), Fault> {
        let mut first = None;
        let Gpu {
            dec,
            config,
            loader,
            depth,
            normal,
            st,
            pe,
            programs,
            textures,
            frame,
        } = self;
        let err = dec.walk(bytes, |dec, cmd| {
            if let Command::CallList { addr, size } = cmd
                && (mem().tail(addr).len() as u64) < u64::from(size)
            {
                first.get_or_insert(Fault::Stream(Error::ListRange { addr, size }));
                return;
            }
            let mut on = |s: &State, c: &Command| match c {
                Command::Draw {
                    prim,
                    vat,
                    count,
                    data,
                } => {
                    let ram = mem();
                    let verts = loader.unpack(&s.cp, *vat, usize::from(*count), data, &*ram);
                    vertex::latch_normal(s.cp[crate::CP_VCD_LO as usize], verts, normal);
                    let r = config.get(s, *vat).and_then(|c| {
                        draw(
                            s,
                            *pe,
                            *prim,
                            c,
                            verts,
                            &*ram,
                            programs,
                            textures,
                            depth,
                            empty.is_some(),
                        )
                    });
                    drop(ram);
                    match r {
                        Ok(Some(d)) => sink(Event::Draw(&d)),
                        Ok(None) => {
                            empty.as_mut().expect("empty sink requested")(s.bp[0], s.bp[0x43])
                        }
                        Err(u) => {
                            first.get_or_insert(Fault::Draw(u));
                        }
                    }
                }
                Command::Bp { reg: 0x45, .. } if s.bp[0x45] & 0xff == 2 => sink(Event::Finish),
                Command::Bp {
                    reg: reg @ (0x47 | 0x48),
                    ..
                } => sink(Event::Token {
                    value: s.bp[usize::from(*reg)] as u16,
                    interrupt: *reg == 0x48,
                }),
                Command::Bp {
                    reg: reg @ 0x55..=0x57,
                    ..
                } => {
                    sink(Event::Feedback(*reg, s.bp[usize::from(*reg)]));
                }
                Command::Bp { reg: 0x52, .. } => {
                    let value = s.bp[0x52];
                    if value >> 14 & 1 != 0 {
                        *frame += 1;
                    }
                    sink(Event::Copy(copy(s, value, *frame)));
                }
                _ => {}
            };
            if let Err(e) = st.apply(&cmd, dec, &mut |a, n| read(&*mem(), a, n), &mut on) {
                first.get_or_insert(Fault::Stream(e));
            }
        });
        if let Some(e) = err {
            first.get_or_insert(Fault::Stream(e));
        }
        first.map_or(Ok(()), Err)
    }
}

/// Local to one Gpu: epochs are only meaningful within that register file.
#[derive(Default)]
struct DrawConfig(Option<(u64, u8, Config)>);

impl DrawConfig {
    fn get(&mut self, s: &State, vat: u8) -> Result<&Config, Unsupported> {
        if self
            .0
            .as_ref()
            .is_none_or(|(epoch, index, _)| (*epoch, *index) != (s.config_epoch, vat))
        {
            self.0 = Some((s.config_epoch, vat, Config::of(s, vat)?));
        }
        Ok(&self.0.as_ref().expect("config installed").2)
    }
}

/// The key of `c`: a hash of the configuration.
fn key(c: &Config) -> u64 {
    let mut h = siphasher::sip::SipHasher13::new();
    c.hash(&mut h);
    h.finish()
}

#[allow(clippy::too_many_arguments)]
fn draw<R: Memory + ?Sized>(
    s: &State,
    pe: shader::Pe,
    prim: crate::Primitive,
    c: &Config,
    verts: &[f32],
    mem: &R,
    programs: &mut ProgramCache,
    textures: &mut Textures,
    depth: &mut setup::DepthPlane,
    compact: bool,
) -> Result<Option<Draw>, Unsupported> {
    let p = programs.get(c, pe)?;
    let set = setup::setup_with_depth(s, c, prim, verts, depth)?;
    if compact && set.vertices.is_empty() {
        return Ok(None);
    }
    let mut maps: [Option<Map>; 8] = Default::default();
    for m in c.maps() {
        if maps[usize::from(m)].is_some() {
            continue;
        }
        let map = TexMap::of(&s.bp, usize::from(m));
        let size = map
            .chain_size()
            .ok_or_else(|| Unsupported(format!("texture map {m}'s format {}", map.format)))?;
        let manual = TexMap::manual_lines(&s.bp, usize::from(m));
        let pal: &[u8] = if (8..=10).contains(&map.format) {
            let n = match map.format {
                8 => 32,
                9 => 512,
                _ => 32768,
            };
            let at = map.tlut_addr as usize;
            &s.tlut[at..(at + n).min(s.tlut.len())]
        } else {
            &[]
        };
        // The same registers, palette and image as this map's last draw: the
        // same contents, so the same id and texels, with no hash of the bytes
        // (a program drawing one quad at a time samples one texture in each).
        // Automatic maps revalidate against RAM on every draw (stamp or
        // bytes), including after BP 66. There are no automatic cache lines
        // to evict; BP 66 must not discard preloaded TMEM or its generations.
        let stamp = match manual {
            Some(lines) => Some(ImageStamp::Tmem(lines, s.tmem_generation)),
            None => textures
                .stamps
                .as_mut()
                .map(|f| ImageStamp::Ram(f(map.addr, size))),
        };
        let last = &mut textures.last[usize::from(m)];
        let same = match last {
            Some(l) if l.map == map && l.pal == pal => match (stamp, l.stamp) {
                (None, None) => {
                    let bytes = view(mem, map.addr, size);
                    textures.compared += bytes.len() as u64;
                    *l.bytes == *bytes
                }
                _ => stamp == l.stamp,
            },
            _ => false,
        };
        let (id, rgba) = match last {
            Some(l) if same => (l.id, l.rgba.clone()),
            _ => {
                let bytes = match manual {
                    Some(lines) => alloc::borrow::Cow::Owned(map.resident_chain(s, lines)),
                    None => view(mem, map.addr, size),
                };
                let mut hashed = bytes.to_vec();
                hashed.extend_from_slice(pal);
                let id = map.id(&hashed);
                textures.hashed += hashed.len() as u64;
                let by_id = &mut textures.by_id;
                if by_id.len() >= TEXTURES_KEPT && !by_id.contains_key(&id) {
                    by_id.clear();
                }
                let rgba = match by_id.get(&id) {
                    Some(t) => t.clone(),
                    None => {
                        let t = Arc::new(
                            map.decode_chain(&bytes, pal)
                                .expect("a format with a size decodes"),
                        );
                        by_id.insert(id, t.clone());
                        t
                    }
                };
                hashed.truncate(bytes.len());
                *last = Some(Last {
                    map,
                    pal: pal.to_vec(),
                    bytes: if stamp.is_some() { Vec::new() } else { hashed },
                    stamp,
                    id,
                    rgba: rgba.clone(),
                });
                (id, rgba)
            }
        };
        maps[usize::from(m)] = Some(Map {
            map,
            id,
            rgba,
            levels: map.levels() as u8,
        });
    }
    let regs = s.regs_with_records(&set.records);
    Ok(Some(Draw {
        programs: p,
        topology: Topology::Triangles,
        vertices: set.vertices,
        regs,
        maps,
        viewport: setup::VIEWPORT,
        scissor: scissor(s),
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lesson8s_viewport_and_scissor() {
        let mut st = State::default();
        for (a, v) in [
            (0x101Au16, 0x43a0_0000u32),
            (0x101B, 0xc370_0000),
            (0x101C, 0x4b7f_ffff),
            (0x101D, 0x4425_8000),
            (0x101E, 0x4411_8000),
            (0x101F, 0x4b7f_ffff),
        ] {
            st.xf_regs[usize::from(a - 0x1000)] = v;
        }
        st.bp[0x20] = 0x156156;
        st.bp[0x21] = 0x3d5335;
        st.bp[0x59] = 0x02acab;
        assert_eq!(viewport(&st), [0.0, 0.0, 640.0, 480.0, 0.0, 1.0]);
        assert_eq!(scissor(&st), [0, 0, 640, 480]);
        // A scissor offset moves both.
        st.bp[0x59] = (171 + 5) | 171 << 10;
        assert_eq!(viewport(&st)[0], -10.0);
        assert_eq!(scissor(&st), [0, 0, 630, 480]);
    }

    #[test]
    fn a_copy_takes_its_rectangle_destination_and_clears() {
        let mut st = State::default();
        st.bp[0x49] = 8 | 4 << 10;
        st.bp[0x4A] = 0x077e7f;
        st.bp[0x4B] = 0x009c4b;
        st.bp[0x4F] = 0x00ff40;
        st.bp[0x50] = 0x004080;
        st.bp[0x51] = 0xffffff;
        st.bp[0x40] = 0x17;
        st.bp[0x41] = 0x4bc;
        let c = copy(&st, 0x004803, 3);
        assert_eq!(
            c,
            Copy {
                dest: 0x9c4b << 5,
                to_texture: false,
                src: [8, 4, 640, 480],
                clear_color: true,
                clear_alpha: false,
                clear_z: true,
                clear_rgba: 0x4040_80ff,
                clear_z_value: 0xffffff,
                frame: 3,
                pixel_format: 0,
                stride: 0,
                format: 0,
                depth: 0,
                intensity: 0,
                half_scale: 0,
                filter: [0; 3],
                clamp: 3,
                gamma: 0,
                y_scale: 0,
                invert: 0,
                field: 0,
                pe_control: 0,
                gen_mode: 0,
            }
        );
        st.bp[0x43] = 1;
        assert!(copy(&st, 0x004803, 3).clear_alpha, "RGBA6_Z24 has alpha");
        let t = copy(&st, 0x000803 & !(1 << 11), 3);
        assert!(t.to_texture && !t.clear_color && !t.clear_z);
    }

    #[test]
    fn memory_reads_take_virtual_addresses_and_pad_with_zeros() {
        let mem = [1u8, 2, 3, 4];
        assert_eq!(read(&mem, 0x8000_0002, 4), [3, 4, 0, 0]);
        assert_eq!(read(&mem, 0xC000_0000, 2), [1, 2]);
        assert_eq!(read(&mem, 0x100, 2), [0, 0]);
    }
}
