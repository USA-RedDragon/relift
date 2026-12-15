//! The overlay a run picks its prompts from: `prompts/overlay.bin` beside
//! the program, read by the runtime (`runtime/core/prompts.c`).
//!
//! For each file the game reads, the overlay names the file's path in the
//! game's file system, the file relift made for it (beside `overlay.bin`),
//! and its slots: the places that show a control's button. Each slot lists
//! variants, each a family and the host inputs the controls are bound to,
//! with the byte runs that make the file show that drawing. At start the
//! runtime asks which family and inputs are in use, writes the runs of the
//! matching variant over the made file, and serves the result in the game's
//! file system in place of the game's file. A variant with no inputs is the
//! family's own when no variant matches the inputs exactly; with none for
//! the family either, the made file's bytes stay (the game's own button).
//!
//! A slot of a font also names codes of its own, for a change while the game
//! runs: the game keeps each code's glyph once drawn, so a text shows a new
//! drawing only under a code it has not drawn yet. `code` is the game's code
//! the slot rewrites, `own` a code that always shows the game's own glyph,
//! and each variant's `code` one that always shows that variant's drawing
//! (0 for none). A mod rewrites a text's codes to the ones of the variants
//! in use (`relift_prompts_code`).
//!
//! A file the game keeps loaded in its memory (a texture archive the GPU
//! reads) can change while the game runs as well: its variants also give
//! `live` runs, at offsets of the file's content as the game loads it, and
//! the slot a variant of family [`OWN`] with the game's own bytes there. The
//! file's `samples` (content bytes no variant writes) and `anchors` (content
//! offsets a loaded copy may start at) let the runtime find the copy in the
//! memory the game hands its GPU; it then puts the game's own bytes back and
//! writes the live runs of the variants in use. A file the game keeps in
//! its own memory instead (`seek`: a layout archive) is looked for through
//! the game's memory when a change needs it, known by its first bytes (its
//! one sample), and a live run is written only where the copy still holds
//! the bytes shown there last, never over a value the game made of it.
//!
//! A served file holding several decoded assets (members of a packed archive) has one entry per asset, all
//! with the same `path`. Exactly one of them, the one with `base` set, names the made file the runtime serves
//! (`made`, `size`); the others repeat its `made` and `size` and have `base` clear. Every entry's variants' `runs`
//! are offsets of the served file (archive offsets) and all apply to the one made file. An entry's `live` runs,
//! `anchors` and `samples` are offsets of that asset's own decoded content as the game loads it, whatever the
//! asset's place in the served file, so one asset's loaded copy is known and switched by its own entry alone.
//! A file with one asset has one entry with `base` set.
//!
//! A slot marked `add` holds 32-bit float deltas in its runs: the file's
//! float there plus the deltas of every add slot's variant in use (spacing
//! that grows with each wide button before it).
//!
//! A variant's input of kind [`ANY`] stands for any input (or none) of its
//! control; a slot takes the variant whose inputs match with the fewest of
//! them.
//!
//! The file, all integers little-endian, strings a u16 length then bytes:
//!
//! ```text
//! "RLPROMPT" u32 version (5) u32 files
//! file:    str path, str made, u64 size, u8 seek, u8 base, u32 anchors, u32 per anchor, u32 samples, run per sample, u32 slots
//! slot:    str port, u8 controls, (str control, i8 half) per control, u32 code, u32 own, u8 add, u32 variants
//! variant: u8 family (0xff any, 0xfe the game's own), u8 inputs, (u8 kind, i8 half, u16 value) per input, u32 code,
//!          u32 runs, run per run, u32 live, run per live run
//! run:     u32 offset, u32 length, the bytes
//! ```

/// The overlay's magic.
pub const MAGIC: &[u8; 8] = b"RLPROMPT";
/// The overlay format version.
pub const VERSION: u32 = 5;
/// The input kind of a variant standing for any input of its control.
pub const ANY: u8 = 0xff;
/// The family of a slot's variant holding the game's own bytes at the live runs.
pub const OWN: u8 = 0xfe;
/// The file name of the overlay in the program's `prompts/` folder.
pub const FILE: &str = "overlay.bin";

/// A run of bytes to write at an offset of a file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Run {
    /// The offset in the file.
    pub offset: u32,
    /// The bytes.
    pub bytes: Vec<u8>,
}

