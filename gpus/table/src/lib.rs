//! A Switch 2 game's shader table: every recorded SM86 program translated
//! for one device, in the files the runtime reads.
//!
//! relift makes the table when it builds a game (for the build machine's
//! GPU, or for a target device's captured capabilities), and the on-device
//! translator (`gpus/xlate`) makes it on the player's device; both
//! run [`translate`], so a table depends only on the programs, the device
//! description and the translator ([`STAMP`]).
//!
//! The table folder holds:
//!
//! * [`TABLE`], the translations, each module a zstd frame
//!   (`Table::to_compressed_bytes` at [`ZSTD_LEVEL`]);
//! * [`INTERFACES`], what the runtime must know of each translation beyond
//!   its SPIR-V (see [`interface_table`]);
//! * [`STAMP_FILE`], the translator that made them;
//! * [`DEVICE_FILE`], the device description they were made for (the bytes
//!   of the runtime's `device.json`), so a runtime whose device or driver
//!   now reports something else knows the tables are stale;
//! * `failed.txt`: one line per program the translator refused, the key and
//!   the reason.
//!
//! The tables stay files the runtime reads a module at a time (one
//! program's translation runs to megabytes, a game's to gigabytes).

mod generation;
pub use generation::{GenerationLease, lease_generation, publish_generation, verify_after_startup};
mod mesh;
pub mod pack;
mod publish;

use std::collections::{BTreeMap, HashMap};
use std::fmt::Write as _;
use std::io::{self, Read, Seek as _, Write as _};
use std::path::Path;

use relift_gpu_nv::translate::build::{
    Frame, Input, compressed_head_with_dictionary, train_table_dictionary, translate_set,
};
use relift_gpu_nv::translate::{
    DeviceCaps, GsInput, HostProfile, ImageDim, ImageKind, Interface, Math, MeshPath, Options,
    XfbGlslcBuffer, XfbLayout, image_binding,
};

pub use pack::{ARCH_FILE, Arch, KERNELS, MESHES, PACK, Programs, SECTIONS, WARMUP_FILE, XFB};

/// An error with its message.
pub type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// The zstd level of the translation table: near the ratio of the highest
/// levels on SPIR-V at a fraction of their time.
pub const ZSTD_LEVEL: i32 = 9;

/// The table's file in the folder.
pub const TABLE: &str = "table.rlspv";

/// comes before them and needs every frame's length).
pub const SPOOL: &str = "table.rlspv.frames";

/// The interface table's file in the folder.
pub const INTERFACES: &str = "table.rlspi";

/// The stamp file in the folder: the translator that made the tables.
pub const STAMP_FILE: &str = "table.stamp";

/// The device file in the folder: the device description the tables were
/// made for.
pub const DEVICE_FILE: &str = "table.device";

/// The device file of the tables of `math`: [`DEVICE_FILE`] for exact math,
/// `table-native.device` for native math. The two sets can be made apart, for
/// different devices, so each names its own; the runtime checks the one of the
/// tables it reads (nvn_shader.c).
#[must_use]
pub fn device_file(math: Math) -> String {
    match math {
        Math::Exact => DEVICE_FILE.to_string(),
        m => format!("table-{}.device", m.name()),
    }
}

/// The refusals' file in the folder.
pub const FAILED: &str = "failed.txt";

/// Both float math modes, exact first: what a package or a phone target
/// carries, so that the player can pick either on the device.
pub const BOTH: [Math; 2] = [Math::Exact, Math::Native];

/// The file name of a table file of `math`: `table.<ext>` for exact math,
/// `table-native.<ext>` for native math. The runtime names them the same way
/// (nvn_shader.c, pick_tables).
#[must_use]
pub fn table_file(math: Math, ext: &str) -> String {
    match math {
        Math::Exact => format!("table.{ext}"),
        m => format!("table-{}.{ext}", m.name()),
    }
}

/// The stamp the tables of `math` carry and a program expects: [`STAMP`]
/// for exact math, [`STAMP`] and `-native` for native math, so that a table
/// of one mode is never read as the other.
#[must_use]
pub fn stamp(math: Math) -> String {
    match math {
        Math::Exact => STAMP.to_string(),
        m => format!("{STAMP}-{}", m.name()),
    }
}

/// The identity of this shader translator: a hash of the sources of the
/// `gpus` crates (`build.rs`), so it changes whenever the translation of any
/// program could. Every table carries it in [`STAMP_FILE`], and every
/// program relift builds expects it there.
pub const STAMP: &str = env!("RELIFT_SHADER_STAMP");

/// An interface record: the specialization constant that picks the numeric
/// kind of the texture a bound handle names.
pub const RECORD_TEXTURE_KIND: u32 = 0;
/// An interface record: the specialization constant that gives the
/// dimension of the texture a bound handle names.
pub const RECORD_TEXTURE_DIM: u32 = 1;
/// An interface record: the program dereferences guest GPU addresses. The
/// second field is 1 when every load through a built address has a
/// [`RECORD_LOAD_RANGE`] or [`RECORD_LOAD_AFFINE`] entry
/// (`!Interface::unranged_loads`).
pub const RECORD_GLOBAL_MEMORY: u32 = 2;
/// An interface record: the program reads a bound texture handle.
pub const RECORD_TEXTURE: u32 = 3;
/// The program stores through, or does an atomic read-modify-write on, 64-bit global addresses; the second word is 1
/// when every such write also marks its pages in the written-page bitmap (`Interface::marks_written_pages`), the third
/// the paths of the writes that mark none (`Interface::unmarked_stores`, the `UNMARKED_*` bits).
pub const RECORD_GLOBAL_STORE: u32 = 7;
/// An interface record: the program reads or writes a texture or image whose handle comes from a register.
pub const RECORD_BINDLESS: u32 = 8;
/// An interface record: the program reads a texture handle from a register,
/// so the runtime keeps every registered texture in the slot of its id.
pub const RECORD_REGISTER_HANDLES: u32 = 10;
/// An interface record: handles in registers are loaded from the word of
/// the bank at the byte offset, or with the last field 1 from any word of
/// the bank from that offset on.
pub const RECORD_HANDLE_SOURCE: u32 = 9;
/// An interface record: the vertex program loads through the storage
/// buffer descriptor of the vertex storage buffer slot in the second
/// field (set 1, binding 64 plus the slot).
pub const RECORD_STORAGE_SLOT: u32 = 11;
/// An interface record: the program reads or writes the storage image array
/// at the binding in the second field (set 2, from binding 32 on).
pub const RECORD_IMAGE_BINDING: u32 = 12;
/// An interface record: the translation is in trace mode and writes a trace
/// buffer of the word count in the second field (set 3, binding
/// `TRACE_BINDING`; see `relift_gpu_nv::translate::Trace`).
pub const RECORD_TRACE: u32 = 13;
/// An interface record: the CUDA kernel declares the static shared memory
/// bytes in the second field (its cubin's `.nv.shared` section); a launch
/// gives it these plus the launch's dynamic shared bytes. The third field
/// is the bytes its constant shared accesses reach past them
/// (`Interface::shared_beyond_declared`; 0 when they fit).
pub const RECORD_SHARED_DECLARED: u32 = 14;
/// An interface record: the program is the CUDA kernel whose symbol name
/// has the FNV-1a hash ([`kernel_name_hash`]) in the second field, so the
/// runtime finds the translation of a kernel a library loads by its name.
pub const RECORD_KERNEL_NAME: u32 = 23;
pub const RECORD_BOUND_IMAGE: u32 = 27;
const RECORD_KERNEL_BYTES: u32 = 28;
/// An interface record: the fragment program holds a Maxwell ordered pixel
/// lock (`Interface::interlock`). Its translation has
/// `PixelInterlockOrderedEXT` where the device has
/// `fragmentShaderPixelInterlock`; otherwise the runtime draws the
/// program's primitives in order without overlap within one draw.
pub const RECORD_INTERLOCK: u32 = 29;

/// The 32-bit FNV-1a hash of a CUDA kernel's symbol name, as
/// [`RECORD_KERNEL_NAME`] holds it.
#[must_use]
pub fn kernel_name_hash(name: &str) -> u32 {
    name.bytes().fold(0x811c_9dc5, |h: u32, b| {
        (h ^ u32::from(b)).wrapping_mul(0x0100_0193)
    })
}

/// What the scan knows of a CUDA kernel's program.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
struct KernelInfo {
    /// Static shared bytes (the largest of the kernels sharing it).
    shared: u32,
    names: Vec<String>,
    /// Constant bank words holding driver functions' addresses, by (bank,
    /// byte offset) (`Options::externs`).
    externs: BTreeMap<(u32, u32), String>,
}

fn sidecar<T: serde::de::DeserializeOwned>(json: &[u8], file: &str) -> Result<Vec<T>, BoxError> {
    if json.is_empty() {
        return Ok(Vec::new());
    }
    let values: Vec<serde_json::Value> =
        serde_json::from_slice(json).map_err(|e| format!("{file}: {e}"))?;
    values
        .into_iter()
        .enumerate()
        .map(|(i, v)| serde_json::from_value(v).map_err(|e| format!("{file}[{i}]: {e}").into()))
        .collect()
}

#[derive(serde::Deserialize)]
struct Kernel {
    program: String,
    name: String,
    shared: u32,
    #[serde(default)]
    externs: Vec<(u32, u32, String)>,
}

fn kernel_shared(json: &[u8]) -> Result<HashMap<[u8; 32], KernelInfo>, BoxError> {
    let mut out: HashMap<_, KernelInfo> = HashMap::new();
    for (i, k) in sidecar::<Kernel>(json, KERNELS)?.into_iter().enumerate() {
        let key = hex_key(&format!("{}.bin", k.program))
            .ok_or_else(|| format!("{KERNELS}[{i}]: invalid program"))?;
        let e = out.entry(key).or_default();
        e.shared = e.shared.max(k.shared);
        if k.name.is_empty() || k.name.contains('\0') || u32::try_from(k.name.len()).is_err() {
            return Err(format!("{KERNELS}[{i}]: invalid kernel name").into());
        }
        if !e.names.contains(&k.name) {
            e.names.push(k.name);
        }
        for (bank, at, sym) in k.externs {
            e.externs.insert((bank, at), sym);
        }
    }
    Ok(out)
}

/// Trace mode for some programs of a table (`relift shaders --trace`): the
/// programs whose key starts with one of `keys`, translated with `spec`.
#[derive(Clone, Debug)]
pub struct TraceSel {
    pub keys: Vec<String>,
    pub spec: relift_gpu_nv::translate::Trace,
}

impl TraceSel {
    /// Parses `<key prefix>[,<key prefix>...]:<spec>` (see `Trace::parse`
    /// for the spec); the prefix `*` selects every program.
    ///
    /// # Errors
    ///
    /// The text is not of that form.
    pub fn parse(s: &str) -> Result<TraceSel, String> {
        let (keys, spec) = s
            .split_once(':')
            .ok_or_else(|| format!("trace {s:?}: <key prefix>[,...]:<condition>"))?;
        // `*`: every program
        let keys: Vec<String> = keys
            .split(',')
            .map(|k| {
                if k == "*" {
                    String::new()
                } else {
                    k.to_ascii_lowercase()
                }
            })
            .collect();
        if keys
            .iter()
            .any(|k| !k.bytes().all(|b| b.is_ascii_hexdigit()))
        {
            return Err(format!("trace {s:?}: a key prefix is not hex"));
        }
        Ok(TraceSel {
            keys,
            spec: relift_gpu_nv::translate::Trace::parse(spec)?,
        })
    }

    /// The trace spec for program `key`, if it is selected.
    #[must_use]
    pub fn of(&self, key: &[u8; 32]) -> Option<relift_gpu_nv::translate::Trace> {
        let h = hex(key);
        self.keys
            .iter()
            .any(|k| h.starts_with(k.as_str()))
            .then(|| self.spec.clone())
    }
}
/// An interface record: the translation captures transform feedback buffer
/// (second field) with the stride in bytes in the third field and the
/// vertex stream in the fourth (`Interface::xfb`). 13 and 14 are taken by
/// other records.
pub const RECORD_XFB: u32 = 15;
/// An interface record: the translation captures through memory
/// (`Interface::xfb_memory`): the bytes of a record in the second field and
/// the records of one input primitive in the third.
pub const RECORD_XFB_MEMORY: u32 = 16;
/// An interface record of a memory path capture: buffer (second field)
/// words from the third field's on take the four layout select bytes of
/// the fourth (the first in its low byte).
pub const RECORD_XFB_SELECT: u32 = 17;
/// An interface record: the program stores or does atomics through its
/// storage slot or compute base descriptors (`Interface::bound_stores`);
/// the second field is 1 when every such write marks its pages in the
/// written-page bitmap (`Interface::bound_stores_marked`).
pub const RECORD_BOUND_STORE: u32 = 18;
/// An interface record: the program's stores and atomics through the
/// built address that is the 64-bit c\[0\] word at the byte in the low 16
/// bits of the second field plus the 64-bit word of the bank in its bits
/// 16 to 23 at the byte in the third field (`Interface::store_ranges`)
/// write only the bytes from that address plus the low 16 bits of the
/// fourth field to it plus the high 16 bits, both signed and inclusive.
/// [`RECORD_GLOBAL_STORE`]'s fourth field is 1 when these records hold
/// every store through a built address the program makes.
pub const RECORD_STORE_RANGE: u32 = 19;
/// An interface record: every load, store and atomic of a compute program
/// through the descriptor of its compute base at the c\[0\] byte in the
/// second field reaches only the bytes from the base plus the third field
/// to the base plus the fourth, both signed 32-bit and inclusive
/// (`Interface::base_ranges`). A base with no such record may be accessed
/// anywhere past it.
pub const RECORD_BASE_RANGE: u32 = 20;
/// An interface record: the translation is a geometry program running as a
/// compute shader (`Interface::gs_compute`): words of one output row in the
/// second field, the vertices an invocation may emit in the third, and in
/// the fourth the output topology (1 point list, 6 line strip, 7 triangle
/// strip) in the low byte and the invocations per input primitive over it.
pub const RECORD_GS_COMPUTE: u32 = 21;

