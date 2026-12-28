//! DSP1 component discovery before the title runs. File boundaries matter:
//! neither a pair of RomFS files nor adjoining executable segments constitute
//! a component. Runtime selection uses the digest of the complete upload.

use crate::program::{romfs_level3, sha256_hex};
use relift_3ds_formats::{Ncch, RomFs, X3dsx, dsp::discover, romfs::Kind, x3dsx::Segment};
use relift_cpu_teak_frontend::{Image, Teak, prepare};
use relift_emit::{Options, Output, emit_blocks};
use std::collections::BTreeMap;

/// Build-time description of one upload, without its contents.
pub struct Upload {
    /// Exact byte length expected by LoadComponent.
    pub size: usize,
    /// The generated table's symbol, unique within a title.
    pub symbol: String,
    /// The lifted entries and their source guards.
    pub program: Image,
}

impl Upload {
    /// Emit only the shards for the DSP dispatcher, not a host CPU unit.
    #[must_use]
    pub fn emit(&self) -> Output {
        let mut out = emit_blocks(&Teak, &self.program.blocks, &Options::default());
        out.files.retain(|f| f.name != "unit.c");
        out
    }
}

fn collect(input: &[u8], images: &mut BTreeMap<String, Upload>) -> Result<(), String> {
    for c in discover(input) {
        let hash = sha256_hex(c.bytes());
        if images.contains_key(&hash) {
            continue;
        }
        let mut words = BTreeMap::new();
        for seg in c.segments().iter().filter(|s| s.address() < 0x1ff4_0000) {
            let base = (seg.address() - 0x1ff0_0000) / 2;
            for (pc, bytes) in (base..).zip(seg.bytes().as_chunks::<2>().0) {
                words.insert(pc, u16::from_le_bytes(*bytes));
            }
        }
        let symbol = format!("ctr_dsp_{hash}");
        let program = prepare(&symbol, &words, &c.roots(&[6, 14, 22]))
            .map_err(|why| format!("DSP1 {hash}: {why}"))?;
        images.insert(
            hash,
            Upload {
                size: c.bytes().len(),
                symbol,
                program,
            },
        );
    }
    Ok(())
}

/// Discover distinct uploads in a 3DSX or decrypted CXI.
///
/// # Errors
/// The executable or its filesystem is malformed, or no entry in a detected
/// component can be lifted.
pub fn components(file: &[u8]) -> Result<BTreeMap<String, Upload>, String> {
    let mut images = BTreeMap::new();
    let reason = |e: relift_3ds_formats::Error| e.to_string();
    if file.starts_with(b"3DSX") {
        let x = X3dsx::parse(file).map_err(reason)?;
        for s in [Segment::Code, Segment::Rodata, Segment::Data] {
            collect(x.segment_bytes(s), &mut images)?;
        }
    } else {
        let n = Ncch::parse(file).map_err(reason)?;
        collect(&n.code().map_err(reason)?, &mut images)?;
        if let Some(fs) = n.exefs().map_err(reason)? {
            for item in fs.entries().iter().filter(|e| e.name != ".code") {
                if let Some(bytes) = fs.file(&item.name) {
                    collect(bytes, &mut images)?;
                }
            }
        }
    }
    if let Some(level) = romfs_level3(file).map_err(reason)? {
        let fs = RomFs::parse_level3(level).map_err(reason)?;
        for item in fs.walk().map_err(reason)? {
            if let Kind::File { offset, size } = item.kind {
                collect(fs.read(offset, size).map_err(reason)?, &mut images)?;
            }
        }
    }
    Ok(images)
}