/// One way a slot can be drawn.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Variant {
    /// The family (`enum rl_input_family`), 0xff for any.
    pub family: u8,
    /// The host inputs (kind, half, value) of the slot's controls, in order; empty for the family's own.
    pub inputs: Vec<(u8, i8, u16)>,
    /// A code that always shows this drawing, 0 for none.
    pub code: u32,
    /// What to write.
    pub runs: Vec<Run>,
    /// What to write in a loaded copy of the file (offsets of its content).
    pub live: Vec<Run>,
}

/// A place in a file that shows controls' buttons.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Slot {
    /// The port of the controls.
    pub port: String,
    /// The controls and their halves.
    pub controls: Vec<(String, i8)>,
    /// The game's code this slot rewrites, 0 for none.
    pub code: u32,
    /// A code that always shows the game's own glyph of `code`, 0 for none.
    pub own: u32,
    /// The runs are float deltas added to the file's floats.
    pub add: bool,
    /// The ways to draw it.
    pub variants: Vec<Variant>,
}

/// A file of the game served with prompts.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct File {
    /// Its path in the game's file system.
    pub path: String,
    /// The made file's name beside the overlay.
    pub made: String,
    /// The made file's size.
    pub size: u64,
    /// A loaded copy is looked for in the game's memory (not handed to its GPU).
    pub seek: bool,
    /// This entry supplies the made file the runtime serves; other entries of the same path repeat its `made` and `size`.
    pub base: bool,
    /// Content offsets a loaded copy of it may start at (none: never changed while loaded).
    pub anchors: Vec<u32>,
    /// Content bytes no variant writes, to know a loaded copy by.
    pub samples: Vec<Run>,
    /// Its slots.
    pub slots: Vec<Slot>,
}

fn put_str(out: &mut Vec<u8>, s: &str) {
    out.extend_from_slice(&(s.len() as u16).to_le_bytes());
    out.extend_from_slice(s.as_bytes());
}

fn put_runs(out: &mut Vec<u8>, runs: &[Run]) {
    out.extend_from_slice(&(runs.len() as u32).to_le_bytes());
    for r in runs {
        out.extend_from_slice(&r.offset.to_le_bytes());
        out.extend_from_slice(&(r.bytes.len() as u32).to_le_bytes());
        out.extend_from_slice(&r.bytes);
    }
}

/// The overlay's bytes.
pub fn write(files: &[File]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(MAGIC);
    out.extend_from_slice(&VERSION.to_le_bytes());
    out.extend_from_slice(&(files.len() as u32).to_le_bytes());
    for f in files {
        put_str(&mut out, &f.path);
        put_str(&mut out, &f.made);
        out.extend_from_slice(&f.size.to_le_bytes());
        out.push(u8::from(f.seek));
        out.push(u8::from(f.base));
        out.extend_from_slice(&(f.anchors.len() as u32).to_le_bytes());
        for a in &f.anchors {
            out.extend_from_slice(&a.to_le_bytes());
        }
        put_runs(&mut out, &f.samples);
        out.extend_from_slice(&(f.slots.len() as u32).to_le_bytes());
        for s in &f.slots {
            put_str(&mut out, &s.port);
            out.push(s.controls.len() as u8);
            for (c, h) in &s.controls {
                put_str(&mut out, c);
                out.push(*h as u8);
            }
            out.extend_from_slice(&s.code.to_le_bytes());
            out.extend_from_slice(&s.own.to_le_bytes());
            out.push(u8::from(s.add));
            out.extend_from_slice(&(s.variants.len() as u32).to_le_bytes());
            for v in &s.variants {
                out.push(v.family);
                out.push(v.inputs.len() as u8);
                for &(k, h, val) in &v.inputs {
                    out.push(k);
                    out.push(h as u8);
                    out.extend_from_slice(&val.to_le_bytes());
                }
                out.extend_from_slice(&v.code.to_le_bytes());
                put_runs(&mut out, &v.runs);
                put_runs(&mut out, &v.live);
            }
        }
    }
    out
}

struct Reader<'a> {
    b: &'a [u8],
    at: usize,
}

