//! PEF relocation instructions: decoding the 16-bit relocation blocks of
//! one section into instructions, and running them as the Code Fragment
//! Manager does into a list of fixups (which word gets which address added).
//!
//! The run state is the spec's: `relocAddress` starts at the section's
//! start, `importIndex` at 0, `sectionC` at section 0 and `sectionD` at
//! section 1 when those are instantiated. A repeat runs the blocks before
//! it once more for each count, after the first pass; repeats do not nest.

use crate::error::{Error, Result};

/// One relocation instruction. Counts are the actual values; the encoded
/// "minus one" fields are already undone.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Op {
    /// `00`: skip `skip` words, then add `sectionD` to `count` words.
    BySectDWithSkip {
        /// Words skipped.
        skip: u32,
        /// Words relocated.
        count: u32,
    },
    /// `010 0000`: add `sectionC` to `run` words.
    BySectC {
        /// Words.
        run: u32,
    },
    /// `010 0001`: add `sectionD` to `run` words.
    BySectD {
        /// Words.
        run: u32,
    },
    /// `010 0010`: `run` 12-byte transition vectors: `sectionC`, `sectionD`, none.
    TVector12 {
        /// Vectors.
        run: u32,
    },
    /// `010 0011`: `run` 8-byte transition vectors: `sectionC`, `sectionD`.
    TVector8 {
        /// Vectors.
        run: u32,
    },
    /// `010 0100`: `run` 8-byte items: `sectionD`, none.
    VTable8 {
        /// Items.
        run: u32,
    },
    /// `010 0101`: add the next `run` imports, `importIndex` counting up.
    ImportRun {
        /// Words.
        run: u32,
    },
    /// `011 0000`: add import `index`; `importIndex` becomes `index + 1`.
    SmByImport {
        /// Import.
        index: u32,
    },
    /// `011 0001`: `sectionC` becomes section `index`.
    SmSetSectC {
        /// Section.
        index: u32,
    },
    /// `011 0010`: `sectionD` becomes section `index`.
    SmSetSectD {
        /// Section.
        index: u32,
    },
    /// `011 0011`: add section `index`.
    SmBySection {
        /// Section.
        index: u32,
    },
    /// `1000`: move `relocAddress` forward `bytes`.
    IncrPosition {
        /// Bytes.
        bytes: u32,
    },
    /// `1001`: run the preceding `blocks` relocation blocks `times` more times.
    SmRepeat {
        /// 16-bit blocks repeated.
        blocks: u32,
        /// Extra passes.
        times: u32,
    },
    /// `101000`: `relocAddress` becomes section offset `offset`.
    SetPosition {
        /// Byte offset in the section.
        offset: u32,
    },
    /// `101001`: as [`Op::SmByImport`] with a 26-bit index.
    LgByImport {
        /// Import.
        index: u32,
    },
    /// `101100`: as [`Op::SmRepeat`] with a 22-bit count, stored as is.
    LgRepeat {
        /// 16-bit blocks repeated.
        blocks: u32,
        /// Extra passes.
        times: u32,
    },
    /// `101101`, subopcode 0: as [`Op::SmBySection`] with a 22-bit index.
    LgBySection {
        /// Section.
        index: u32,
    },
    /// `101101`, subopcode 1: as [`Op::SmSetSectC`] with a 22-bit index.
    LgSetSectC {
        /// Section.
        index: u32,
    },
    /// `101101`, subopcode 2: as [`Op::SmSetSectD`] with a 22-bit index.
    LgSetSectD {
        /// Section.
        index: u32,
    },
}