/// Record kind: every store and atomic of the compute program through its
/// compute bases sets the bits of the words it writes in the written-word
/// mask (`Interface::word_mask`; the push constant layout at
/// `PUSH_WORD_MASK`). Absent when one writes less than a word.
pub const RECORD_WORD_MASK: u32 = 22;

/// Record kind: the program's stores and atomics through a built address
/// that is the 64-bit c\[0\] word at a byte plus a 32-bit offset affine in
/// the workgroup and thread ids (`Interface::store_affine`). Each entry is
/// five records in a row, all with the c\[0\] byte in the low 16 bits of
/// the second field and the part (0 to 4) in its bits 16 to 23, and two
/// signed 32-bit words in the third and fourth: part 0 the least and
/// greatest constant `k` of the offset, part 1 the lowest and highest byte
/// (inclusive) past the base plus `sum(stride * id)` a write reaches, parts
/// 2 to 4 the strides of `SR_CTAID.X`, `.Y`, `.Z`, `SR_TID.X`, `.Y`, `.Z`
/// in pairs. The offset is the 32-bit `sum(stride * id) + k` modulo 2^32:
/// a runtime uses an entry only for a dispatch whose ids keep it in
/// `0..2^32`. [`RECORD_GLOBAL_STORE`]'s fourth field is 1 when these and
/// the [`RECORD_STORE_RANGE`] records hold every store through a built
/// address the program makes.
pub const RECORD_STORE_AFFINE: u32 = 24;

/// Record kind: a compute program's loads through a built address that is
/// the 64-bit c\[0\] word at the byte in the second field plus a constant
/// (`Interface::load_ranges`) read only the bytes from that address plus
/// the third field to it plus the fourth, both signed 32-bit and
/// inclusive. [`RECORD_GLOBAL_MEMORY`]'s second field is 1 when these and
/// the [`RECORD_LOAD_AFFINE`] records hold every load through a built
/// address the program makes.
pub const RECORD_LOAD_RANGE: u32 = 25;

/// Record kind: a compute program's loads through a built address that is
/// a c\[0\] base plus a 32-bit offset affine in the ids
/// (`Interface::load_affine`), five records per entry laid out as
/// [`RECORD_STORE_AFFINE`]'s.
pub const RECORD_LOAD_AFFINE: u32 = 26;

/// Record kind: a texture handle in a register is loaded from the word of
/// storage buffer slot `bank` (second field) of the program's stage at
/// the offset the next `offset` (third field) [`RECORD_HANDLE_OP`]
/// records compute (`Interface::handle_loads`).
pub const RECORD_HANDLE_LOAD: u32 = 40;
/// Record kind: one op of a [`RECORD_HANDLE_LOAD`] offset: code, a, b
/// (the translator's `HOP_*`).
pub const RECORD_HANDLE_OP: u32 = 41;
/// Record kind: some texture handle in a register comes from a source no
/// record names (`Interface::handle_untraced`).
pub const RECORD_HANDLE_UNTRACED: u32 = 42;

fn variant_key(key: &[u8; 32], state: &[u8]) -> [u8; 32] {
    sha256(format!("{}{}", hex(key), hex(&sha256(state))).as_bytes())
}

fn xfb_key(key: &[u8; 32], buffers: &[XfbGlslcBuffer]) -> Result<[u8; 32], BoxError> {
    let mut state = b"xfb1".to_vec();
    state.push(u8::try_from(buffers.len())?);
    for b in buffers {
        if b.attr.len() != b.first.len() || b.attr.len() != b.ncomp.len() {
            return Err("inconsistent NVN1 feedback fields".into());
        }
        state.extend(b.stride.to_le_bytes());
        state.extend([b.stream, u8::try_from(b.attr.len())?]);
        for (i, attr) in b.attr.iter().enumerate() {
            state.extend([*attr as u8, b.first[i], b.ncomp[i]]);
        }
    }
    Ok(variant_key(key, &state))
}

type Variants = BTreeMap<[u8; 32], std::collections::BTreeSet<[u8; 32]>>;

#[derive(serde::Deserialize)]
struct Feedback {
    program: String,
    raw: bool,
    buffers: Vec<Buffer>,
}

#[derive(serde::Deserialize)]
struct Buffer {
    stride: u16,
    stream: u8,
    attr: Vec<i8>,
    first: Vec<u8>,
    ncomp: Vec<u8>,
}

/// The transform feedback layout of each program the scan's xfb JSON names
/// (empty for none), as the driver programs it ([`XfbLayout::from_glslc`]).
fn xfb_layouts(
    json: &[u8],
    arch: Arch,
    variants: &mut Variants,
) -> Result<HashMap<[u8; 32], XfbLayout>, BoxError> {
    let mut out = HashMap::new();
    for (i, x) in sidecar::<Feedback>(json, XFB)?.into_iter().enumerate() {
        let key = hex_key(&format!("{}.bin", x.program))
            .ok_or_else(|| format!("{XFB}[{i}]: invalid program"))?;
        let raw = x.raw;
        let mut buffers = Vec::new();
        for b in x.buffers {
            if b.attr.len() != b.first.len() || b.first.len() != b.ncomp.len() {
                return Err(format!("{XFB}[{i}]: mismatched components").into());
            }
            buffers.push(XfbGlslcBuffer {
                stride: b.stride,
                stream: b.stream,
                attr: b.attr,
                first: b.first,
                ncomp: b.ncomp,
            });
        }
        let id = if arch == Arch::Sm53 {
            let id = xfb_key(&key, &buffers)?;
            variants.entry(key).or_default().insert(id);
            id
        } else {
            key
        };
        out.insert(id, XfbLayout::from_glslc(raw, &buffers));
    }
    Ok(out)
}

/// The SHA-256 of `b`, the key a program goes by.
#[must_use]
pub fn sha256(b: &[u8]) -> [u8; 32] {
    use sha2::{Digest, Sha256};
    Sha256::digest(b).into()
}

/// The key a program file `<64 hex digits>.bin` is named by.
#[must_use]
pub fn hex_key(name: &str) -> Option<[u8; 32]> {
    let s = name.strip_suffix(".bin")?;
    if s.len() != 64 {
        return None;
    }
    let mut k = [0u8; 32];
    for (i, b) in k.iter_mut().enumerate() {
        *b = u8::from_str_radix(s.get(2 * i..2 * i + 2)?, 16).ok()?;
    }
    Some(k)
}

/// A key in hex.
#[must_use]
pub fn hex(k: &[u8; 32]) -> String {
    k.iter().fold(String::new(), |mut s, b| {
        let _ = write!(s, "{b:02x}");
        s
    })
}

/// The kind of a refusal: its text with addresses and instruction words
/// (hex numbers) left out.
#[must_use]
pub fn reason_kind(reason: &str) -> String {
    reason
        .split_whitespace()
        .map(|w| {
            let t = w.trim_end_matches([':', ',', ';']);
            let hex = t.strip_prefix("0x").is_some_and(|h| !h.is_empty())
                || (t.len() >= 8 && t.bytes().all(|b| b.is_ascii_hexdigit()));
            if hex { "_" } else { w }
        })
        .collect::<Vec<_>>()
        .join(" ")
}

/// The translator's profile of the device `device` describes (the
/// runtime's `device.json`).
///
/// # Errors
///
/// `device` is not capabilities JSON.
pub fn host_of(device: &[u8]) -> Result<HostProfile, BoxError> {
    let text = std::str::from_utf8(device).map_err(|e| format!("device.json: {e}"))?;
    let caps = DeviceCaps::from_json(text).map_err(|e| format!("device.json: {e}"))?;
    Ok(HostProfile::from_device("device", &caps))
}

/// What decides the translation of a device `device` describes (the
/// runtime's `device.json`): the translator's profile of it, with what the
/// profile reads but this device never lets matter left out. Two device
/// descriptions with the same key give byte-identical tables, whatever else
/// they differ in (sample locations, framebuffer sample counts, member order,
/// white space), so a table made for one fits the other.
///
/// # Errors
///
/// `device` is not capabilities JSON.
pub fn device_key(device: &[u8]) -> Result<String, BoxError> {
    let mut host = host_of(device)?;
    host.name.clear();
    if host.fused_fma {
        host.glsl_fma = false;
    }
    Ok(format!("{host:?}"))
}

/// The SHA-256 of [`device_key`], the form the runtime compares.
///
/// # Errors
///
/// As [`device_key`].
pub fn device_key_hash(device: &[u8]) -> Result<[u8; 32], BoxError> {
    use sha2::{Digest as _, Sha256};
    Ok(Sha256::digest(device_key(device)?.as_bytes()).into())
}

/// What a table holds.
#[derive(Debug, Default)]
pub struct Built {
    /// Programs found: by the scan of the import and recorded by runs.
    pub programs: usize,
    /// Programs translated.
    pub translated: usize,
    /// The refusals by kind: the reason up to its first detail, and how many.
    pub refused: BTreeMap<String, usize>,
}

/// `words` as one zstd frame at [`ZSTD_LEVEL`], with this thread's
/// compressor: a fresh one per module allocates its several megabytes of
/// tables each time, which on phones' allocators costs more than the
/// compression.
fn compress(words: &[u32]) -> std::io::Result<Vec<u8>> {
    thread_local! {
        static Z: std::cell::RefCell<Option<zstd::bulk::Compressor<'static>>> =
            const { std::cell::RefCell::new(None) };
    }
    let raw: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    Z.with(|z| {
        let mut z = z.borrow_mut();
        if z.is_none() {
            *z = Some(zstd::bulk::Compressor::new(ZSTD_LEVEL)?);
        }
        z.as_mut().expect("made above").compress(&raw)
    })
}

/// One program translated and compressed, or why not.
/// A geometry program's translation for another input primitive: its key,
/// zstd frame, length in words and interface records.
type Variant = ([u8; 32], Vec<u8>, u32, Vec<[u32; 4]>);

enum Item {
    Skipped,
    Failed(String),
    Done {
        frame: Vec<u8>,
        words: u32,
        records: Vec<[u32; 4]>,
        /// The helper modules of a mesh program's compute back end, with
        /// their frames and lengths in words.
        helpers: Vec<([u8; 32], Vec<u8>, u32)>,
        /// A geometry program's translations for the other input
        /// primitives ([`gs_input_key`]): key, frame, words and records.
        variants: Vec<Variant>,
    },
}

/// One program translated for a device as a table holds it: its SPIR-V
/// words and interface records, or why it did not translate.
pub enum One {
    /// The program translated.
    Done {
        /// The module.
        words: Vec<u32>,
        /// Its interface records (see [`interface_table`]).
        records: Vec<[u32; 4]>,
    },
    /// The translator refused it, and why.
    Failed(String),
}

/// A device's translator: its profile and the pipelines of the programs it
/// translates.
pub struct Translator {
    host: HostProfile,
    pipes: mesh::Pipelines,
    /// Each capturing program's transform feedback layout (the scan's
    /// `xfb.json`).
    xfb: HashMap<[u8; 32], XfbLayout>,
    variants: Variants,
    /// Each CUDA kernel's program (the scan's `kernels.json`; kernels whose
    /// linked code is the same share a program).
    shared: HashMap<[u8; 32], KernelInfo>,
    math: Math,
    trace: Option<TraceSel>,
    /// The GPU the programs are for.
    arch: Arch,
    /// The vertex programs also get the translation that stashes their
    /// outputs for a geometry program running as a compute shader: the
    /// host has no geometry shaders and the game has a geometry program.
    stash: bool,
}

impl Translator {
    #[must_use]
    pub fn named_kernel(&self, name: &str) -> Option<[u8; 32]> {
        let mut matches = self
            .shared
            .iter()
            .filter_map(|(&key, info)| info.names.iter().any(|n| n == name).then_some(key));
        let key = matches.next()?;
        matches.next().is_none().then_some(key)
    }

    /// The translator of the device `device` describes, for `programs`.
    ///
    /// # Errors
    ///
    /// As [`host_of`], or the pipelines JSON is not JSON.
    pub fn new(programs: &Programs, device: &[u8]) -> Result<Translator, BoxError> {
        Self::with_math(programs, device, Math::Exact)
    }

    /// As [`Translator::new`], for the float math `math`.
    ///
    /// # Errors
    ///
    /// As [`Translator::new`].
    pub fn with_math(
        programs: &Programs,
        device: &[u8],
        math: Math,
    ) -> Result<Translator, BoxError> {
        let host = host_of(device)?;
        let mut pipes = mesh::Pipelines::read(programs, &host)?;
        let mut variants = std::mem::take(&mut pipes.variants);
        let mut xfb = xfb_layouts(programs.xfb(), programs.arch(), &mut variants)?;
        if programs.arch() == pack::Arch::Sm53 {
            for k in programs.keys() {
                if let Some(b) = programs
                    .control(k)?
                    .and_then(|c| XfbGlslcBuffer::from_nvn1_control(&c))
                {
                    let id = xfb_key(k, &b)?;
                    variants.entry(*k).or_default().insert(id);
                    xfb.entry(id)
                        .or_insert_with(|| XfbLayout::from_glslc(false, &b));
                }
            }
        }
        let shared = kernel_shared(programs.kernels())?;
        let mut stash = false;
        if !host.geometry_shader {
            for k in programs.keys() {
                if let Some(code) = programs.code(k)?
                    && is_stage(&code, 4)
                {
                    stash = true;
                    break;
                }
            }
        }
        Ok(Translator {
            host,
            pipes,
            variants,
            xfb,
            shared,
            math,
            trace: None,
            arch: programs.arch(),
            stash,
        })
    }