impl Reader<'_> {
    fn take(&mut self, n: usize) -> Option<&[u8]> {
        let s = self.b.get(self.at..self.at.checked_add(n)?)?;
        self.at += n;
        Some(s)
    }
    fn u8(&mut self) -> Option<u8> {
        self.take(1).map(|b| b[0])
    }
    fn u16(&mut self) -> Option<u16> {
        self.take(2).map(|b| u16::from_le_bytes([b[0], b[1]]))
    }
    fn u32(&mut self) -> Option<u32> {
        self.take(4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
    fn u64(&mut self) -> Option<u64> {
        Some(u64::from(self.u32()?) | u64::from(self.u32()?) << 32)
    }
    fn runs(&mut self) -> Option<Vec<Run>> {
        let mut runs = Vec::new();
        for _ in 0..self.u32()? {
            let offset = self.u32()?;
            let len = self.u32()? as usize;
            runs.push(Run {
                offset,
                bytes: self.take(len)?.to_vec(),
            });
        }
        Some(runs)
    }
    fn str(&mut self) -> Option<String> {
        let n = usize::from(self.u16()?);
        String::from_utf8(self.take(n)?.to_vec()).ok()
    }
}

/// Reads an overlay; None when it is not one of this version.
pub fn read(b: &[u8]) -> Option<Vec<File>> {
    let mut r = Reader { b, at: 0 };
    if r.take(8)? != MAGIC || r.u32()? != VERSION {
        return None;
    }
    let n = r.u32()?;
    let mut files = Vec::new();
    for _ in 0..n {
        let (path, made, size, seek, base) =
            (r.str()?, r.str()?, r.u64()?, r.u8()? != 0, r.u8()? != 0);
        let mut anchors = Vec::new();
        for _ in 0..r.u32()? {
            anchors.push(r.u32()?);
        }
        let samples = r.runs()?;
        let mut slots = Vec::new();
        for _ in 0..r.u32()? {
            let port = r.str()?;
            let mut controls = Vec::new();
            for _ in 0..r.u8()? {
                controls.push((r.str()?, r.u8()? as i8));
            }
            let (code, own, add) = (r.u32()?, r.u32()?, r.u8()? != 0);
            let mut variants = Vec::new();
            for _ in 0..r.u32()? {
                let family = r.u8()?;
                let mut inputs = Vec::new();
                for _ in 0..r.u8()? {
                    inputs.push((r.u8()?, r.u8()? as i8, r.u16()?));
                }
                let code = r.u32()?;
                let runs = r.runs()?;
                let live = r.runs()?;
                variants.push(Variant {
                    family,
                    inputs,
                    code,
                    runs,
                    live,
                });
            }
            slots.push(Slot {
                port,
                controls,
                code,
                own,
                add,
                variants,
            });
        }
        files.push(File {
            path,
            made,
            size,
            seek,
            base,
            anchors,
            samples,
            slots,
        });
    }
    (r.at == b.len()).then_some(files)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_overlay_reads_back_as_written() {
        let files = vec![File {
            path: "Font/Icons.otf".into(),
            made: "0.bin".into(),
            size: 1234,
            seek: true,
            base: true,
            anchors: vec![0, 0x40],
            samples: vec![Run {
                offset: 0x80,
                bytes: vec![9; 4],
            }],
            slots: vec![Slot {
                port: "p1".into(),
                controls: vec![("a".into(), 0), ("lstick_x".into(), -1)],
                code: 0xE040,
                own: 0xE100,
                add: false,
                variants: vec![Variant {
                    family: 1,
                    inputs: vec![(1, 0, 1), (2, -1, 0)],
                    code: 0xE101,
                    runs: vec![Run {
                        offset: 77,
                        bytes: vec![1, 2],
                    }],
                    live: vec![Run {
                        offset: 70,
                        bytes: vec![3],
                    }],
                }],
            }],
        }];
        assert_eq!(read(&write(&files)), Some(files));
    }

    #[test]
    fn members_of_one_served_file_read_back_each_with_its_own_identity() {
        let member = |base: bool, at: u8, live: u8| File {
            path: "arc.pak".into(),
            made: "0.bin".into(),
            size: 512,
            seek: false,
            base,
            anchors: vec![u32::from(at)],
            samples: vec![Run {
                offset: 200 + u32::from(at),
                bytes: vec![at; 64],
            }],
            slots: vec![Slot {
                port: "p1".into(),
                controls: Vec::new(),
                code: 0,
                own: 0,
                add: false,
                variants: vec![Variant {
                    family: 1,
                    inputs: Vec::new(),
                    code: 0,
                    runs: vec![Run {
                        offset: 300 + u32::from(at),
                        bytes: vec![live; 4],
                    }],
                    live: vec![Run {
                        offset: 128,
                        bytes: vec![live; 4],
                    }],
                }],
            }],
        };
        let files = vec![member(true, 1, 5), member(false, 2, 6), member(false, 3, 7)];
        let back = read(&write(&files)).unwrap();
        assert_eq!(back, files);
        assert_eq!(back.iter().filter(|f| f.base).count(), 1);
        assert!(
            back.iter()
                .all(|f| f.path == "arc.pak" && f.made == "0.bin")
        );
    }
}
