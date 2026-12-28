//! DSP1 component discovery before the title runs. File boundaries matter:
//! neither a pair of RomFS files nor adjoining executable segments constitute
//! a component. Runtime selection uses the digest of the complete upload.

mod contract;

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
    pub program: Option<Image>,
    /// First reason for preserving the mixer or refusing the upload.
    pub reason: Option<&'static str>,
}

impl Upload {
    /// Emit only the shards for the DSP dispatcher, not a host CPU unit.
    #[must_use]
    pub fn emit(&self) -> Output {
        let Some(program) = &self.program else {
            return Output::default();
        };
        let options = Options {
            unit_name: self.symbol.clone(),
            unit_symbol: format!("{}_unit", self.symbol),
            ..Options::default()
        };
        let mut out = emit_blocks(&Teak, &program.blocks, &options);
        out.files.retain(|f| f.name != "unit.c");
        out
    }
}

fn collect(
    input: &[u8],
    lift: &impl Fn(&[u8]) -> bool,
    images: &mut BTreeMap<String, Upload>,
) -> Result<(), String> {
    for c in discover(input) {
        let hash = sha256_hex(c.bytes());
        if images.contains_key(&hash) {
            continue;
        }
        let symbol = format!("ctr_dsp_image_{}", images.len());
        let handshake = c.bytes()[0x10f] != 0;
        if handshake
            && !lift(c.bytes())
            && let Err(reason) = contract::verify(&c)
        {
            images.insert(
                hash,
                Upload {
                    size: c.bytes().len(),
                    symbol,
                    program: None,
                    reason: Some(reason),
                },
            );
            continue;
        }
        let mut words = BTreeMap::new();
        for seg in c.segments().iter().filter(|s| s.address() < 0x1ff4_0000) {
            let base = (seg.address() - 0x1ff0_0000) / 2;
            for (pc, bytes) in (base..).zip(seg.bytes().as_chunks::<2>().0) {
                words.insert(pc, u16::from_le_bytes(*bytes));
            }
        }
        let program = prepare(&symbol, &words, &c.roots(&[6, 14, 22]))
            .map_err(|why| format!("DSP1 {symbol}: {why}"))?;
        images.insert(
            hash,
            Upload {
                size: c.bytes().len(),
                symbol,
                program: Some(program),
                reason: None,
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
    components_with_handshake(file, |_| false)
}

/// Select exact handshake uploads to lift at build time. A failed lift never
/// switches an image back to the mixer.
///
/// # Errors
/// Returns the same discovery and lift errors as [`components`].
pub fn components_with_handshake(
    file: &[u8],
    lift: impl Fn(&[u8]) -> bool,
) -> Result<BTreeMap<String, Upload>, String> {
    let mut images = BTreeMap::new();
    visit_files(file, |bytes| collect(bytes, &lift, &mut images))?;
    Ok(images)
}

/// Count distinct upload identities at import without retaining code or data.
/// The build independently scans the verified cartridge, including projects
/// imported before DSP discovery was introduced.
///
/// # Errors
/// The executable or its filesystem is malformed.
pub fn upload_count(file: &[u8]) -> Result<usize, String> {
    let mut hashes = std::collections::BTreeSet::new();
    visit_files(file, |bytes| {
        hashes.extend(discover(bytes).map(|c| sha256_hex(c.bytes())));
        Ok(())
    })?;
    Ok(hashes.len())
}

fn visit_files(
    file: &[u8],
    mut visit: impl FnMut(&[u8]) -> Result<(), String>,
) -> Result<(), String> {
    let reason = |e: relift_3ds_formats::Error| e.to_string();
    if file.starts_with(b"3DSX") {
        let x = X3dsx::parse(file).map_err(reason)?;
        for s in [Segment::Code, Segment::Rodata, Segment::Data] {
            visit(x.segment_bytes(s))?;
        }
    } else {
        let n = Ncch::parse(file).map_err(reason)?;
        visit(&n.code().map_err(reason)?)?;
        if let Some(fs) = n.exefs().map_err(reason)? {
            for item in fs.entries().iter().filter(|e| e.name != ".code") {
                if let Some(bytes) = fs.file(&item.name) {
                    visit(bytes)?;
                }
            }
        }
    }
    if let Some(level) = romfs_level3(file).map_err(reason)? {
        let fs = RomFs::parse_level3(level).map_err(reason)?;
        for item in fs.walk().map_err(reason)? {
            if let Kind::File { offset, size } = item.kind {
                visit(fs.read(offset, size).map_err(reason)?)?;
            }
        }
    }
    Ok(())
}
/// Exact import identities and the corresponding linked programs. A null image
/// carries the first reason to use the mixer or stop at load.
#[must_use]
pub fn registry(images: &BTreeMap<String, Upload>) -> String {
    use std::fmt::Write;
    let mut c = String::from("#include \"ctrmain.h\"\n#include <relift/teak/dispatch.h>\n");
    for image in images.values().filter(|i| i.program.is_some()) {
        writeln!(c, "extern const rl_teak_image {};", image.symbol).unwrap();
    }
    c.push_str("const rl_3ds_dsp rl_3ds_uploads[] = {\n");
    for (hash, image) in images {
        let target = if image.program.is_some() {
            format!("&{}", image.symbol)
        } else {
            "NULL".into()
        };
        let reason = image
            .reason
            .map_or_else(|| "NULL".into(), |why| format!("\"{why}\""));
        writeln!(
            c,
            "    {{\"{hash}\", {}, {target}, {reason}, &(uint8_t){{0}}}},",
            image.size
        )
        .unwrap();
    }
    c.push_str("    {NULL, 0, NULL, NULL, NULL}\n};\n");
    c
}