    /// This translator with the programs `sel` selects in trace mode.
    #[must_use]
    pub fn with_trace(mut self, sel: Option<TraceSel>) -> Translator {
        self.trace = sel;
        self
    }

    /// Program `key`, whose bytes are `code`, translated as a table holds
    /// it (without the helper modules of a mesh pipeline).
    #[must_use]
    pub fn one(&self, key: [u8; 32], code: Vec<u8>) -> One {
        match self.raw(key, code) {
            Err(why) => One::Failed(why),
            Ok((words, interface)) => {
                let mut records = records(&interface);
                records.extend(self.kernel_records(&key));
                if let Some(m) = self.pipes.member(&key) {
                    records.extend(mesh::records(
                        m,
                        interface.host.mesh,
                        interface.mesh_slots,
                        interface.first_task_array,
                    ));
                }
                One::Done { words, records }
            }
        }
    }

    /// The [`RECORD_KERNEL_NAME`] records of program `key`, one per CUDA
    /// kernel it is.
    fn kernel_records(&self, key: &[u8; 32]) -> Vec<[u32; 4]> {
        let mut records = Vec::new();
        if let Some(info) = self.shared.get(key) {
            for name in &info.names {
                records.push([
                    RECORD_KERNEL_NAME,
                    kernel_name_hash(name),
                    name.len() as u32,
                    1,
                ]);
                for part in name.as_bytes().chunks(12) {
                    let mut payload = [0u8; 12];
                    payload[..part.len()].copy_from_slice(part);
                    let [a, b, c] = payload.as_chunks::<4>().0 else {
                        unreachable!()
                    };
                    records.push([
                        RECORD_KERNEL_BYTES,
                        u32::from_le_bytes(*a),
                        u32::from_le_bytes(*b),
                        u32::from_le_bytes(*c),
                    ]);
                }
            }
        }
        records
    }

    fn raw(&self, key: [u8; 32], code: Vec<u8>) -> Result<(Vec<u32>, Interface), String> {
        self.raw_with(key, code, None)
    }

    /// As [`Translator::raw`], for a geometry program, with `gs_input` as
    /// its input primitive instead of the pipeline's.
    fn raw_with(
        &self,
        key: [u8; 32],
        code: Vec<u8>,
        gs_input: Option<GsInput>,
    ) -> Result<(Vec<u32>, Interface), String> {
        self.raw_opts(key, code, gs_input, false)
    }

    /// As [`Translator::raw_with`], for a vertex program with `stash` its
    /// translation that stashes its outputs.
    fn raw_opts(
        &self,
        key: [u8; 32],
        code: Vec<u8>,
        gs_input: Option<GsInput>,
        stash: bool,
    ) -> Result<(Vec<u32>, Interface), String> {
        self.raw_full(key, code, gs_input, stash, false)
    }

    /// As [`Translator::raw_opts`], with `pos_capture` the vertex
    /// program's position capture variant (`Options::pos_capture`).
    fn raw_full(
        &self,
        key: [u8; 32],
        code: Vec<u8>,
        gs_input: Option<GsInput>,
        stash: bool,
        pos_capture: bool,
    ) -> Result<(Vec<u32>, Interface), String> {
        let mut options = Options {
            no_word_window: true,
            pos_capture,
            math: self.math,
            trace: self.trace.as_ref().and_then(|t| t.of(&key)),
            xfb: self.xfb.get(&key).cloned(),
            vs_stash: stash,
            shared_declared: self.shared.get(&key).map(|k| k.shared),
            externs: self
                .shared
                .get(&key)
                .map(|k| k.externs.clone())
                .unwrap_or_default(),
            ..self.pipes.options(&key)
        };
        if let Some(i) = gs_input {
            options.pipeline.gs_input = i;
        }
        let parse = match self.arch {
            Arch::Sm86 => relift_gpu_sm86::program::parse,
            Arch::Sm53 => relift_gpu_sm53::lower::carved_program,
        };
        let mut t = translate_set(&self.host, &[Input { key, code, options }], parse);
        if let Some(why) = t.failed.remove(&key) {
            return Err(why);
        }
        t.shaders
            .remove(&key)
            .map(|(_, w, i)| (w, i))
            .ok_or_else(|| "no translation".to_string())
    }

    fn item(&self, programs: &Programs, raw: [u8; 32], key: [u8; 32]) -> Result<Item, BoxError> {
        let Some(code) = programs.code(&raw)? else {
            return Ok(Item::Skipped);
        };
        let geometry = self.arch == Arch::Sm86 && is_stage(&code, 4);
        let mut variants = Vec::new();
        if self.stash
            && is_stage(&code, 1)
            && let Ok((w, i)) = self.raw_opts(key, code.clone(), None, true)
        {
            variants.push((
                lead_key(VS_STASH, &key),
                compress(&w)?,
                w.len() as u32,
                records(&i),
            ));
        }
        // per-object motion reruns a vertex program as its position
        // capture variant; a program it cannot capture exactly has none
        if self.host.bda
            && is_stage(&code, 1)
            && let Ok((w, i)) = self.raw_full(key, code.clone(), None, false, true)
        {
            variants.push((
                lead_key(VS_POSCAP, &key),
                compress(&w)?,
                w.len() as u32,
                records(&i),
            ));
        }
        if geometry {
            for (name, input) in GS_INPUTS {
                if let Ok((w, i)) = self.raw_with(key, code.clone(), Some(input)) {
                    variants.push((
                        gs_input_key(name, &key),
                        compress(&w)?,
                        w.len() as u32,
                        records(&i),
                    ));
                }
            }
        }
        let (words, interface) = match self.raw(key, code) {
            Ok(r) => r,
            Err(why) => return Ok(Item::Failed(why)),
        };
        let mut records = records(&interface);
        records.extend(self.kernel_records(&key));
        let mut helpers = Vec::new();
        if let Some(g) = &interface.gs_compute {
            match relift_gpu_nv::translate::gs_pass_vertex(&g.sph, &self.host) {
                Ok(w) => helpers.push((lead_key(GS_PASS, &key), compress(&w)?, w.len() as u32)),
                Err(why) => return Ok(Item::Failed(why.0)),
            }
        }
        if let Some(m) = self.pipes.member(&key) {
            records.extend(mesh::records(
                m,
                interface.host.mesh,
                interface.mesh_slots,
                interface.first_task_array,
            ));
            if m.role == mesh::Role::Mesh && interface.host.mesh == MeshPath::Compute {
                match mesh::helpers(&key, m, &self.host, interface.mesh_slots) {
                    Ok(list) => {
                        for (k, w) in list {
                            helpers.push((k, compress(&w)?, w.len() as u32));
                        }
                    }
                    Err(why) => return Ok(Item::Failed(why)),
                }
            }
        }
        Ok(Item::Done {
            frame: compress(&words)?,
            words: words.len() as u32,
            records,
            helpers,
            variants,
        })
    }
}

/// What the key of a vertex program's translation that stashes its outputs
/// is the SHA-256 of, ahead of the program's key (the runtime makes it
/// alike, nvn_shader_helper_key).
const VS_STASH: &[u8] = b"relift vs stash";
/// What the key of a vertex program's position capture variant (for
/// per-object motion, `Options::pos_capture`) is the SHA-256 of, ahead of
/// the program's key.
pub const VS_POSCAP: &[u8] = b"relift vs poscap";
/// What the key of the vertex program that draws a geometry program's
/// rasterized output is the SHA-256 of, ahead of the program's key.
const GS_PASS: &[u8] = b"relift gs pass";

/// The key of a variant of program `key`: the SHA-256 of `lead` and `key`.
fn lead_key(lead: &[u8], key: &[u8; 32]) -> [u8; 32] {
    let mut b = lead.to_vec();
    b.extend_from_slice(key);
    sha256(&b)
}

/// Whether `code` is a program of SPH stage `stage` (1 vertex, 4 geometry).
fn is_stage(code: &[u8], stage: u32) -> bool {
    code.len() >= 4
        && (u32::from_le_bytes([code[0], code[1], code[2], code[3]]) >> 10) & 0xf == stage
}

/// The input primitives a geometry program is translated for besides the
/// triangles its own key holds: the GPU takes the input primitive from the
/// draw, not from the program, so a draw of another primitive needs the
/// translation for it. Their names make the keys ([`gs_input_key`]).
pub const GS_INPUTS: [(&str, GsInput); 4] = [
    ("points", GsInput::Points),
    ("lines", GsInput::Lines),
    ("lines adjacency", GsInput::LinesAdjacency),
    ("triangles adjacency", GsInput::TrianglesAdjacency),
];

/// The key of geometry program `key` translated for input primitive
/// `name` ([`GS_INPUTS`]): the SHA-256 of "relift gs input <name>" and the
/// key (the runtime makes it alike, nvn_shader_gs_key).
#[must_use]
pub fn gs_input_key(name: &str, key: &[u8; 32]) -> [u8; 32] {
    let mut b = format!("relift gs input {name}").into_bytes();
    b.extend_from_slice(key);
    sha256(&b)
}

/// Translates `programs` for the device `device` describes (the bytes of
/// the runtime's `device.json`) and writes the tables in `dir`, a batch of
/// programs at a time on `jobs` threads: a game's translations run to
/// gigabytes, more than memory holds. Without a device the tables are
/// empty: the game has not run on a device yet.
///
/// `progress` hears the programs done and the programs in all after each
/// batch, and stops the work, leaving the old tables, by answering false.
///
/// # Errors
///
/// A file cannot be read or written, `device` is not capabilities, or
/// `progress` stopped the work.
pub fn translate(
    programs: &Programs,
    device: Option<&[u8]>,
    dir: &Path,
    jobs: usize,
    progress: &(dyn Fn(usize, usize) -> bool + Sync),
) -> Result<Built, BoxError> {
    translate_math(programs, device, dir, jobs, Math::Exact, progress)
}