impl Op {
    /// The spec's name.
    pub fn name(&self) -> &'static str {
        match self {
            Op::BySectDWithSkip { .. } => "RelocBySectDWithSkip",
            Op::BySectC { .. } => "RelocBySectC",
            Op::BySectD { .. } => "RelocBySectD",
            Op::TVector12 { .. } => "RelocTVector12",
            Op::TVector8 { .. } => "RelocTVector8",
            Op::VTable8 { .. } => "RelocVTable8",
            Op::ImportRun { .. } => "RelocImportRun",
            Op::SmByImport { .. } => "RelocSmByImport",
            Op::SmSetSectC { .. } => "RelocSmSetSectC",
            Op::SmSetSectD { .. } => "RelocSmSetSectD",
            Op::SmBySection { .. } => "RelocSmBySection",
            Op::IncrPosition { .. } => "RelocIncrPosition",
            Op::SmRepeat { .. } => "RelocSmRepeat",
            Op::SetPosition { .. } => "RelocSetPosition",
            Op::LgByImport { .. } => "RelocLgByImport",
            Op::LgRepeat { .. } => "RelocLgRepeat",
            Op::LgBySection { .. } => "RelocLgBySection",
            Op::LgSetSectC { .. } => "RelocLgSetSectC",
            Op::LgSetSectD { .. } => "RelocLgSetSectD",
        }
    }
}

/// A decoded instruction and where it is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Instr {
    /// The index of its first 16-bit block in the section's stream.
    pub block: u32,
    /// Its length in blocks (1 or 2).
    pub blocks: u32,
    /// The instruction.
    pub op: Op,
}

/// Decode a section's relocation stream (big-endian 16-bit blocks).
///
/// # Errors
///
/// The stream has an odd length, an opcode or subopcode is reserved or a
/// third-party one, or a two-block instruction is cut short.
pub fn decode(stream: &[u8]) -> Result<Vec<Instr>> {
    if !stream.len().is_multiple_of(2) {
        return Err(Error::Malformed(
            "relocation stream of an odd number of bytes".into(),
        ));
    }
    let words: Vec<u16> = stream
        .as_chunks::<2>()
        .0
        .iter()
        .map(|c| u16::from_be_bytes(*c))
        .collect();
    let mut out = Vec::new();
    let mut i = 0usize;
    while i < words.len() {
        let w = u32::from(words[i]);
        let second = || {
            words
                .get(i + 1)
                .map(|&x| u32::from(x))
                .ok_or(Error::Truncated("two-block relocation instruction"))
        };
        let bad = |what: &str| {
            Error::Unsupported(format!("relocation {what} {:#06x} at block {i}", words[i]))
        };
        let (op, blocks) = if w >> 14 == 0 {
            (
                Op::BySectDWithSkip {
                    skip: (w >> 6) & 0xFF,
                    count: w & 0x3F,
                },
                1,
            )
        } else if w >> 13 == 0b010 {
            let run = (w & 0x1FF) + 1;
            let op = match (w >> 9) & 0xF {
                0 => Op::BySectC { run },
                1 => Op::BySectD { run },
                2 => Op::TVector12 { run },
                3 => Op::TVector8 { run },
                4 => Op::VTable8 { run },
                5 => Op::ImportRun { run },
                _ => return Err(bad("subopcode")),
            };
            (op, 1)
        } else if w >> 13 == 0b011 {
            let index = w & 0x1FF;
            let op = match (w >> 9) & 0xF {
                0 => Op::SmByImport { index },
                1 => Op::SmSetSectC { index },
                2 => Op::SmSetSectD { index },
                3 => Op::SmBySection { index },
                _ => return Err(bad("subopcode")),
            };
            (op, 1)
        } else if w >> 12 == 0b1000 {
            (
                Op::IncrPosition {
                    bytes: (w & 0xFFF) + 1,
                },
                1,
            )
        } else if w >> 12 == 0b1001 {
            (
                Op::SmRepeat {
                    blocks: ((w >> 8) & 0xF) + 1,
                    times: (w & 0xFF) + 1,
                },
                1,
            )
        } else {
            match w >> 10 {
                0b101000 => (
                    Op::SetPosition {
                        offset: ((w & 0x3FF) << 16) | second()?,
                    },
                    2,
                ),
                0b101001 => (
                    Op::LgByImport {
                        index: ((w & 0x3FF) << 16) | second()?,
                    },
                    2,
                ),
                0b101100 => (
                    Op::LgRepeat {
                        blocks: ((w >> 6) & 0xF) + 1,
                        times: ((w & 0x3F) << 16) | second()?,
                    },
                    2,
                ),
                0b101101 => {
                    let index = ((w & 0x3F) << 16) | second()?;
                    let op = match (w >> 6) & 0xF {
                        0 => Op::LgBySection { index },
                        1 => Op::LgSetSectC { index },
                        2 => Op::LgSetSectD { index },
                        _ => return Err(bad("subopcode")),
                    };
                    (op, 2)
                }
                _ => return Err(bad("opcode")),
            }
        };
        out.push(Instr {
            block: i as u32,
            blocks,
            op,
        });
        i += blocks as usize;
    }
    Ok(out)
}

