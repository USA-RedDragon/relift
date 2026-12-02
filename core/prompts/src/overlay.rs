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
//! The file, all integers little-endian, strings a u16 length then bytes:
//!
//! ```text
//! "RLPROMPT" u32 version (1) u32 files
//! file:    str path, str made, u64 size, u32 slots
//! slot:    str port, u8 controls, (str control, i8 half) per control, u32 variants
//! variant: u8 family (0xff any), u8 inputs, (u8 kind, i8 half, u16 value) per input, u32 runs
//! run:     u32 offset, u32 length, the bytes
//! ```

/// The overlay's magic.
pub const MAGIC: &[u8; 8] = b"RLPROMPT";
/// The overlay format version.
pub const VERSION: u32 = 1;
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
    /// What to write.
    pub runs: Vec<Run>,
}

/// A place in a file that shows controls' buttons.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Slot {
    /// The port of the controls.
    pub port: String,
    /// The controls and their halves.
    pub controls: Vec<(String, i8)>,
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
    /// Its slots.
    pub slots: Vec<Slot>,
}

fn put_str(out: &mut Vec<u8>, s: &str) {
    out.extend_from_slice(&(s.len() as u16).to_le_bytes());
    out.extend_from_slice(s.as_bytes());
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
        out.extend_from_slice(&(f.slots.len() as u32).to_le_bytes());
        for s in &f.slots {
            put_str(&mut out, &s.port);
            out.push(s.controls.len() as u8);
            for (c, h) in &s.controls {
                put_str(&mut out, c);
                out.push(*h as u8);
            }
            out.extend_from_slice(&(s.variants.len() as u32).to_le_bytes());
            for v in &s.variants {
                out.push(v.family);
                out.push(v.inputs.len() as u8);
                for &(k, h, val) in &v.inputs {
                    out.push(k);
                    out.push(h as u8);
                    out.extend_from_slice(&val.to_le_bytes());
                }
                out.extend_from_slice(&(v.runs.len() as u32).to_le_bytes());
                for r in &v.runs {
                    out.extend_from_slice(&r.offset.to_le_bytes());
                    out.extend_from_slice(&(r.bytes.len() as u32).to_le_bytes());
                    out.extend_from_slice(&r.bytes);
                }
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
        let (path, made, size) = (r.str()?, r.str()?, r.u64()?);
        let mut slots = Vec::new();
        for _ in 0..r.u32()? {
            let port = r.str()?;
            let mut controls = Vec::new();
            for _ in 0..r.u8()? {
                controls.push((r.str()?, r.u8()? as i8));
            }
            let mut variants = Vec::new();
            for _ in 0..r.u32()? {
                let family = r.u8()?;
                let mut inputs = Vec::new();
                for _ in 0..r.u8()? {
                    inputs.push((r.u8()?, r.u8()? as i8, r.u16()?));
                }
                let mut runs = Vec::new();
                for _ in 0..r.u32()? {
                    let offset = r.u32()?;
                    let len = r.u32()? as usize;
                    runs.push(Run {
                        offset,
                        bytes: r.take(len)?.to_vec(),
                    });
                }
                variants.push(Variant {
                    family,
                    inputs,
                    runs,
                });
            }
            slots.push(Slot {
                port,
                controls,
                variants,
            });
        }
        files.push(File {
            path,
            made,
            size,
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
            slots: vec![Slot {
                port: "p1".into(),
                controls: vec![("a".into(), 0), ("lstick_x".into(), -1)],
                variants: vec![Variant {
                    family: 1,
                    inputs: vec![(1, 0, 1), (2, -1, 0)],
                    runs: vec![Run {
                        offset: 77,
                        bytes: vec![1, 2],
                    }],
                }],
            }],
        }];
        assert_eq!(read(&write(&files)), Some(files));
    }
}