fn writer_id() -> String {
    use std::sync::atomic::{AtomicU64, Ordering};
    static NEXT: AtomicU64 = AtomicU64::new(0);
    format!(
        "{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    )
}

pub fn translate_generation(
    programs: &Programs,
    device: &[u8],
    dir: &Path,
    jobs: usize,
    progress: &(dyn Fn(usize, usize) -> bool + Sync),
) -> Result<Built, BoxError> {
    publish_generation(programs, device, dir, jobs, progress).map(|(built, _)| built)
}

/// [`translate`] for the float math `math`: the files are those of
/// [`table_file`] and the refusals go to `failed.txt` (exact) or
/// `failed-native.txt`.
///
/// # Errors
///
/// As [`translate`].
pub fn translate_math(
    programs: &Programs,
    device: Option<&[u8]>,
    dir: &Path,
    jobs: usize,
    math: Math,
    progress: &(dyn Fn(usize, usize) -> bool + Sync),
) -> Result<Built, BoxError> {
    translate_traced(programs, device, dir, jobs, math, None, progress)
}

/// [`translate_math`] with the programs `trace` selects in trace mode, a
/// debugging table (see [`TraceSel`]).
///
/// # Errors
///
/// As [`translate`].
pub fn translate_traced(
    programs: &Programs,
    device: Option<&[u8]>,
    dir: &Path,
    jobs: usize,
    math: Math,
    trace: Option<&TraceSel>,
    progress: &(dyn Fn(usize, usize) -> bool + Sync),
) -> Result<Built, BoxError> {
    std::fs::create_dir_all(dir)?;
    let root = dir;
    let generation = publish::Generation::new(root)?;
    let dir = &generation.dir;
    // Keep the spool sequential: translate in warm-up order. Missing profile
    // keys never add programs. Locally recorded controls take precedence.
    let mut keys = programs.keys().to_vec();
    let mut priority = HashMap::new();
    let profile = programs.section("priority");
    let trained = programs.section("warmup") == b"trained";
    if !profile.is_empty() {
        for (i, &key) in profile.as_chunks::<32>().0.iter().enumerate() {
            priority.entry(key).or_insert(i + 1);
        }
        if !trained {
            for &key in &keys {
                if programs.control(&key)?.is_some() {
                    priority.insert(key, 0);
                }
            }
        }
        keys.sort_by_key(|k| priority.get(k).copied().unwrap_or(usize::MAX));
    }
    let mut translated = 0;
    let mut failed = String::new();
    let mut refused = BTreeMap::new();
    let mut index: Vec<Frame> = Vec::new();
    let mut interface: Vec<([u8; 32], Vec<[u32; 4]>)> = Vec::new();
    let mut extras: BTreeMap<[u8; 32], (Vec<u8>, u32)> = BTreeMap::new();
    let spool = dir.join(format!(
        "{}.frames.{}",
        table_file(math, "rlspv"),
        writer_id()
    ));
    if let Some(device) = device.filter(|_| !keys.is_empty()) {
        let tr = Translator::with_math(programs, device, math)?.with_trace(trace.cloned());
        let mut spool_file = relift_cache::StreamWriter::new(&spool)?;
        let mut done = 0;
        for batch in keys.chunks(jobs.max(1) * 4) {
            let mut tasks = Vec::new();
            for &raw in batch {
                if !tr.variants.get(&raw).is_some_and(|ids| {
                    ids.iter().any(|id| {
                        tr.pipes
                            .member(id)
                            .is_some_and(|m| m.role == mesh::Role::Mesh)
                    })
                }) {
                    tasks.push((raw, raw));
                }
                if let Some(ids) = tr.variants.get(&raw) {
                    tasks.extend(ids.iter().map(|&id| (raw, id)));
                }
            }
            let mut last_success = None;
            for group in tasks.chunks(batch.len()) {
                let items = relift_proc::workers::parallel_with(jobs, group, |&(raw, key)| {
                    tr.item(programs, raw, key).map_err(|e| e.to_string())
                });
                for (&(raw, key), item) in group.iter().zip(items) {
                    match item? {
                        Item::Skipped => {}
                        Item::Failed(why) => {
                            let _ = writeln!(failed, "{}\t{}", hex(&key), why.replace('\n', " "));
                            *refused.entry(reason_kind(&why)).or_insert(0) += 1;
                        }
                        Item::Done {
                            frame,
                            words,
                            records,
                            helpers,
                            variants,
                        } => {
                            if last_success != Some(raw) {
                                translated += 1;
                                last_success = Some(raw);
                            }
                            for (k, f, w) in helpers {
                                extras.insert(k, (f, w));
                            }
                            for (k, f, w, r) in variants {
                                extras.insert(k, (f, w));
                                interface.push((k, r));
                            }
                            index.push(Frame {
                                key,
                                frame_len: frame.len() as u32,
                                words,
                            });
                            spool_file.write_all(&frame)?;
                            spool_file.write_all(&[0u8; 3][..frame.len().wrapping_neg() % 4])?;
                            interface.push((key, records));
                        }
                    }
                }
            }
            done += batch.len();
            if !progress(done, keys.len()) {
                drop(spool_file);
                return Err("stopped".into());
            }
        }
        spool_file.finish()?;
    }
    let failed_name = match math {
        Math::Exact => FAILED.to_string(),
        m => format!("failed-{}.txt", m.name()),
    };
    relift_cache::write_if_changed(&dir.join(&failed_name), failed.as_bytes())?;

    write_table(
        &dir.join(table_file(math, "rlspv")),
        &spool,
        &index,
        &extras,
        &priority,
        trained,
    )?;
    interface.sort_by_key(|(k, _)| *k);
    relift_cache::write_if_changed(
        &dir.join(table_file(math, "rlspi")),
        &interface_table(&interface),
    )?;
    if let Some(d) = device {
        relift_cache::write_if_changed(&dir.join(device_file(math)), d)?;
    }
    write_stamp_of(dir, math)?;
    generation.commit(root, math, failed_name)?;
    Ok(Built {
        programs: keys.len(),
        translated,
        refused,
    })
}

/// Writes this translator's [`STAMP`] in `dir`, beside the tables it made.
///
/// # Errors
///
/// The file cannot be written.
pub fn write_stamp(dir: &Path) -> std::io::Result<()> {
    write_stamp_of(dir, Math::Exact)
}

/// Writes the [`stamp`] of `math` in `dir`, beside the tables of that mode.
///
/// # Errors
///
/// The file cannot be written.
pub fn write_stamp_of(dir: &Path, math: Math) -> std::io::Result<()> {
    relift_cache::write_if_changed(
        &dir.join(table_file(math, "stamp")),
        format!("{}\n", stamp(math)).as_bytes(),
    )
    .map(drop)
}

/// The stamp of the tables in `dir`, or none when they have no stamp (made
/// by a relift that wrote none).
#[must_use]
pub fn stamp_of(dir: &Path) -> Option<String> {
    stamp_of_mode(dir, Math::Exact)
}

/// The stamp of the tables of `math` in `dir`, or none without one.
#[must_use]
pub fn stamp_of_mode(dir: &Path, math: Math) -> Option<String> {
    let s = std::fs::read_to_string(dir.join(table_file(math, "stamp"))).ok()?;
    let s = s.trim();
    (!s.is_empty()).then(|| s.to_string())
}

/// Writes the table at `path`: the frames of `index` that `spool` holds,
/// in order, with the helper modules `extras` (frame and length in words,
/// by key) among them in key order.
fn write_table(
    path: &Path,
    spool: &Path,
    index: &[Frame],
    extras: &BTreeMap<[u8; 32], (Vec<u8>, u32)>,
    priority: &HashMap<[u8; 32], usize>,
    trained: bool,
) -> Result<(), BoxError> {
    enum Source<'a> {
        Spool(u64),
        Extra(&'a [u8]),
    }
    impl Source<'_> {
        fn read<T>(
            &self,
            from: &mut Option<std::fs::File>,
            length: u32,
            read: impl FnOnce(&mut dyn Read) -> io::Result<T>,
        ) -> io::Result<T> {
            match self {
                Self::Spool(at) => {
                    let file = from
                        .as_mut()
                        .ok_or_else(|| io::Error::other("missing shader spool"))?;
                    file.seek(io::SeekFrom::Start(*at))?;
                    read(&mut file.take(u64::from(length)))
                }
                Self::Extra(data) => read(&mut &data[..]),
            }
        }
    }
    let mut all: Vec<(Frame, Source)> = Vec::with_capacity(index.len() + extras.len());
    let mut at = 0;
    for f in index {
        all.push((*f, Source::Spool(at)));
        at += u64::from(f.frame_len).next_multiple_of(4);
    }
    for (key, (frame, words)) in extras {
        all.push((
            Frame {
                key: *key,
                frame_len: frame.len() as u32,
                words: *words,
            },
            Source::Extra(frame),
        ));
    }
    all.sort_by_key(|(f, _)| (priority.get(&f.key).copied().unwrap_or(usize::MAX), f.key));
    let mut from = (!index.is_empty())
        .then(|| std::fs::File::open(spool))
        .transpose()?;
    let total = all.iter().map(|(f, _)| u64::from(f.words) * 4).sum();
    let dict = train_table_dictionary(all.len(), total, |i, limit, samples| {
        let (f, source) = &all[i];
        source.read(&mut from, f.frame_len, |reader| {
            zstd::stream::read::Decoder::new(reader)?
                .take(limit as u64)
                .read_to_end(samples)?;
            Ok(())
        })
    })?;
    let recoded = spool.with_extension("dict-frames");
    let result = (|| -> Result<(), BoxError> {
        let mut heads: Vec<Frame> = all.iter().map(|(f, _)| *f).collect();
        if !dict.is_empty() {
            let mut writer = relift_cache::StreamWriter::new(&recoded)?;
            let mut c = zstd::bulk::Compressor::with_dictionary(ZSTD_LEVEL, &dict)?;
            let mut module = Vec::new();
            for ((f, source), head) in all.iter().zip(&mut heads) {
                module.clear();
                let want = usize::try_from(u64::from(f.words) * 4)?;
                source.read(&mut from, f.frame_len, |reader| {
                    zstd::stream::read::Decoder::new(reader)?
                        .take(want as u64 + 1)
                        .read_to_end(&mut module)?;
                    Ok(())
                })?;
                if module.len() != want {
                    return Err("shader spool module has the wrong length".into());
                }
                let frame = c.compress(&module)?;
                head.frame_len = u32::try_from(frame.len())?;
                writer.write_all(&frame)?;
                writer.write_all(&[0; 3][..frame.len().wrapping_neg() % 4])?;
            }
            writer.finish()?;
        }
        let mut table = relift_cache::StreamWriter::new(path)?;
        table.write_all(&compressed_head_with_dictionary(&heads, &dict))?;
        if dict.is_empty() {
            for (f, source) in &all {
                let size = u64::from(f.frame_len);
                source.read(&mut from, f.frame_len, |reader| {
                    let mut frame = reader.take(size);
                    relift_cache::copy_stream(&mut frame, &mut table)?;
                    if frame.limit() != 0 || frame.into_inner().read(&mut [0])? != 0 {
                        return Err(io::ErrorKind::UnexpectedEof.into());
                    }
                    Ok(())
                })?;
                table.write_all(&[0; 3][..(size.wrapping_neg() % 4) as usize])?;
            }
        } else {
            relift_cache::copy_stream(std::fs::File::open(&recoded)?, &mut table)?;
        }
        let count = heads
            .iter()
            .take_while(|f| priority.contains_key(&f.key))
            .count();
        if (trained && !heads.is_empty()) || (count > 0 && count < heads.len()) {
            table.write_all(if trained { b"RLWARM01" } else { b"RLPREF01" })?;
            table.write_all(&u32::try_from(count)?.to_le_bytes())?;
        }
        table.finish()?;
        Ok(())
    })();
    if !dict.is_empty() {
        let _ = std::fs::remove_file(&recoded);
    }
    result
}

/// The magic of the interface table: the one writer constant. The runtime
/// (`nvn_shader.c`) opens only this version; a test keeps the two equal.
/// Bump for semantic changes too: `RLSPI006` requires `A2C_SPEC = 0xffffffff`
/// to pass all samples. A matching translator stamp alone cannot prove that
/// a runtime-only relink still speaks the table's shader ABI.
pub const INTERFACE_MAGIC: &[u8; 8] = b"RLSPI006";

/// What the runtime needs of each translation's interface, all
/// little-endian: the magic `RLSPI006` (`RLSPI001` before storage image array
/// records, `RLSPI002` before every record kind had its own number, `RLSPI003`
/// before [`RECORD_STORE_AFFINE`], `RLSPI004` before [`RECORD_LOAD_RANGE`]
/// and [`RECORD_LOAD_AFFINE`]), the entry count (u32), per entry
/// sorted by key the key (32 bytes), the index of its first record and its
/// record count (u32 each), then the records, four u32 each: the record kind
/// (`RECORD_*`), the constant bank and byte offset of the bound handle, and
/// the specialization constant id (zero where a kind has none).
#[must_use]
pub fn interface_table(entries: &[([u8; 32], Vec<[u32; 4]>)]) -> Vec<u8> {
    let mut head = Vec::new();
    let mut recs: Vec<[u32; 4]> = Vec::new();
    head.extend(INTERFACE_MAGIC);
    head.extend((entries.len() as u32).to_le_bytes());
    for (key, rs) in entries {
        head.extend(key);
        head.extend((recs.len() as u32).to_le_bytes());
        head.extend((rs.len() as u32).to_le_bytes());
        recs.extend_from_slice(rs);
    }
    head.extend(recs.iter().flatten().flat_map(|w| w.to_le_bytes()));
    head
}

/// The five records of an affine entry of kind `kind` (see
/// [`RECORD_STORE_AFFINE`]).
fn affine_records(
    recs: &mut Vec<[u32; 4]>,
    kind: u32,
    s: &relift_gpu_nv::translate::AffineStore,
    a: &relift_gpu_nv::translate::AffineSpan,
) {
    let at = s.c0 & 0xffff;
    let ids = s.ids.map(|v| v as u32);
    for (part, (x, y)) in [
        (a.k_lo as u32, a.k_hi as u32),
        (a.lo as u32, a.hi as u32),
        (ids[0], ids[1]),
        (ids[2], ids[3]),
        (ids[4], ids[5]),
    ]
    .into_iter()
    .enumerate()
    {
        recs.push([kind, at | (part as u32) << 16, x, y]);
    }
}

/// The interface records of one translation (see [`interface_table`]).
#[must_use]
pub fn records(i: &Interface) -> Vec<[u32; 4]> {
    let mut recs = Vec::new();
    for &(bank, off) in &i.textures {
        recs.push([RECORD_TEXTURE, bank, off, 0]);
    }
    for &(bank, off) in &i.bound_images {
        recs.push([RECORD_BOUND_IMAGE, bank, off, 0]);
    }
    for (&(bank, off), &spec) in i.texture_kinds.iter().chain(&i.texture_fetch_kinds) {
        recs.push([RECORD_TEXTURE_KIND, bank, off, spec]);
    }
    for (&(bank, off), &spec) in &i.texture_dims {
        recs.push([RECORD_TEXTURE_DIM, bank, off, spec]);
    }
    if i.global_memory {
        recs.push([RECORD_GLOBAL_MEMORY, u32::from(!i.unranged_loads), 0, 0]);
    }
    for (&at, &(lo, hi)) in &i.load_ranges {
        recs.push([RECORD_LOAD_RANGE, at, lo as i32 as u32, hi as i32 as u32]);
    }
    for (s, a) in &i.load_affine {
        affine_records(&mut recs, RECORD_LOAD_AFFINE, s, a);
    }
    if i.global_store {
        recs.push([
            RECORD_GLOBAL_STORE,
            u32::from(i.marks_written_pages),
            i.unmarked_stores,
            u32::from(
                !i.unranged_stores && (!i.store_ranges.is_empty() || !i.store_affine.is_empty()),
            ),
        ]);
        for (s, &(lo, hi)) in &i.store_ranges {
            recs.push([
                RECORD_STORE_RANGE,
                (s.c0 & 0xffff) | (s.bank & 0xff) << 16,
                s.offset,
                u32::from(lo as i16 as u16) | u32::from(hi as i16 as u16) << 16,
            ]);
        }
        for (s, a) in &i.store_affine {
            affine_records(&mut recs, RECORD_STORE_AFFINE, s, a);
        }
    }
    for (&at, &(lo, hi)) in &i.base_ranges {
        recs.push([RECORD_BASE_RANGE, at, lo as i32 as u32, hi as i32 as u32]);
    }
    if i.bound_stores {
        recs.push([RECORD_BOUND_STORE, u32::from(i.bound_stores_marked), 0, 0]);
    }
    if i.word_mask && !i.word_mask_partial {
        recs.push([RECORD_WORD_MASK, 0, 0, 0]);
    }
    if i.bindless {
        recs.push([RECORD_BINDLESS, 0, 0, 0]);
    }
    if i.interlock {
        recs.push([RECORD_INTERLOCK, 0, 0, 0]);
    }
    if i.register_handles {
        recs.push([RECORD_REGISTER_HANDLES, 0, 0, 0]);
    }
    if i.register_handles && i.handle_untraced {
        recs.push([RECORD_HANDLE_UNTRACED, 0, 0, 0]);
    }
    for l in &i.handle_loads {
        recs.push([RECORD_HANDLE_LOAD, l.slot, l.ops.len() as u32, 0]);
        for o in &l.ops {
            recs.push([RECORD_HANDLE_OP, o[0], o[1], o[2]]);
        }
    }
    for h in &i.handle_sources {
        recs.push([RECORD_HANDLE_SOURCE, h.bank, h.offset, u32::from(h.indexed)]);
    }
    for &k in &i.storage_slots {
        recs.push([RECORD_STORAGE_SLOT, k, 0, 0]);
    }
    if i.trace_words != 0 {
        recs.push([RECORD_TRACE, i.trace_words, 0, 0]);
    }
    if let Some(d) = i.shared_declared {
        recs.push([RECORD_SHARED_DECLARED, d, i.shared_beyond_declared, 0]);
    }
    let first_image = image_binding(ImageKind::Float, ImageDim::D1);
    for &b in i.texture_bindings.range(first_image..) {
        recs.push([RECORD_IMAGE_BINDING, b, 0, 0]);
    }
    for (k, &(stride, stream)) in i.xfb.iter().enumerate() {
        recs.push([RECORD_XFB, k as u32, stride, stream]);
    }
    if let Some(g) = &i.gs_compute {
        recs.push([
            RECORD_GS_COMPUTE,
            g.row_words,
            g.max_vertices,
            g.topology | g.invocations << 8,
        ]);
    }
    if let Some(m) = &i.xfb_memory {
        recs.push([
            RECORD_XFB_MEMORY,
            m.record_bytes,
            m.slots_per_primitive,
            m.topology,
        ]);
        for (b, sel) in m.select.iter().enumerate() {
            for (w, four) in sel.chunks(4).enumerate() {
                let mut v = [0xff_u8; 4];
                v[..four.len()].copy_from_slice(four);
                recs.push([
                    RECORD_XFB_SELECT,
                    b as u32,
                    4 * w as u32,
                    u32::from_le_bytes(v),
                ]);
            }
        }
    }
    recs
}