/// What a fixup adds to its word.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Target {
    /// The instance address of section `n`.
    Section(u32),
    /// The address of import `n`.
    Import(u32),
    /// Nothing: `sectionC` or `sectionD` named no instantiated section.
    Zero,
}

/// One relocated word: add `target`'s address to the big-endian word at
/// `offset` of the section.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fixup {
    /// Byte offset in the relocated section.
    pub offset: u32,
    /// What is added.
    pub target: Target,
}

/// The facts of the container a run needs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Context {
    /// The relocated section's `totalSize`; every fixup must lie inside it.
    pub section_size: u32,
    /// `sectionCount`.
    pub section_count: u32,
    /// `instSectionCount`: `sectionC` and `sectionD` start at sections 0
    /// and 1 only if they are below it.
    pub inst_section_count: u32,
    /// `totalImportedSymbolCount`.
    pub import_count: u32,
}

/// The most fixups one run may produce, so a hostile stream cannot loop
/// for long.
pub const MAX_FIXUPS: usize = 1 << 24;

struct State<'a> {
    cx: &'a Context,
    addr: u64,
    import: u32,
    c: Option<u32>,
    d: Option<u32>,
    out: Vec<Fixup>,
}

impl State<'_> {
    fn sect(t: Option<u32>) -> Target {
        t.map_or(Target::Zero, Target::Section)
    }

    fn word(&mut self, target: Target) -> Result<()> {
        if self.addr + 4 > u64::from(self.cx.section_size) {
            return Err(Error::Malformed(format!(
                "relocation at offset {:#x} is past the section's {} bytes",
                self.addr, self.cx.section_size
            )));
        }
        if self.out.len() >= MAX_FIXUPS {
            return Err(Error::Malformed("more than 2^24 fixups".into()));
        }
        self.out.push(Fixup {
            offset: self.addr as u32,
            target,
        });
        self.addr += 4;
        Ok(())
    }

    fn import(&mut self, index: u32) -> Result<()> {
        if index >= self.cx.import_count {
            return Err(Error::Malformed(format!(
                "relocation names import {index} of {}",
                self.cx.import_count
            )));
        }
        self.word(Target::Import(index))?;
        self.import = index + 1;
        Ok(())
    }

    fn section(&self, index: u32) -> Result<u32> {
        if index >= self.cx.section_count {
            return Err(Error::Malformed(format!(
                "relocation names section {index} of {}",
                self.cx.section_count
            )));
        }
        Ok(index)
    }

    fn step(&mut self, op: Op) -> Result<()> {
        match op {
            Op::BySectDWithSkip { skip, count } => {
                self.addr += u64::from(skip) * 4;
                for _ in 0..count {
                    self.word(Self::sect(self.d))?;
                }
            }
            Op::BySectC { run } => {
                for _ in 0..run {
                    self.word(Self::sect(self.c))?;
                }
            }
            Op::BySectD { run } => {
                for _ in 0..run {
                    self.word(Self::sect(self.d))?;
                }
            }
            Op::TVector12 { run } => {
                for _ in 0..run {
                    self.word(Self::sect(self.c))?;
                    self.word(Self::sect(self.d))?;
                    self.addr += 4;
                }
            }
            Op::TVector8 { run } => {
                for _ in 0..run {
                    self.word(Self::sect(self.c))?;
                    self.word(Self::sect(self.d))?;
                }
            }
            Op::VTable8 { run } => {
                for _ in 0..run {
                    self.word(Self::sect(self.d))?;
                    self.addr += 4;
                }
            }
            Op::ImportRun { run } => {
                for _ in 0..run {
                    self.import(self.import)?;
                }
            }
            Op::SmByImport { index } | Op::LgByImport { index } => self.import(index)?,
            Op::SmSetSectC { index } | Op::LgSetSectC { index } => {
                self.c = Some(self.section(index)?);
            }
            Op::SmSetSectD { index } | Op::LgSetSectD { index } => {
                self.d = Some(self.section(index)?);
            }
            Op::SmBySection { index } | Op::LgBySection { index } => {
                let s = self.section(index)?;
                self.word(Target::Section(s))?;
            }
            Op::IncrPosition { bytes } => self.addr += u64::from(bytes),
            Op::SetPosition { offset } => self.addr = u64::from(offset),
            Op::SmRepeat { .. } | Op::LgRepeat { .. } => {
                return Err(Error::Malformed("a repeat inside a repeat".into()));
            }
        }
        Ok(())
    }
}

