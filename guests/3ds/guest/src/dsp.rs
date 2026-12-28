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
    pub reason: Option<String>,
    invalid: bool,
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

/// Every image needs a closed set of instruction starts. Use lifted block
/// lengths, not an alternate decode of an operand. Unknown control, banking
/// or interrupt effects cannot prove an omitted entry unreachable.
fn check_entries(
    words: &BTreeMap<u32, u16>,
    image: &Image,
    proof: Option<Result<(), &'static str>>,
) -> Result<(), String> {
    let verified = matches!(proof, Some(Ok(())));
    let lengths: BTreeMap<_, _> = image
        .blocks
        .iter()
        .map(|(_, block, _)| (block.pc, block.len))
        .collect();
    let mut seen = std::collections::BTreeSet::new();
    let mut todo = vec![0u32];
    while let Some(pc) = todo.pop() {
        if !seen.insert(pc) {
            continue;
        }
        if let Some(reason) = image.stops.get(&pc) {
            return Err(format!("{reason} at DSP word {pc:#x}"));
        }
        let Some(&len) = lengths.get(&u64::from(pc)) else {
            return Err(format!("teak.image.missing at DSP word {pc:#x}"));
        };
        let word = words[&pc];
        let next = pc + len;
        match word {
            0x4180..=0x41ff | 0x5000..=0x57ff | 0x1000..=0x17ff => {
                let target = if (0x4180..=0x41ff).contains(&word) {
                    (u32::from(word & 0x30) << 12) | u32::from(words[&(pc + 1)])
                } else {
                    let offset = i32::from((word >> 4) & 127);
                    next.wrapping_add_signed(if offset < 64 { offset } else { offset - 128 })
                        & 0x3ffff
                };
                if word & 15 != 0 || matches!(word, 0x41c0..=0x41ff | 0x1000..=0x17ff) {
                    todo.push(next);
                }
                todo.push(target);
                continue;
            }
            0x4580 | 0x45c0 if verified => continue,
            0x5e1f if verified => (),
            0x0037 if verified => {
                for line in 0..3 {
                    if words[&(pc + 1)] & (0x100 << line) != 0 {
                        todo.push(6 + 8 * line);
                    }
                }
            }
            0x0037 if words[&(pc + 1)] & 0x0f80 == 0 => (),
            0x0c00..=0x0cff if proof.is_some() => (),
            0 | 0x0400..=0x05ff | 0x6d00..=0x6dff | 0x7d00..=0x7dff => (),
            _ => {
                let reason = proof
                    .and_then(Result::err)
                    .unwrap_or("teak.image.unproven-flow");
                return Err(format!("{reason} at DSP word {pc:#x}"));
            }
        }
        todo.push(next);
    }
    Ok(())
}

fn collect(
    input: &[u8],
    lift: &impl Fn(&[u8]) -> bool,
    images: &mut BTreeMap<String, Upload>,
    general: bool,
) {
    for (bytes, parsed) in relift_3ds_formats::dsp::candidates(input) {
        let c = match parsed {
            Ok(c) => c,
            Err(error) => {
                use relift_3ds_formats::Error;
                let why = match error {
                    Error::Malformed(
                        why @ ("DSP1 overlapping segments" | "DSP1 segment type or bounds"),
                    ) => why,
                    Error::Range {
                        what: "DSP1 segment",
                        ..
                    } => "DSP1 segment source bounds",
                    _ => continue,
                };
                let symbol = format!("ctr_dsp_image_{}", images.len());
                images.entry(sha256_hex(bytes)).or_insert_with(|| Upload {
                    size: bytes.len(),
                    symbol,
                    program: None,
                    reason: Some(why.to_owned()),
                    invalid: true,
                });
                continue;
            }
        };
        let hash = sha256_hex(c.bytes());
        if images.contains_key(&hash) {
            continue;
        }
        let symbol = format!("ctr_dsp_image_{}", images.len());
        let handshake = c.bytes()[0x10f] != 0;
        let selected = lift(c.bytes());
        let general = general || (!handshake && selected);
        let proof = (handshake && (general || !selected)).then(|| contract::verify(&c));
        if let Some(Err(reason @ contract::MIXER)) = proof {
            images.insert(
                hash,
                Upload {
                    size: c.bytes().len(),
                    symbol,
                    program: None,
                    reason: Some(reason.to_owned()),
                    invalid: false,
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
        let roots = if general {
            vec![0]
        } else {
            c.roots(&[6, 14, 22])
        };
        let prepared = prepare(&symbol, &words, &roots).and_then(|image| {
            if !general {
                check_entries(&words, &image, proof)?;
                if let Some(result) = proof {
                    result?;
                }
            }
            Ok(image)
        });
        let (program, reason) = match prepared {
            Ok(image) => (Some(image), None),
            Err(reason) => (None, Some(reason)),
        };
        images.insert(
            hash,
            Upload {
                size: c.bytes().len(),
                symbol,
                program,
                reason,
                invalid: false,
            },
        );
    }
}

/// Discover distinct uploads in a 3DSX or decrypted CXI.
///
/// # Errors
/// The executable or its filesystem is malformed. Lift failures are recorded per upload.
pub fn components(file: &[u8]) -> Result<BTreeMap<String, Upload>, String> {
    let mut images = BTreeMap::new();
    visit_files(file, |bytes| {
        collect(bytes, &|_| false, &mut images, true);
        Ok(())
    })?;
    Ok(images)
}

/// Fixture selection for legacy handshake contracts and explicitly selected
/// direct AOT streams. Selection cannot reinterpret a rejected instruction.
/// No running image changes backend.
///
/// # Errors
/// Returns the same discovery errors as [`components`].
pub fn components_with_handshake(
    file: &[u8],
    lift: impl Fn(&[u8]) -> bool,
) -> Result<BTreeMap<String, Upload>, String> {
    let mut images = BTreeMap::new();
    visit_files(file, |bytes| {
        collect(bytes, &lift, &mut images, false);
        Ok(())
    })?;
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
            .as_deref()
            .map_or_else(|| "NULL".into(), |why| format!("\"{why}\""));
        writeln!(
            c,
            "    {{\"{hash}\", {}, {target}, {reason}, &(uint8_t){{0}}, {}}},",
            image.size,
            u8::from(image.invalid)
        )
        .unwrap();
    }
    c.push_str("    {NULL, 0, NULL, NULL, NULL, 0}\n};\n");
    c
}