#[cfg(test)]
pub(crate) mod tests {
    #[test]
    fn a_geometry_programs_input_variants_have_the_runtimes_keys() {
        let key: [u8; 32] = std::array::from_fn(|i| i as u8);
        assert_eq!(
            hex(&super::gs_input_key("points", &key)),
            "008aa8d233739418c9b9a2d7dd7fa6eee7767768a25f3efac5451412843eae26"
        );
    }

    /// Every `RECORD_*` kind of the table writer, by name and number.
    fn record_kinds() -> Vec<(String, u32)> {
        let mut out = Vec::new();
        for src in [include_str!("lib.rs"), include_str!("mesh.rs")] {
            for l in src.lines() {
                let l = l
                    .trim_start_matches("pub(crate) ")
                    .trim_start_matches("pub ");
                let Some(l) = l.strip_prefix("const RECORD_") else {
                    continue;
                };
                let Some((name, rest)) = l.split_once(": u32 = ") else {
                    continue;
                };
                if let Ok(n) = rest.trim_end_matches(';').parse::<u32>() {
                    out.push((format!("RECORD_{name}"), n));
                }
            }
        }
        out
    }

    #[test]
    fn every_record_kind_has_its_own_number() {
        let kinds = record_kinds();
        assert!(kinds.len() >= 20, "found only {} record kinds", kinds.len());
        for (i, (a, n)) in kinds.iter().enumerate() {
            for (b, m) in &kinds[i + 1..] {
                assert_ne!(n, m, "{a} and {b} are both record kind {n}");
            }
        }
    }

    #[test]
    fn the_runtimes_record_kinds_are_the_writers() {
        let h = include_str!("../../../runtime/guests/switch/nvn/nvn_priv.h");
        let mut c: Vec<(String, u32)> = Vec::new();
        for l in h.lines() {
            if let Some(r) = l.strip_prefix("#define NVN_IFACE_") {
                let mut it = r.split_whitespace();
                if let (Some(name), Some(n)) = (it.next(), it.next())
                    && let Some(n) = n.strip_suffix('u').and_then(|n| n.parse::<u32>().ok())
                {
                    c.push((format!("RECORD_{name}"), n));
                }
            }
        }
        for (i, (a, n)) in c.iter().enumerate() {
            for (b, m) in &c[i + 1..] {
                assert_ne!(n, m, "the runtime numbers {a} and {b} alike ({n})");
            }
        }
        let rust = record_kinds();
        for (name, n) in &c {
            if let Some((_, r)) = rust.iter().find(|(r, _)| r == name) {
                assert_eq!(r, n, "{name}: the writer says {r}, the runtime {n}");
            }
        }
        for (name, n) in &rust {
            if !name.starts_with("RECORD_MESH") {
                let found = c.iter().find(|(c, _)| c == name);
                assert_eq!(
                    found.map(|f| f.1),
                    Some(*n),
                    "{name} is not in nvn_priv.h as {n}"
                );
            }
        }
    }

    /// The writer's records for a sparse element with x IDs and a word
    /// with y and z IDs are, word for word, the records the
    /// runtime's test of `nvn_store_ranges` reads (between the markers in
    /// test_nvn_module.c), so both sides agree on the layout.
    #[test]
    fn affine_store_records_are_the_runtimes() {
        use relift_gpu_nv::translate::{AffineSpan, AffineStore};
        let mut i = Interface {
            global_store: true,
            unmarked_stores: 1,
            ..Interface::default()
        };
        i.store_affine.insert(
            AffineStore {
                c0: 0x18,
                ids: [256, 0, 0, 32, 0, 0],
            },
            AffineSpan {
                k_lo: 0,
                k_hi: 0x1c,
                lo: 0,
                hi: 0x1f,
            },
        );
        i.store_affine.insert(
            AffineStore {
                c0: 0x50,
                ids: [0, 32, 4096, 0, 4, 512],
            },
            AffineSpan {
                k_lo: 0,
                k_hi: 0,
                lo: 0x10,
                hi: 0x13,
            },
        );
        let ours = records(&i);
        let c = include_str!("../../../runtime/guests/switch/tests/test_nvn_module.c");
        let (_, rest) = c
            .split_once("/* affine records: begin */")
            .expect("the begin marker");
        let (body, _) = rest
            .split_once("/* affine records: end */")
            .expect("the end marker");
        let kinds = record_kinds();
        let num = |t: &str| -> u32 {
            let t = t.trim().trim_end_matches('u');
            if let Some(name) = t.strip_prefix("NVN_IFACE_") {
                let want = format!("RECORD_{name}");
                return kinds.iter().find(|(n, _)| *n == want).expect("a kind").1;
            }
            u32::from_str_radix(t.trim_start_matches("0x"), 16).expect("a hex word")
        };
        let theirs: Vec<[u32; 4]> = body
            .lines()
            .filter_map(|l| {
                let l = l
                    .trim()
                    .strip_prefix('{')?
                    .trim_end_matches(',')
                    .strip_suffix('}')?;
                let w: Vec<u32> = l.split(',').map(num).collect();
                Some([w[0], w[1], w[2], w[3]])
            })
            .collect();
        assert_eq!(theirs.len(), 11);
        assert_eq!(ours, theirs);
    }

    /// The writer's load records for two constant ranges (one signed) and
    /// a strided 16-byte load are, word for word, the records the runtime's test of
    /// `nvn_load_ranges` reads (between the markers in test_nvn_module.c).
    #[test]
    fn load_records_are_the_runtimes() {
        use relift_gpu_nv::translate::{AffineSpan, AffineStore};
        let mut i = Interface {
            global_memory: true,
            ..Interface::default()
        };
        i.load_ranges.insert(0x38, (9, 0x1e));
        i.load_ranges.insert(0x18, (-0x14, 0x2b));
        i.load_affine.insert(
            AffineStore {
                c0: 0x68,
                ids: [64, 0, 0, 16, 0, 0],
            },
            AffineSpan {
                k_lo: 0,
                k_hi: 0,
                lo: 0,
                hi: 0xf,
            },
        );
        let ours = records(&i);
        let c = include_str!("../../../runtime/guests/switch/tests/test_nvn_module.c");
        let (_, rest) = c
            .split_once("/* load records: begin */")
            .expect("the begin marker");
        let (body, _) = rest
            .split_once("/* load records: end */")
            .expect("the end marker");
        let kinds = record_kinds();
        let num = |t: &str| -> u32 {
            let t = t.trim().trim_end_matches('u');
            if let Some(name) = t.strip_prefix("NVN_IFACE_") {
                let want = format!("RECORD_{name}");
                return kinds.iter().find(|(n, _)| *n == want).expect("a kind").1;
            }
            u32::from_str_radix(t.trim_start_matches("0x"), 16).expect("a hex word")
        };
        let theirs: Vec<[u32; 4]> = body
            .lines()
            .filter_map(|l| {
                let l = l
                    .trim()
                    .strip_prefix('{')?
                    .trim_end_matches(',')
                    .strip_suffix('}')?;
                let w: Vec<u32> = l.split(',').map(num).collect();
                Some([w[0], w[1], w[2], w[3]])
            })
            .collect();
        assert_eq!(theirs.len(), 8);
        assert_eq!(ours, theirs);
        i.unranged_loads = true;
        assert!(records(&i).contains(&[RECORD_GLOBAL_MEMORY, 0, 0, 0]));
    }

    #[test]
    fn an_interlocked_fragment_program_has_its_record() {
        let mut i = Interface::default();
        assert!(!records(&i).iter().any(|r| r[0] == RECORD_INTERLOCK));
        i.interlock = true;
        assert!(records(&i).contains(&[RECORD_INTERLOCK, 0, 0, 0]));
    }

    /// The runtime finds a vertex program's position capture variant at
    /// the SHA-256 of "relift vs poscap" and the program's key.
    #[test]
    fn a_vertex_programs_position_capture_variant_has_its_key() {
        let key: [u8; 32] = std::array::from_fn(|i| i as u8);
        let mut b = b"relift vs poscap".to_vec();
        b.extend_from_slice(&key);
        assert_eq!(super::lead_key(super::VS_POSCAP, &key), super::sha256(&b));
        assert_ne!(
            super::lead_key(super::VS_POSCAP, &key),
            super::lead_key(super::VS_STASH, &key)
        );
    }