/// Run decoded instructions for one section and return its fixups in the
/// order the Code Fragment Manager applies them.
///
/// # Errors
///
/// A fixup falls outside the section, an import or section index is out of
/// range, a repeat does not start at an instruction boundary or contains
/// another repeat, or the run makes more than [`MAX_FIXUPS`] fixups.
pub fn run(instrs: &[Instr], cx: &Context) -> Result<Vec<Fixup>> {
    let mut s = State {
        cx,
        addr: 0,
        import: 0,
        c: (cx.inst_section_count > 0).then_some(0),
        d: (cx.inst_section_count > 1).then_some(1),
        out: Vec::new(),
    };
    for (k, ins) in instrs.iter().enumerate() {
        match ins.op {
            Op::SmRepeat { blocks, times } | Op::LgRepeat { blocks, times } => {
                let start = ins.block.checked_sub(blocks).ok_or_else(|| {
                    Error::Malformed(format!(
                        "repeat at block {} reaches before the stream",
                        ins.block
                    ))
                })?;
                let j = instrs[..k]
                    .iter()
                    .position(|p| p.block == start)
                    .ok_or_else(|| {
                        Error::Malformed(format!(
                            "repeat at block {} does not start on an instruction",
                            ins.block
                        ))
                    })?;
                for _ in 0..times {
                    let (fixups, addr) = (s.out.len(), s.addr);
                    for p in &instrs[j..k] {
                        s.step(p.op)?;
                    }
                    if s.addr > u64::from(cx.section_size) {
                        return Err(Error::Malformed(format!(
                            "repeat at block {} moves past the section's {} bytes",
                            ins.block, cx.section_size
                        )));
                    }
                    if s.out.len() == fixups && s.addr == addr {
                        break;
                    }
                }
            }
            op => s.step(op)?,
        }
    }
    Ok(s.out)
}

/// Add each fixup's address to its big-endian word of `data`.
///
/// # Errors
///
/// A fixup lies outside `data`.
pub fn apply(
    data: &mut [u8],
    fixups: &[Fixup],
    section_address: impl Fn(u32) -> u32,
    import_address: impl Fn(u32) -> u32,
) -> Result<()> {
    for f in fixups {
        let at = f.offset as usize;
        let w = data
            .get_mut(at..at + 4)
            .ok_or(Error::Truncated("relocated word"))?;
        let add = match f.target {
            Target::Section(n) => section_address(n),
            Target::Import(n) => import_address(n),
            Target::Zero => 0,
        };
        let v = u32::from_be_bytes([w[0], w[1], w[2], w[3]]).wrapping_add(add);
        w.copy_from_slice(&v.to_be_bytes());
    }
    Ok(())
}