    #[test]
    fn the_interface_table_has_the_magic_the_runtime_opens() {
        assert!(super::interface_table(&[]).starts_with(super::INTERFACE_MAGIC));
        let c = std::fs::read_to_string(concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/../../runtime/guests/switch/nvn/nvn_shader.c"
        ))
        .unwrap();
        let magic = std::str::from_utf8(super::INTERFACE_MAGIC).unwrap();
        assert!(
            c.contains(&format!("\"rlspi\", \"{magic}\", true")),
            "the runtime reads the interface table with magic {magic}"
        );
        assert!(!c.contains("\"rlspi\", \"RLSPI002\", true"));
        assert!(!c.contains("\"rlspi\", \"RLSPI003\", true"));
        assert!(!c.contains("\"rlspi\", \"RLSPI004\", true"));
    }

    use super::*;
    use std::path::PathBuf;

    /// A fresh folder for a test under the workspace's target folder.
    pub(crate) fn scratch(tag: &str) -> PathBuf {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../target")
            .join(format!("relift-table-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn store_ranges_are_recorded_and_cover_the_global_store_record() {
        use relift_gpu_nv::translate::BankSum;
        let mut i = Interface {
            global_store: true,
            ..Interface::default()
        };
        i.store_ranges.insert(
            BankSum {
                c0: 0x90,
                bank: 1,
                offset: 8,
            },
            (-0x47, 0x47),
        );
        let r = records(&i);
        assert!(r.contains(&[RECORD_GLOBAL_STORE, 0, 0, 1]));
        assert!(r.contains(&[RECORD_STORE_RANGE, 0x1_0090, 8, 0x0047_ffb9]));
        i.unranged_stores = true;
        assert!(records(&i).contains(&[RECORD_GLOBAL_STORE, 0, 0, 0]));
    }

    #[test]
    fn base_ranges_are_recorded_signed() {
        let mut i = Interface::default();
        i.compute_bases.extend([0x110, 0x120]);
        i.base_ranges.insert(0x120, (-3, 7));
        i.unranged_bases.insert(0x110);
        let r = records(&i);
        assert!(r.contains(&[RECORD_BASE_RANGE, 0x120, 0xffff_fffd, 7]));
        assert_eq!(r.iter().filter(|r| r[0] == RECORD_BASE_RANGE).count(), 1);
    }

    #[test]
    fn a_reason_kind_drops_its_details() {
        assert_eq!(
            reason_kind("BAR at 0x1640 in non-uniform control flow"),
            "BAR at _ in non-uniform control flow"
        );
        assert_eq!(
            reason_kind("decode at 0x3a0: 0011e4000d00403f0000000003ff7f8c: form"),
            "decode at _ _ form"
        );
        assert_eq!(reason_kind("no end"), "no end");
    }

    #[test]
    fn stores_through_slots_and_bases_are_recorded_with_whether_they_mark() {
        let mut i = Interface::default();
        assert!(records(&i).iter().all(|r| r[0] != RECORD_BOUND_STORE));
        i.bound_stores = true;
        assert!(records(&i).contains(&[RECORD_BOUND_STORE, 0, 0, 0]));
        i.bound_stores_marked = true;
        assert!(records(&i).contains(&[RECORD_BOUND_STORE, 1, 0, 0]));
    }

    #[test]
    fn a_kernel_s_declared_shared_size_is_recorded() {
        let mut i = Interface::default();
        assert!(records(&i).iter().all(|r| r[0] != RECORD_SHARED_DECLARED));
        i.shared_declared = Some(0x6000);
        i.shared_beyond_declared = 4;
        assert!(records(&i).contains(&[RECORD_SHARED_DECLARED, 0x6000, 4, 0]));
        let key = [7u8; 32];
        let json = format!(
            r#"[{{"name": "k", "program": "{0}", "shared": 24576, "externs": [[4, 0, "__assertfail"]]}}, {{"name": "k2", "program": "{0}", "shared": 0}}]"#,
            hex(&key)
        );
        let m = kernel_shared(json.as_bytes()).unwrap();
        assert_eq!(m.len(), 1);
        let k = &m[&key];
        assert_eq!(k.shared, 0x6000);
        assert_eq!(
            k.names,
            vec!["k", "k2"],
            "kernels with the same code share a program and keep both names"
        );
        assert_eq!(
            k.externs.get(&(4, 0)).map(String::as_str),
            Some("__assertfail")
        );
        assert_eq!(kernel_name_hash(""), 0x811c_9dc5);
        assert_eq!(kernel_name_hash("a"), 0xe40c_292c);
        assert!(kernel_shared(b"").unwrap().is_empty());
    }

    #[test]
    fn a_register_handle_is_recorded_as_bindless() {
        let mut i = Interface::default();
        assert!(records(&i).iter().all(|r| r[0] != RECORD_BINDLESS));
        i.bindless = true;
        assert!(records(&i).contains(&[RECORD_BINDLESS, 0, 0, 0]));
    }

    #[test]
    fn every_storage_image_array_a_program_uses_is_recorded() {
        let mut i = Interface::default();
        let image = image_binding(ImageKind::Raw32, ImageDim::D2);
        i.texture_bindings.extend([1, 31, image]);
        let recs: Vec<_> = records(&i)
            .into_iter()
            .filter(|r| r[0] == RECORD_IMAGE_BINDING)
            .collect();
        assert_eq!(recs, [[RECORD_IMAGE_BINDING, image, 0, 0]]);
        let x = Interface {
            xfb: vec![(16, 0), (24, 1)],
            ..Interface::default()
        };
        assert_eq!(
            records(&x),
            [[RECORD_XFB, 0, 16, 0], [RECORD_XFB, 1, 24, 1]]
        );
        let m = Interface {
            xfb: vec![(24, 0)],
            xfb_memory: Some(relift_gpu_nv::translate::XfbMemory {
                record_bytes: 28,
                slots_per_primitive: 1,
                select: vec![vec![32, 33, 34, 36, 40, 41]],
                topology: 1,
            }),
            ..Interface::default()
        };
        assert_eq!(
            records(&m)[1..],
            [
                [RECORD_XFB_MEMORY, 28, 1, 1],
                [RECORD_XFB_SELECT, 0, 0, 0x2422_2120],
                [RECORD_XFB_SELECT, 0, 4, 0xffff_2928]
            ]
        );
    }

    #[test]
    fn a_key_is_the_hex_name_of_a_program() {
        let k = hex_key(&format!("{}.bin", "ab".repeat(32))).unwrap();
        assert_eq!(k, [0xab; 32]);
        assert_eq!(hex(&k), "ab".repeat(32));
        assert!(hex_key("ab.bin").is_none());
    }

    const CAPS: &str =
        r#"{"capabilities": {"device": {"extensions": {}, "features": {}, "properties": {}}}}"#;

    fn caps(properties: &str, features: &str, extensions: &str) -> Vec<u8> {
        format!(
            r#"{{"capabilities": {{"device": {{"extensions": {{{extensions}}}, "features": {{{features}}}, "properties": {{{properties}}}}}}}}}"#
        )
        .into_bytes()
    }

    #[test]
    fn the_device_key_ignores_what_the_translator_does_not_read() {
        let base = device_key(&caps(r#""maxComputeSharedMemorySize": 49152"#, "", "")).unwrap();
        let other = device_key(&caps(
            r#""maxComputeSharedMemorySize": 49152, "standardSampleLocations": true, "framebufferColorSampleCounts": 31"#,
            "",
            "",
        ))
        .unwrap();
        assert_eq!(base, other);
        let spaced =
            device_key(&caps(r#"  "maxComputeSharedMemorySize":   49152 "#, "", "")).unwrap();
        assert_eq!(base, spaced);
        let changed = device_key(&caps(r#""maxComputeSharedMemorySize": 32768"#, "", "")).unwrap();
        assert_ne!(base, changed);
        let feature = device_key(&caps(
            r#""maxComputeSharedMemorySize": 49152"#,
            r#""shaderInt64": true"#,
            "",
        ))
        .unwrap();
        assert_ne!(base, feature);
    }

    #[test]
    fn corrected_wave32_tables_need_both_the_device_and_math_key() {
        let key = |matrix: bool| {
            device_key_hash(&caps(
                r#""minSubgroupSize":32,"maxSubgroupSize":64,"requiredSubgroupSizeStages":32,"subgroupSupportedStages":32"#,
                &format!(r#""subgroupSizeControl":true,"computeFullSubgroups":true,"rdna3Wave32Matrix":{matrix}"#),
                "",
            ))
            .unwrap()
        };
        assert_ne!(key(false), key(true));
        assert_ne!(stamp(Math::Exact), stamp(Math::Native));
    }

    #[test]
    fn glsl_fma_matters_only_without_a_fused_fma_extension() {
        let fma = |glsl: u8, ext: &str, feat: &str| {
            device_key(&caps(&format!(r#""glslFmaFused32": {glsl}"#), feat, ext)).unwrap()
        };
        let fused = (r#""VK_KHR_shader_fma": 1"#, r#""shaderFmaFloat32": true"#);
        assert_eq!(fma(0, fused.0, fused.1), fma(1, fused.0, fused.1));
        assert_ne!(fma(0, "", ""), fma(1, "", ""));
    }

    #[test]
    fn the_device_key_of_something_else_is_an_error() {
        assert!(device_key(b"{}").is_err());
    }

    pub(super) fn exit() -> u128 {
        0x14d | (4 << 9) | (7 << 12) | (7 << 87) | (7 << 110) | (7 << 113)
    }

    pub(super) fn bra_self() -> u128 {
        0x147 | (4 << 9) | (7 << 12) | (0xffff_ffff_fffc << 34) | (7 << 87)
    }

    pub(super) fn words(ws: &[u128]) -> Vec<u8> {
        ws.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    #[test]
    fn compute_tables_mark_pages_but_not_the_unused_word_window() {
        let d = scratch("word-window");
        std::fs::create_dir_all(d.join("programs")).unwrap();
        let set = Programs::dir(&d).unwrap();
        let mut translator = Translator::new(&set, CAPS.as_bytes()).unwrap();
        translator.host = HostProfile::presets()
            .into_iter()
            .find(|h| h.mirror_writes && h.bda)
            .unwrap();
        let code = words(&[
            0x000f_c400_0788_c0ff_0000_0008_08ff_7812,
            0x000f_e200_078a_10ff_0000_4400_0502_4a11,
            0x000f_e200_028e_06ff_0000_4500_ff03_4624,
            0x0001_e800_0010_a900_0000_0009_0200_4386,
            exit(),
            bra_self(),
        ]);
        let (spv, iface) = translator.raw(sha256(&code), code).unwrap();
        assert!(iface.bound_stores_marked);
        assert!(!iface.word_mask);
        let mut ops = &spv[5..];
        let mut marks = 0;
        while !ops.is_empty() {
            marks += usize::from(ops[0] & 0xffff == 241);
            ops = &ops[(ops[0] >> 16) as usize..];
        }
        assert_eq!(marks, 2, "only the first and last page marks");
    }

    #[test]
    fn the_native_tables_carry_their_own_device_record() {
        let d = scratch("nativedev");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        let code = words(&[exit(), bra_self()]);
        relift_cache::write_if_changed(
            &src.join("programs")
                .join(format!("{}.bin", hex(&sha256(&code)))),
            &code,
        )
        .unwrap();
        let set = Programs::dir(&src).unwrap();
        let all = |_: usize, _: usize| true;
        translate_math(
            &set,
            Some(CAPS.as_bytes()),
            &d.join("n"),
            1,
            Math::Native,
            &all,
        )
        .unwrap();
        assert_eq!(
            std::fs::read(d.join("n").join(device_file(Math::Native))).unwrap(),
            CAPS.as_bytes()
        );
        assert!(
            !d.join("n").join(DEVICE_FILE).exists(),
            "exact record not made by a native run"
        );
        assert_eq!(device_file(Math::Native), "table-native.device");
        assert_eq!(device_file(Math::Exact), DEVICE_FILE);
    }

    #[test]
    fn streamed_table_trains_one_dictionary_for_primary_and_helper_frames() {
        let d = scratch("dictionary");
        let spool = d.join(SPOOL);
        let mut file = relift_cache::StreamWriter::new(&spool).unwrap();
        let mut state = 1u32;
        let mut module = vec![0x0723_0203];
        for _ in 1..16_384 {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            module.push(state);
        }
        let mut index = Vec::new();
        let mut extras = BTreeMap::new();
        let mut expected = BTreeMap::new();
        let priority = HashMap::from([([63; 32], 1), ([17; 32], 2)]);
        let order = [63, 17]
            .into_iter()
            .chain((0..64).filter(|i| ![63, 17].contains(i)));
        for i in order {
            module[2] = u32::from(i);
            let key = [i; 32];
            let frame = compress(&module).unwrap();
            let words = module.len() as u32;
            expected.insert(
                key,
                module
                    .iter()
                    .flat_map(|w| w.to_le_bytes())
                    .collect::<Vec<_>>(),
            );
            if i == 17 {
                extras.insert(key, (frame, words));
            } else {
                index.push(Frame {
                    key,
                    frame_len: frame.len() as u32,
                    words,
                });
                file.write_all(&frame).unwrap();
                file.write_all(&[0; 3][..frame.len().wrapping_neg() % 4])
                    .unwrap();
            }
        }
        file.finish().unwrap();
        let ordinary_size =
            std::fs::metadata(&spool).unwrap().len() as usize + extras[&[17; 32]].0.len();
        let target = d.join(TABLE);
        write_table(&target, &spool, &index, &extras, &priority, true).unwrap();
        let out = std::fs::read(&target).unwrap();
        assert_eq!(
            &out[..8],
            b"RLSPV003",
            "streamed writer did not train a dictionary"
        );
        let u32_at = |i| u32::from_le_bytes(out[i..i + 4].try_into().unwrap()) as usize;
        assert_eq!(u32_at(8), 64);
        let dict_at = 16 + 64 * 48;
        let dict = &out[dict_at..dict_at + u32_at(12)];
        assert!(!dict.is_empty());
        let mut decoder = zstd::bulk::Decompressor::with_dictionary(dict).unwrap();
        let mut offsets = Vec::new();
        for (i, (key, raw)) in expected.iter().enumerate() {
            let entry = 16 + 48 * i;
            assert_eq!(&out[entry..entry + 32], key);
            let at = u64::from_le_bytes(out[entry + 32..entry + 40].try_into().unwrap()) as usize;
            let frame = &out[at..at + u32_at(entry + 40)];
            assert_eq!(at % 4, 0);
            assert_eq!(u32_at(entry + 44) * 4, raw.len());
            assert!(zstd::bulk::decompress(frame, raw.len()).is_err());
            assert_eq!(decoder.decompress(frame, raw.len()).unwrap(), *raw);
            offsets.push(at);
        }
        assert_eq!(offsets[63], (dict_at + dict.len()).next_multiple_of(4));
        assert!(offsets[63] < offsets[17] && offsets[17] < offsets[0]);
        assert_eq!(&out[out.len() - 12..], b"RLWARM01\x02\0\0\0");
        assert!(out.len() < ordinary_size);
        if let Some(export) = std::env::var_os("RELIFT_TEST_DICTIONARY_FIXTURE") {
            relift_cache::write_if_changed(Path::new(&export), &out).unwrap();
        }
        write_table(&target, &spool, &index, &extras, &priority, false).unwrap();
        let ordinary = std::fs::read(&target).unwrap();
        assert_eq!(&ordinary[..ordinary.len() - 12], &out[..out.len() - 12]);
        assert_eq!(&ordinary[ordinary.len() - 12..], b"RLPREF01\x02\0\0\0");
        assert!(!spool.with_extension("dict-frames").exists());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn primitive_sidecar_is_exactly_one_header() {
        let d = scratch("primitive");
        std::fs::create_dir_all(d.join("programs")).unwrap();
        let mut code = vec![0; 128];
        code[..4].copy_from_slice(&0xc81u32.to_le_bytes());
        code[16..20].copy_from_slice(&0xff00_0000u32.to_le_bytes());
        code.extend(words(&[exit(), bra_self()]));
        let key = sha256(&code);
        relift_cache::write_if_changed(
            &d.join("programs").join(format!("{}.bin", hex(&key))),
            &code,
        )
        .unwrap();
        let mut mesh = [0; 0xe0];
        mesh[0x56] = 7;
        mesh[0x58] = 32;
        mesh[0x5f] = 3;
        mesh[0x60] = 96;
        mesh[0x62] = 32;
        mesh[0x68] = 128;
        let read = |offset: u32, size: usize| {
            let mut header = mesh;
            header[0x64..0x68].copy_from_slice(&offset.to_le_bytes());
            let record = serde_json::json!([{"mesh":hex(&key),"mesh_glslc":header.iter().map(|b|format!("{b:02x}")).collect::<String>(),"primitive_sph":format!("81000000{}", "00".repeat(size-4))}]);
            relift_cache::write_if_changed(&d.join("meshes.json"), record.to_string().as_bytes())
                .unwrap();
            mesh::Pipelines::read(&Programs::dir(&d).unwrap(), &HostProfile::nvidia())
        };
        assert!(read(16, 129).is_err());
        assert!(read(16, 127).is_err());
        let pipes = read(u32::MAX, 128).unwrap();
        assert_eq!(
            pipes
                .member(pipes.variants[&key].first().unwrap())
                .unwrap()
                .shape
                .pipeline
                .primitive_sph
                .unwrap()[0],
            0x81
        );
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn colliding_kernel_names_remain_distinguishable() {
        let d = scratch("kernel-collision");
        std::fs::create_dir_all(&d).unwrap();
        let raw = [1; 32];
        assert_eq!(kernel_name_hash("costarring"), kernel_name_hash("liquid"));
        let records = ["costarring", "liquid", "synthetic_kernel_long_name"]
            .map(|name| serde_json::json!({"name":name,"shared":0,"program":hex(&raw)}));
        relift_cache::write_if_changed(&d.join(KERNELS), &serde_json::to_vec(&records).unwrap())
            .unwrap();
        let p = Programs::dir(&d).unwrap();
        let tr = Translator::new(&p, CAPS.as_bytes()).unwrap();
        let recs = tr.kernel_records(&raw);
        assert_eq!(
            recs.iter().filter(|r| r[0] == RECORD_KERNEL_NAME).count(),
            3
        );
        for (mut i, name) in [
            (0, "costarring"),
            (2, "liquid"),
            (4, "synthetic_kernel_long_name"),
        ] {
            assert_eq!(
                recs[i],
                [
                    RECORD_KERNEL_NAME,
                    kernel_name_hash(name),
                    name.len() as u32,
                    1
                ]
            );
            for part in name.as_bytes().chunks(12) {
                i += 1;
                let bytes: Vec<u8> = recs[i][1..].iter().flat_map(|w| w.to_le_bytes()).collect();
                assert_eq!(&bytes[..part.len()], part);
                assert!(bytes[part.len()..].iter().all(|&b| b == 0));
            }
        }
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn xfb_controls_share_code_but_not_table_keys() {
        let d = scratch("xfb-variants");
        let src = d.join("src");
        let files = src.join("programs");
        std::fs::create_dir_all(&files).unwrap();
        relift_cache::write_if_changed(&src.join(ARCH_FILE), b"sm53").unwrap();
        let mut code = maxwell_exit();
        code[..4].copy_from_slice(&(2u32 | 3 << 5 | 1 << 10).to_le_bytes());
        let raw = sha256(&code);
        relift_cache::write_if_changed(&files.join(format!("{}.bin", hex(&raw))), &code).unwrap();
        let mut expected = vec![raw];
        for count in [3, 4] {
            let mut ctl = vec![0u8; 0x800];
            ctl[..4].copy_from_slice(&0x9876_1234u32.to_le_bytes());
            ctl[0xdc] = 32;
            ctl[0x4dc] = count;
            ctl[0x6dc] = count * 4;
            ctl[0x6e8] = 1;
            ctl[0x6ec] = 1;
            let mut bytes = b"xfb1".to_vec();
            bytes.extend([1, count * 4, 0, 0, 1, 32, 0, count]);
            let k = sha256(format!("{}{}", hex(&raw), hex(&sha256(&bytes))).as_bytes());
            expected.push(k);
            relift_cache::write_if_changed(
                &files.join(format!("{}.{}.ctl", hex(&raw), hex(&k))),
                &ctl,
            )
            .unwrap();
        }
        expected.sort_unstable();
        let device = caps(
            "",
            r#""transformFeedback": true"#,
            r#""VK_EXT_transform_feedback": 1"#,
        );
        let dir = Programs::dir(&src).unwrap();
        let pack = Programs::pack(dir.to_pack(3).unwrap()).unwrap();
        for set in [&dir, &pack] {
            assert_eq!(set.keys(), &[raw]);
            translate(set, Some(&device), &d, 1, &|_, _| true).unwrap();
            let data = std::fs::read(d.join(TABLE)).unwrap();
            let n = u32::from_le_bytes(data[8..12].try_into().unwrap()) as usize;
            let keys: Vec<[u8; 32]> = data[12..12 + 48 * n]
                .as_chunks::<48>()
                .0
                .iter()
                .map(|e| e[..32].try_into().unwrap())
                .collect();
            assert_eq!(keys, expected);
        }
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn split_registration_has_task_and_unpaired_mesh_rows() {
        let d = scratch("split-registration");
        std::fs::create_dir_all(d.join("programs")).unwrap();
        let mut code = vec![0; 128];
        code[..4].copy_from_slice(&0xc81u32.to_le_bytes());
        code[16..20].copy_from_slice(&0xff00_0000u32.to_le_bytes());
        code.extend(words(&[exit(), bra_self()]));
        let key = sha256(&code);
        relift_cache::write_if_changed(
            &d.join("programs").join(format!("{}.bin", hex(&key))),
            &code,
        )
        .unwrap();
        let mut mesh = [0; 0xe0];
        mesh[0x56] = 7;
        mesh[0x58] = 32;
        mesh[0x5f] = 3;
        mesh[0x60] = 96;
        mesh[0x62] = 32;
        code[..4].copy_from_slice(&0x481u32.to_le_bytes());
        let task_key = sha256(&code);
        relift_cache::write_if_changed(
            &d.join("programs").join(format!("{}.bin", hex(&task_key))),
            &code,
        )
        .unwrap();
        let frag_key = [0x43; 32];
        let encode = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
        let records = [16].map(|lanes| {
            let mut task=[0u8;0xe0];
            task[0x56]=6;
            task[0x58]=lanes;
            serde_json::json!({"mesh":hex(&key),"mesh_glslc":encode(&mesh),"task":hex(&task_key),"task_glslc":encode(&task),"fragment":hex(&frag_key)})
        });
        relift_cache::write_if_changed(
            &d.join("meshes.json"),
            &serde_json::to_vec(&records).unwrap(),
        )
        .unwrap();
        let dir = Programs::dir(&d).unwrap();
        let result = translate(&dir, Some(CAPS.as_bytes()), &d, 1, &|_, _| true).unwrap();
        let data = std::fs::read(d.join(INTERFACES)).unwrap();
        let count = u32::from_le_bytes(data[8..12].try_into().unwrap()) as usize;
        let has = |k: &[u8; 32]| {
            data[12..12 + 40 * count]
                .as_chunks::<40>()
                .0
                .iter()
                .any(|row| &row[..32] == k)
        };
        assert!(
            has(&task_key),
            "raw task lookup absent: {:?}",
            result.refused
        );
        let unpaired = sha256(
            format!(
                "{}61214d287e655bcd17c764bad02b0560b28e0450e130ddc4adb74cbb5a10fb29",
                hex(&key)
            )
            .as_bytes(),
        );
        assert!(has(&unpaired), "mesh-only lookup absent");
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn shared_mesh_has_distinct_task_pipeline_keys() {
        let d = scratch("mesh-variants");
        std::fs::create_dir_all(d.join("programs")).unwrap();
        let mut code = vec![0; 128];
        code[..4].copy_from_slice(&0xc81u32.to_le_bytes());
        code[16..20].copy_from_slice(&0xff00_0000u32.to_le_bytes());
        code.extend(words(&[exit(), bra_self()]));
        let key = sha256(&code);
        relift_cache::write_if_changed(
            &d.join("programs").join(format!("{}.bin", hex(&key))),
            &code,
        )
        .unwrap();
        let mut mesh = [0; 0xe0];
        mesh[0x56] = 7;
        mesh[0x58] = 32;
        mesh[0x5f] = 3;
        mesh[0x60] = 96;
        mesh[0x62] = 32;
        let task_key = [0x42; 32];
        let frag_key = [0x43; 32];
        let encode = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
        let records = [16,32].map(|lanes| {
            let mut task=[0u8;0xe0];
            task[0x56]=6;
            task[0x58]=lanes;
            serde_json::json!({"mesh":hex(&key),"mesh_glslc":encode(&mesh),"task":hex(&task_key),"task_glslc":encode(&task),"fragment":hex(&frag_key)})
        });
        relift_cache::write_if_changed(
            &d.join("meshes.json"),
            &serde_json::to_vec(&records).unwrap(),
        )
        .unwrap();
        let dir = Programs::dir(&d).unwrap();
        let pipes = mesh::Pipelines::read(&dir, &HostProfile::nvidia()).unwrap();
        for (lanes, signature) in [
            (
                16,
                "a27e94787c8f22c51c104a2fea8e80834c61664860518d4c14cb763218d4486f",
            ),
            (
                32,
                "61214d287e655bcd17c764bad02b0560b28e0450e130ddc4adb74cbb5a10fb29",
            ),
        ] {
            for raw in [task_key, key, frag_key] {
                let id = sha256(format!("{}{signature}", hex(&raw)).as_bytes());
                let member = pipes.member(&id).expect("pipeline-qualified stage");
                assert_eq!(member.shape.pipeline.task_lanes, lanes);
            }
        }
        let result = translate(&dir, Some(CAPS.as_bytes()), &d, 1, &|_, _| true).unwrap();
        assert_eq!(result.translated, 1, "{:?}", result.refused);
        let data = std::fs::read(d.join(INTERFACES)).unwrap();
        assert_eq!(u32::from_le_bytes(data[8..12].try_into().unwrap()), 2);
        let mut counts = Vec::new();
        for rec in data[12 + 2 * 40..].as_chunks::<16>().0 {
            if u32::from_le_bytes(rec[..4].try_into().unwrap()) == mesh::RECORD_MESH_RECORD {
                counts.push(u16::from_le_bytes(rec[12..14].try_into().unwrap()));
            }
        }
        counts.sort_unstable();
        assert_eq!(counts, [16, 32]);
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn invalid_sidecars_name_the_file_and_record() {
        let d = scratch("invalid-metadata");
        std::fs::create_dir_all(&d).unwrap();
        let key = hex(&[4; 32]);
        for (file, bad) in [
            (KERNELS, serde_json::json!([{"name":"x"}])),
            (
                KERNELS,
                serde_json::json!([{"name":"x","program":key,"shared":0,"externs":[[1,2]]}]),
            ),
            (MESHES, serde_json::json!([{"mesh":key,"mesh_glslc":"xyz"}])),
            (
                XFB,
                serde_json::json!([{"program":key,"raw":false,"buffers":[{"stride":65536,"stream":1,"attr":[-1],"first":[0],"ncomp":[1]}]}]),
            ),
        ] {
            let path = d.join(file);
            for value in [serde_json::json!({}), bad] {
                relift_cache::write_if_changed(&path, value.to_string().as_bytes()).unwrap();
                let p = Programs::dir(&d).unwrap();
                let err = Translator::new(&p, CAPS.as_bytes())
                    .err()
                    .expect("invalid record accepted")
                    .to_string();
                assert!(
                    err.contains(file) && (!value.is_array() || err.contains("[0]")),
                    "{err}"
                );
            }
            std::fs::remove_file(path).unwrap();
        }
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_late_write_failure_preserves_the_published_generation() {
        let d = scratch("publish");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        let code = words(&[exit(), bra_self()]);
        relift_cache::write_if_changed(
            &src.join("programs")
                .join(format!("{}.bin", hex(&sha256(&code)))),
            &code,
        )
        .unwrap();
        let dir = Programs::dir(&src).unwrap();
        translate(&dir, Some(CAPS.as_bytes()), &d, 1, &|_, _| true).unwrap();
        let snapshot = || {
            [TABLE, INTERFACES, FAILED, DEVICE_FILE, STAMP_FILE]
                .map(|name| std::fs::read(d.join(name)).unwrap())
        };
        let before = snapshot();
        let path = d.join(INTERFACES);
        let saved = d.join("saved");
        std::fs::rename(&path, &saved).unwrap();
        std::fs::create_dir(&path).unwrap();
        let result = translate(&dir, None, &d, 1, &|_, _| true);
        assert!(result.is_err());
        std::fs::remove_dir(&path).unwrap();
        std::fs::rename(saved, path).unwrap();
        assert!(snapshot() == before);
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn warm_priority_reorders_frames_not_the_lookup_index() {
        let d = scratch("priority");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        for n in 1..=3 {
            let mut ops = vec![exit(); n];
            ops.push(bra_self());
            let code = words(&ops);
            relift_cache::write_if_changed(
                &src.join("programs")
                    .join(format!("{}.bin", hex(&sha256(&code)))),
                &code,
            )
            .unwrap();
        }
        let keys = Programs::dir(&src).unwrap().keys().to_vec();
        relift_cache::write_if_changed(&src.join("priority.keys"), &keys[2]).unwrap();
        relift_cache::write_if_changed(
            &src.join("programs").join(format!("{}.ctl", hex(&keys[1]))),
            b"recorded",
        )
        .unwrap();
        let dir = Programs::dir(&src).unwrap();
        let pack = Programs::pack(dir.to_pack(3).unwrap()).unwrap();
        for p in [&dir, &pack] {
            let built = translate(p, Some(CAPS.as_bytes()), &d, 1, &|_, _| true).unwrap();
            assert_eq!(built.translated, 3);
            let data = std::fs::read(d.join(TABLE)).unwrap();
            assert_eq!(&data[data.len() - 12..], b"RLPREF01\x02\0\0\0");
            let offsets: Vec<_> = data[12..12 + 48 * 3]
                .as_chunks::<48>()
                .0
                .iter()
                .enumerate()
                .map(|(i, e)| {
                    assert_eq!(e[..32], keys[i]);
                    u64::from_le_bytes(e[32..40].try_into().unwrap())
                })
                .collect();
            assert!(
                offsets[1] < offsets[2] && offsets[2] < offsets[0],
                "{offsets:?}"
            );
        }
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn loose_inputs_stay_frozen_from_identity_through_publish() {
        let d = scratch("snapshot");
        let src = d.join("programs");
        std::fs::create_dir_all(&src).unwrap();
        let code = words(&[exit(), bra_self()]);
        let key = sha256(&code);
        let bin = src.join(format!("{}.bin", hex(&key)));
        let ctl = bin.with_extension("ctl");
        relift_cache::write_if_changed(&bin, &code).unwrap();
        let set = Programs::open(&d).unwrap();
        let id = set.identity().unwrap();
        let dir = d.join("generation");
        let progress = |_, _| {
            relift_cache::write_if_changed(&ctl, b"late control").unwrap();
            std::fs::remove_file(&bin).unwrap();
            true
        };
        let built = translate_generation(&set, CAPS.as_bytes(), &dir, 1, &progress).unwrap();
        assert_eq!(built.translated, 1);
        assert_eq!(std::fs::read(dir.join("table.pack")).unwrap(), id);
        assert_eq!(set.control(&key).unwrap(), None);
        assert_eq!(set.code(&key).unwrap().as_ref(), Some(&code));
        relift_cache::write_if_changed(&bin, &code).unwrap();
        assert_ne!(Programs::open(&d).unwrap().identity().unwrap(), id);
        std::fs::remove_file(ctl).unwrap();
        let retry = Programs::open(&d).unwrap();
        assert_eq!(retry.identity().unwrap(), id);
        translate_generation(&retry, CAPS.as_bytes(), &dir, 1, &|_, _| {
            panic!("cache hit retranslated")
        })
        .unwrap();
        std::fs::remove_dir_all(d).unwrap();
    }

    fn damaged_generation(tag: &str, file: &str, damage: impl FnOnce(&mut Vec<u8>)) {
        let d = scratch(tag);
        let src = d.join("programs");
        std::fs::create_dir_all(&src).unwrap();
        let code = words(&[exit(), bra_self()]);
        let key = hex(&sha256(&code));
        relift_cache::write_if_changed(&src.join(format!("{key}.bin")), &code).unwrap();
        let kernels = format!(r#"[{{"name":"k","program":"{key}","shared":1024}}]"#);
        relift_cache::write_if_changed(&d.join(KERNELS), kernels.as_bytes()).unwrap();
        let set = Programs::open(&d).unwrap();
        let dir = d.join(format!("{STAMP}-{:064x}", 1));
        let publish = || publish_generation(&set, CAPS.as_bytes(), &dir, 1, &|_, _| true);
        let lease = || lease_generation(&set, CAPS.as_bytes(), &dir).unwrap();
        let (built, reader) = publish().unwrap();
        assert_eq!(built.translated, 1);
        let path = dir.join(file);
        let original = std::fs::read(&path).unwrap();
        let mut changed = original.clone();
        damage(&mut changed);
        if changed.is_empty() {
            std::fs::remove_file(&path).unwrap();
        } else if changed.len() == original.len() && file == INTERFACES {
            let mut handle = relift_cache::lock_file(&path).unwrap();
            handle.write_all(&changed).unwrap();
            handle
                .set_modified(std::time::SystemTime::UNIX_EPOCH)
                .unwrap();
        } else {
            relift_cache::write_if_changed(&path, &changed).unwrap();
        }
        assert!(lease().is_none(), "leased damaged {file}");
        assert!(
            publish().is_err(),
            "reused or removed a leased, damaged generation"
        );
        assert_eq!(std::fs::read(&path).unwrap_or_default(), changed);
        drop(reader);
        assert!(lease().is_none());
        drop(publish().unwrap());
        if file == "table.manifest" {
            assert_eq!(
                std::fs::metadata(&path).unwrap().len(),
                original.len() as u64
            );
        } else {
            assert_eq!(std::fs::read(&path).unwrap(), original);
        }
        assert!(lease().is_some());
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn damaged_spirv_ends_after_index() {
        damaged_generation("short-spv", TABLE, |bytes| {
            let end = 12 + 48 * u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
            assert!(bytes.len() > end);
            bytes.truncate(end);
        });
    }

    #[test]
    fn damaged_interface_ends_after_index() {
        damaged_generation("short-iface", INTERFACES, |bytes| {
            let end = 12 + 40 * u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
            assert!(bytes.len() > end);
            bytes.truncate(end);
        });
    }

    #[test]
    fn index_rewritten_in_place_at_full_length() {
        damaged_generation("rewrite-index", INTERFACES, |bytes| bytes[12] ^= 1);
    }

    #[test]
    fn damaged_payload_same_length() {
        damaged_generation("flip-spv", TABLE, |bytes| bytes[60] ^= 1);
    }

    #[test]
    fn damaged_generation_missing_file() {
        damaged_generation("missing-count", ".translated", Vec::clear);
        damaged_generation("missing-spv", TABLE, Vec::clear);
        damaged_generation("missing-manifest", "table.manifest", Vec::clear);
    }

    #[test]
    fn retry_replaces_an_incomplete_or_wrongly_marked_generation() {
        let d = scratch("retry");
        let dir = d.join(format!("{STAMP}-{:064x}", 1));
        std::fs::create_dir(&dir).unwrap();
        relift_cache::write_if_changed(&dir.join(TABLE), b"partial").unwrap();
        let set = Programs::none();
        let publish = || translate_generation(&set, CAPS.as_bytes(), &dir, 1, &|_, _| true);
        let lock = relift_cache::lock_file(&dir.join(".lease")).unwrap();
        lock.lock().unwrap();
        assert!(publish().is_err());
        drop(lock);
        publish().unwrap();
        assert!(dir.join(INTERFACES).is_file());
        relift_cache::write_if_changed(&dir.join("table.pack"), &[0; 32]).unwrap();
        publish().unwrap();
        assert_eq!(
            std::fs::read(dir.join("table.pack")).unwrap(),
            set.identity().unwrap()
        );
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn retention_keeps_readers_and_other_devices_and_reaps_dead_stages() {
        let d = scratch("leases");
        let path = |i: u32| d.join(format!("{STAMP}-{i:064x}"));
        let set = Programs::none();
        let publish =
            |i| translate_generation(&set, CAPS.as_bytes(), &path(i), 1, &|_, _| true).unwrap();
        let stale = d.join(".building-4294967294-1");
        let active = d.join(".building-42-3");
        for dir in [&stale, &active] {
            std::fs::create_dir(dir).unwrap();
        }
        let stage = relift_cache::lock_file(&active.join(".lease")).unwrap();
        stage.lock().unwrap();
        let other = caps("", r#""shaderInt64":true"#, "");
        translate_generation(&set, &other, &path(99), 1, &|_, _| true).unwrap();
        publish(0);
        let reader = lease_generation(&set, CAPS.as_bytes(), &path(0))
            .unwrap()
            .unwrap();
        for i in 1..=6 {
            publish(i);
        }
        assert!(active.exists() && !stale.exists());
        assert!(path(0).join(TABLE).is_file() && path(99).join(TABLE).is_file());
        assert_eq!((1..=6).filter(|&i| path(i).exists()).count(), 3);
        drop(reader);
        drop(stage);
        publish(7);
        assert!(!path(0).exists() && !active.exists());
        assert!(path(7).join(TABLE).is_file());
        assert_eq!((1..=7).filter(|&i| path(i).exists()).count(), 3);
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn concurrent_writers_publish_one_complete_generation() {
        let d = scratch("generation");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        let code = words(&[exit(), bra_self()]);
        relift_cache::write_if_changed(
            &src.join("programs")
                .join(format!("{}.bin", hex(&sha256(&code)))),
            &code,
        )
        .unwrap();
        let bytes = Programs::dir(&src).unwrap().to_pack(3).unwrap();
        let pack = Programs::pack(bytes.clone()).unwrap();
        let dir = d.join("winner");
        let barrier = std::sync::Barrier::new(2);
        std::thread::scope(|scope| {
            for _ in 0..2 {
                scope.spawn(|| {
                    let progress = |_, _| {
                        let visible = dir.exists();
                        barrier.wait();
                        assert!(!visible, "an unfinished generation is visible");
                        true
                    };
                    translate_generation(&pack, CAPS.as_bytes(), &dir, 1, &progress).unwrap();
                });
            }
        });
        let reference = d.join("reference");
        translate(&pack, Some(CAPS.as_bytes()), &reference, 1, &|_, _| true).unwrap();
        for name in [TABLE, INTERFACES, STAMP_FILE, DEVICE_FILE, FAILED] {
            assert_eq!(
                std::fs::read(dir.join(name)).unwrap(),
                std::fs::read(reference.join(name)).unwrap()
            );
        }
        assert_eq!(
            std::fs::read(dir.join("table.pack")).unwrap(),
            sha256(&bytes)
        );
        let dirs: std::collections::BTreeSet<_> = std::fs::read_dir(&d)
            .unwrap()
            .map(|e| e.unwrap().path())
            .filter(|p| p.is_dir())
            .collect();
        assert_eq!(dirs, [src, dir, reference, d.join(".locks")].into());
        std::fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_pack_and_its_folder_give_the_same_tables_and_progress_can_stop() {
        let d = scratch("same");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        for code in [
            words(&[exit(), bra_self()]),
            words(&[exit(), exit(), bra_self()]),
            words(&[0x1ff, exit(), bra_self()]),
        ] {
            relift_cache::write_if_changed(
                &src.join("programs")
                    .join(format!("{}.bin", hex(&sha256(&code)))),
                &code,
            )
            .unwrap();
        }
        let dir = Programs::dir(&src).unwrap();
        let pack = Programs::pack(dir.to_pack(3).unwrap()).unwrap();
        let all = |_: usize, _: usize| true;
        let a = translate(&dir, Some(CAPS.as_bytes()), &d.join("a"), 2, &all).unwrap();
        let b = translate(&pack, Some(CAPS.as_bytes()), &d.join("b"), 1, &all).unwrap();
        assert_eq!((a.programs, a.translated), (3, 2));
        assert_eq!((b.programs, b.translated), (3, 2));
        for f in [TABLE, INTERFACES, STAMP_FILE, DEVICE_FILE, FAILED] {
            assert_eq!(
                std::fs::read(d.join("a").join(f)).unwrap(),
                std::fs::read(d.join("b").join(f)).unwrap(),
                "{f}"
            );
        }
        assert_eq!(
            std::fs::read(d.join("a").join(DEVICE_FILE)).unwrap(),
            CAPS.as_bytes()
        );
        let seen = std::sync::Mutex::new(Vec::new());
        let stop = |done: usize, all: usize| {
            seen.lock().unwrap().push((done, all));
            false
        };
        assert!(translate(&dir, Some(CAPS.as_bytes()), &d.join("c"), 1, &stop).is_err());
        assert_eq!(*seen.lock().unwrap(), [(3, 3)]);
        assert!(
            !d.join("c").join(TABLE).exists(),
            "a stopped run writes no table"
        );
        assert!(!d.join("c").join(SPOOL).exists(), "nor leaves its spool");
        std::fs::remove_dir_all(&d).unwrap();
    }

    /// A carved Maxwell fragment program (SPH, then one bundle of three `EXIT`s).
    fn maxwell_exit() -> Vec<u8> {
        let mut b = (2u32 | 3 << 5 | 5 << 10).to_le_bytes().to_vec();
        b.resize(0x50, 0);
        b.extend(0u64.to_le_bytes());
        for _ in 0..3 {
            b.extend(0xe300_0000_0007_000fu64.to_le_bytes());
        }
        b
    }

    #[test]
    fn a_maxwell_pack_keeps_the_control_that_enables_transform_feedback() {
        let d = scratch("maxwell-xfb");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        relift_cache::write_if_changed(&src.join(ARCH_FILE), Arch::Sm53.name().as_bytes()).unwrap();
        let mut code = maxwell_exit();
        code[..4].copy_from_slice(&(2u32 | 3 << 5 | 1 << 10).to_le_bytes());
        let key = sha256(&code);
        let file = src.join("programs").join(hex(&key));
        relift_cache::write_if_changed(&file.with_extension("bin"), &code).unwrap();
        // One buffer captures generic 0 xyz with a 12-byte stride.
        let mut ctl = vec![0u8; 0x800];
        ctl[..4].copy_from_slice(&0x9876_1234u32.to_le_bytes());
        ctl[0xdc] = 0x20;
        ctl[0x4dc] = 3;
        ctl[0x6dc] = 12;
        ctl[0x6e8] = 1;
        ctl[0x6ec] = 1;
        relift_cache::write_if_changed(&file.with_extension("ctl"), &ctl).unwrap();
        let dir = Programs::dir(&src).unwrap();
        let pack = Programs::pack(dir.to_pack(3).unwrap()).unwrap();
        let device = caps(
            "",
            r#""transformFeedback": true"#,
            r#""VK_EXT_transform_feedback": 1"#,
        );
        assert!(
            Translator::new(&dir, &device)
                .unwrap()
                .variants
                .contains_key(&key)
        );
        for (name, set) in [("dir", &dir), ("pack", &pack)] {
            let b = translate(set, Some(&device), &d.join(name), 1, &|_, _| true).unwrap();
            assert_eq!(b.translated, 1, "{name}: {:?}", b.refused);
        }
        for f in [TABLE, INTERFACES, STAMP_FILE, DEVICE_FILE, FAILED] {
            let read = |name: &str| std::fs::read(d.join(name).join(f)).unwrap();
            assert!(read("dir") == read("pack"), "different {f}");
        }
        assert_eq!(pack.control(&key).unwrap(), Some(ctl));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_maxwell_folder_translates_through_the_lowering_and_its_pack_keeps_the_arch() {
        let d = scratch("maxwell");
        let src = d.join("src");
        std::fs::create_dir_all(src.join("programs")).unwrap();
        let code = maxwell_exit();
        relift_cache::write_if_changed(
            &src.join("programs")
                .join(format!("{}.bin", hex(&sha256(&code)))),
            &code,
        )
        .unwrap();
        let all = |_: usize, _: usize| true;
        let plain = Programs::dir(&src).unwrap();
        assert_eq!(plain.arch(), Arch::Sm86);
        let none = translate(&plain, Some(CAPS.as_bytes()), &d.join("none"), 1, &all).unwrap();
        assert_eq!(none.translated, 0, "read as SM86 the bytes are no program");
        relift_cache::write_if_changed(&src.join(ARCH_FILE), Arch::Sm53.name().as_bytes()).unwrap();
        let dir = Programs::dir(&src).unwrap();
        assert_eq!(dir.arch(), Arch::Sm53);
        let pack = Programs::pack(dir.to_pack(3).unwrap()).unwrap();
        assert_eq!(pack.arch(), Arch::Sm53);
        let built = translate(&pack, Some(CAPS.as_bytes()), &d.join("a"), 1, &all).unwrap();
        assert_eq!((built.programs, built.translated), (1, 1));
        std::fs::remove_dir_all(&d).unwrap();
    }
}
