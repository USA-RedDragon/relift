//! Read-only source identification for New build, not import validation.
use std::{
    fs::File,
    io::{self, Read},
    path::Path,
};

/// Import keys from `relift/src/guests.rs`, plus the Switch pipeline.
/// Color, Game Gear and Switch 2 share their respective family importers.
pub const SOURCE_GUESTS: &[&str] = &[
    "switch", "gb", "gba", "nds", "n64", "gc", "sms", "linux", "macos", "windows",
];

/// Evidence stays attached to the original selection, even after an override.
#[derive(Clone, Debug)]
pub struct SourceInspection {
    pub detected: Option<&'static str>,
    pub evidence: String,
    pub is_project: bool,
    name: Option<String>,
}

impl SourceInspection {
    /// A project keeps the guest it was imported with; manual picks are ignored.
    #[must_use]
    pub fn selected(&self, manual: Option<&'static str>) -> Option<&'static str> {
        if self.is_project || self.detected == Some("library") {
            return self.detected;
        }
        manual
            .filter(|id| SOURCE_GUESTS.contains(id))
            .or(self.detected)
    }

    /// The title stored in the input's own header, never a filename guess.
    #[must_use]
    pub fn title(&self) -> Option<String> {
        self.name.clone()
    }
}

/// Printable ASCII of a fixed header field, cut at NUL and trimmed.
fn ascii_title(field: &[u8]) -> Option<String> {
    let end = field.iter().position(|b| *b == 0).unwrap_or(field.len());
    let text: String = field[..end]
        .iter()
        .map(|&b| {
            if b.is_ascii_graphic() || b == b' ' {
                b as char
            } else {
                ' '
            }
        })
        .collect();
    let text = text.trim();
    (!text.is_empty()).then(|| text.to_string())
}

/// First package of a NUP: the meta name (TLV 5), else the NACP's first
/// name (TLV 2), else the title id in hex.
fn nup_title(h: &[u8], meta: Option<&[u8]>) -> Option<String> {
    let mut at = 0usize;
    while let Some(meta) = meta {
        let (Some(ty), Some(n)) = (meta.get(at..at + 2), meta.get(at + 4..at + 8)) else {
            break;
        };
        let ty = u16::from_le_bytes(ty.try_into().ok()?);
        let n = u32::from_le_bytes(n.try_into().ok()?) as usize;
        let Some(payload) = meta.get(at + 8..at + 8 + n) else {
            break;
        };
        let found = match ty {
            5 => std::str::from_utf8(payload)
                .ok()
                .map(|s| s.trim().to_string()),
            2 => payload
                .get(..0x200)
                .and_then(|name| std::str::from_utf8(name.split(|b| *b == 0).next()?).ok())
                .map(|s| s.trim().to_string()),
            _ => None,
        };
        if let Some(name) = found.filter(|s| !s.is_empty()) {
            return Some(name);
        }
        at += 8 + n;
    }
    let record = usize::from(u16::from_le_bytes(h.get(4..6)?.try_into().ok()?)) + 0x30;
    let id = u64::from_le_bytes(h.get(record..record + 8)?.try_into().ok()?);
    (id != 0).then(|| format!("{id:016X}"))
}

/// Reads the first package's meta block, bounded, without parsing the rest.
fn nup_meta(path: &Path, h: &[u8]) -> Option<Vec<u8>> {
    use std::io::{Seek, SeekFrom};
    let record = usize::from(u16::from_le_bytes(h.get(4..6)?.try_into().ok()?)) + 0x30;
    let offset = u64::from_le_bytes(h.get(record + 0x20..record + 0x28)?.try_into().ok()?);
    let size = u32::from_le_bytes(h.get(record + 0x28..record + 0x2c)?.try_into().ok()?);
    if offset == 0 || size == 0 || size > 0x10_0000 {
        return None;
    }
    let mut file = File::open(path).ok()?;
    file.seek(SeekFrom::Start(offset)).ok()?;
    let mut meta = Vec::new();
    file.take(u64::from(size)).read_to_end(&mut meta).ok()?;
    Some(meta)
}

/// Use the revision in the application id for presentation; import still
/// uses the shared Switch pipeline. Skip malformed or oversized artwork.
pub(crate) fn package_art(path: &Path) -> Option<egui::ColorImage> {
    let header = prefix(path).ok()?;
    let meta = nup_meta(path, &header)?;
    let mut tlv = meta.as_slice();
    while tlv.len() >= 8 {
        let kind = u16::from_le_bytes(tlv[..2].try_into().ok()?);
        let size = u32::from_le_bytes(tlv[4..8].try_into().ok()?) as usize;
        let (data, next) = tlv[8..].split_at_checked(size)?;
        tlv = next;
        if kind != 3 {
            continue;
        }
        if data.starts_with(b"RIFF") {
            let mut d = image_webp::WebPDecoder::new(std::io::Cursor::new(data)).ok()?;
            let (w, h) = d.dimensions();
            if !(1..=1024).contains(&w) || !(1..=1024).contains(&h) {
                return None;
            }
            let mut pixels = vec![0; d.output_buffer_size()?];
            d.read_image(&mut pixels).ok()?;
            let size = [w as usize, h as usize];
            return Some(if d.has_alpha() {
                egui::ColorImage::from_rgba_unmultiplied(size, &pixels)
            } else {
                egui::ColorImage::from_rgb(size, &pixels)
            });
        }
        let mut d = jpeg_decoder::Decoder::new(data);
        d.set_max_decoding_buffer_size(4 << 20);
        d.read_info().ok()?;
        let info = d.info()?;
        if info.width > 1024
            || info.height > 1024
            || info.pixel_format != jpeg_decoder::PixelFormat::RGB24
        {
            return None;
        }
        return Some(egui::ColorImage::from_rgb(
            [info.width.into(), info.height.into()],
            &d.decode().ok()?,
        ));
    }
    None
}

/// Reads a fixed-size prefix only. No subprocesses, imports or file writes.
pub fn inspect_source(path: &Path) -> io::Result<SourceInspection> {
    if path.metadata()?.is_dir() {
        let manifest = path.join("relift.toml");
        if manifest.is_file() {
            if let Some(project) = project_header(&prefix(&manifest)?) {
                return Ok(project);
            }
        }
        for relative in ["exefs/main", "base/exefs/main"] {
            let main = path.join(relative);
            if main.is_file() && prefix(&main)?.starts_with(b"NSO0") {
                return Ok(SourceInspection {
                    detected: Some("switch"),
                    evidence: format!("NSO0 in {relative} · Switch family"),
                    is_project: false,
                    name: None,
                });
            }
        }
        return Ok(SourceInspection {
            detected: None,
            evidence: "No project or ExeFS header in folder. Choose a guest manually.".into(),
            is_project: false,
            name: None,
        });
    }
    let header = prefix(path)?;
    if crate::scan::is_library(path) {
        return Ok(SourceInspection {
            detected: Some("library"),
            evidence: "Shared library · Builds a library, not an executable.".into(),
            is_project: false,
            name: None,
        });
    }
    if path
        .extension()
        .is_some_and(|ext| ext.eq_ignore_ascii_case("toml"))
    {
        if let Some(project) = project_header(&header) {
            return Ok(project);
        }
    }
    let mut info = identify(&header);
    if info.detected == Some("switch") {
        info.name = nup_title(&header, nup_meta(path, &header).as_deref());
        if header.starts_with(b"NUP\x01") {
            let record = usize::from(u16::from_le_bytes([header[4], header[5]])) + 0x30;
            info.evidence = if header.get(record + 7) == Some(&4) {
                "Decrypted package · Nintendo Switch 2"
            } else {
                "Decrypted package · Nintendo Switch"
            }
            .into();
        }
    }
    Ok(info)
}

fn prefix(path: &Path) -> io::Result<Vec<u8>> {
    if !path.metadata()?.is_file() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "Select a regular file",
        ));
    }
    let mut header = Vec::new();
    File::open(path)?.take(0x8200).read_to_end(&mut header)?;
    Ok(header)
}

/// Looks for the stanza written by `relift import`, not arbitrary TOML syntax.
/// Leave all paths and settings untouched for the CLI to validate on open.
fn project_header(h: &[u8]) -> Option<SourceInspection> {
    let text = std::str::from_utf8(h).ok()?;
    if let Ok(table) = text.parse::<toml::Table>() {
        if let Some(library) = table.get("library") {
            if table.contains_key("game") {
                return None;
            }
            return Some(SourceInspection {
                detected: Some("library"),
                is_project: true,
                name: Some(library.get("namespace")?.as_str()?.to_owned()),
                evidence: "Library project · Builds a library, not an executable.".into(),
            });
        }
    }
    let mut lines = text
        .trim_start_matches('\u{feff}')
        .lines()
        .map(|line| line.split('#').next().unwrap_or_default().trim());
    lines.find(|line| *line == "[game]")?;
    let detected = lines
        .take_while(|line| !line.starts_with('['))
        .find_map(|line| {
            let (key, value) = line.split_once('=')?;
            if key.trim() != "guest" {
                return None;
            }
            let value = value.trim();
            let quote = value.chars().next().filter(|c| matches!(c, '\'' | '"'))?;
            let id = value.strip_prefix(quote)?.strip_suffix(quote)?;
            SOURCE_GUESTS.iter().copied().find(|name| *name == id)
        });
    Some(SourceInspection {
        is_project: true,
        detected,
        evidence: "Found [game] in TOML. Open this project instead.".into(),
        name: text.parse::<toml::Table>().ok().and_then(|doc| {
            let title = doc.get("game")?.get("title")?.as_str()?.trim();
            (!title.is_empty()).then(|| title.to_owned())
        }),
    })
}

/// Both handhelds subtract 0x19 plus the sum of their header fields.
fn complement(fields: &[u8]) -> u8 {
    fields
        .iter()
        .fold(0u8.wrapping_sub(0x19), |sum, byte| sum.wrapping_sub(*byte))
}

/// DS cartridge CRC, as in `guests/nds/formats/src/checksum.rs`.
fn crc16(bytes: &[u8]) -> [u8; 2] {
    let mut crc = 0xffff_u16;
    for byte in bytes {
        crc ^= u16::from(*byte);
        for _ in 0..8 {
            crc = (crc >> 1) ^ if crc & 1 == 1 { 0xa001 } else { 0 };
        }
    }
    crc.to_le_bytes()
}

/// Raw GCM: the GameCube word is set and the Wii word is not.
fn is_gamecube_gcm(h: &[u8]) -> bool {
    let word = |at: usize| {
        h.get(at..at + 4)
            .map(|w| u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
    };
    word(0x1c) == Some(0xc233_9f3d) && word(0x18) != Some(0x5d1c_9ea3)
}

/// Outer container magic of the disc formats `relift import` reads. The
/// console inside is checked by the import, not here.
fn disc_container(magic: &[u8]) -> Option<&'static str> {
    match magic {
        b"RVZ\x01" => Some("RVZ"),
        b"WIA\x01" => Some("WIA"),
        b"CISO" => Some("CISO"),
        [0x01, 0xc0, 0x0b, 0xb1] => Some("GCZ"),
        b"WBFS" => Some("WBFS"),
        _ => None,
    }
}

fn identify(h: &[u8]) -> SourceInspection {
    let titled = |guest, evidence: &str, name: Option<String>| SourceInspection {
        detected: Some(guest),
        evidence: evidence.into(),
        is_project: false,
        name,
    };
    let found = |guest, evidence: &str| titled(guest, evidence, None);
    let n64 = |order: fn(&[u8]) -> Vec<u8>, evidence: &str| {
        titled("n64", evidence, ascii_title(&order(&h[0x20..0x34])))
    };
    if h.len() >= 0x80 && h.starts_with(b"NUP\x01") {
        return found("switch", "NUP v1 · Switch family");
    }
    if h.len() >= 0x40 && is_gamecube_gcm(h) {
        return titled(
            "gc",
            "GameCube disc header",
            ascii_title(&h[0x20..h.len().min(0x60)]),
        );
    }
    if let Some(label) = h.get(..4).and_then(disc_container) {
        return found("gc", &format!("{label} disc container · GameCube"));
    }
    if h.len() >= 0x40 {
        match &h[..4] {
            [0x80, 0x37, 0x12, 0x40] => return n64(<[u8]>::to_vec, "PI header · z64 byte order"),
            [0x37, 0x80, 0x40, 0x12] => {
                return n64(
                    |b| b.chunks(2).flat_map(|c| c.iter().rev().copied()).collect(),
                    "PI header · v64 byte order",
                )
            }
            [0x40, 0x12, 0x37, 0x80] => {
                return n64(
                    |b| b.chunks(4).flat_map(|c| c.iter().rev().copied()).collect(),
                    "PI header · n64 byte order",
                )
            }
            _ => {}
        }
    }
    for offset in [0x1ff0, 0x3ff0, 0x7ff0] {
        if [offset, offset + 0x200]
            .iter()
            .any(|&at| h.get(at..at + 8) == Some(b"TMR SEGA"))
        {
            return found("sms", "TMR SEGA cartridge header");
        }
    }
    if h.len() >= 0x160
        && h[0x15c..0x15e] == crc16(&h[0xc0..0x15c])
        && h[0x15e..0x160] == crc16(&h[..0x15e])
    {
        return titled(
            "nds",
            "DS logo and header CRCs match",
            ascii_title(&h[..0xc]),
        );
    }
    if h.len() >= 0xc0 && h[3] == 0xea && h[0xb2] == 0x96 && complement(&h[0xa0..0xbd]) == h[0xbd] {
        return titled(
            "gba",
            "ARM branch, fixed byte and GBA checksum",
            ascii_title(&h[0xa0..0xac]),
        );
    }
    if h.len() >= 0x150
        && (h[0x104..].starts_with(&[0xce, 0xed, 0x66, 0x66])
            || matches!(h[0x100..0x102], [0x18 | 0xc3, _] | [0, 0xc3]))
        && complement(&h[0x134..0x14d]) == h[0x14d]
    {
        let cgb = matches!(h[0x143], 0x80 | 0xc0);
        // On CGB carts a four-character manufacturer code can replace the title suffix.
        let title_end = if !cgb {
            0x144
        } else if h[0x13f..0x143]
            .iter()
            .all(|b| b.is_ascii_uppercase() || b.is_ascii_digit())
        {
            0x13f
        } else {
            0x143
        };
        return titled(
            "gb",
            if cgb {
                "Game Boy Color flag and header checksum"
            } else {
                "Game Boy header checksum and signature"
            },
            ascii_title(&h[0x134..title_end]),
        );
    }
    if h.len() >= 64 && h.starts_with(b"MZ") {
        let offset = u32::from_le_bytes(h[0x3c..0x40].try_into().unwrap()) as usize;
        if let Some(pe) = h.get(offset..) {
            if pe.starts_with(b"PE\0\0\x64\x86") && pe.get(24..26) == Some(&[0x0b, 2]) {
                return found("windows", "PE32+ · x86-64");
            }
        }
    }
    if h.len() >= 32 && h.starts_with(&[0xcf, 0xfa, 0xed, 0xfe]) && h[12..16] == [2, 0, 0, 0] {
        match &h[4..8] {
            [7, 0, 0, 1] => return found("macos", "Mach-O · x86-64"),
            [12, 0, 0, 1] => return found("macos", "Mach-O · ARM64"),
            _ => {}
        }
    }
    if h.len() >= 52 && h.starts_with(b"\x7fELF") && h[6] == 1 {
        match (h[4], h[5], &h[16..20]) {
            (1, 1, [2 | 3, 0, 3, 0]) => return found("linux", "ELF · i386"),
            (1, 2, [0, 2 | 3, 0, 20]) => return found("linux", "ELF · PowerPC"),
            (2, 1, [2 | 3, 0, 62, 0]) if h.len() >= 64 => return found("linux", "ELF · x86-64"),
            (2, 1, [2 | 3, 0, 183, 0]) if h.len() >= 64 => return found("linux", "ELF · AArch64"),
            _ => {}
        }
    }
    SourceInspection {
        detected: None,
        evidence: "Unrecognized header. Choose a guest manually.".into(),
        is_project: false,
        name: None,
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn library_project_is_not_a_game_project() {
        let d = tempfile::tempdir().unwrap();
        crate::fixture_file(
            d.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='adder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let input = super::inspect_source(d.path()).unwrap();
        assert_eq!(input.detected, Some("library"));
        assert_eq!(input.title().as_deref(), Some("adder"));
        assert!(input.is_project);
        assert_eq!(
            input.evidence,
            "Library project · Builds a library, not an executable."
        );
    }
    use super::*;

    #[test]
    #[cfg(all(
        target_os = "linux",
        any(target_arch = "x86_64", target_arch = "aarch64")
    ))]
    fn reads_an_actual_elf_header() {
        let info = inspect_source(&std::env::current_exe().unwrap()).unwrap();
        assert_eq!(info.detected, Some("linux"));
        assert!(info.evidence.contains("ELF"));
        assert_eq!(info.selected(None), Some("linux"));
        assert_eq!(info.selected(Some("gb")), Some("gb"));
        assert_eq!(info.detected, Some("linux"));
    }

    #[test]
    fn project_is_not_an_overridable_raw_input() {
        let info = project_header(
            b"[game] # project\nguest = 'gba' # imported\n[settings]\nguest = 'linux'\n",
        )
        .unwrap();
        assert!(info.is_project);
        assert_eq!(info.detected, Some("gba"));
        assert_eq!(info.selected(Some("linux")), Some("gba"));
        assert!(
            project_header(b"[game]\nsource = 'dump.nup'")
                .unwrap()
                .is_project
        );
    }

    #[test]
    fn unknown_is_not_the_same_as_missing() {
        let info = inspect_source(Path::new("Cargo.toml")).unwrap();
        assert!(!info.is_project);
        assert!(!info.evidence.is_empty());
        assert_eq!(info.selected(None), None);
        assert_eq!(info.selected(Some("n64")), Some("n64"));
        assert_eq!(info.selected(Some("not-a-guest")), None);
        assert!(inspect_source(Path::new("Cargo.toml/not-a-file")).is_err());
        assert_eq!(identify(b"#!/bin/sh\nexit 0\n").detected, None);
    }

    #[test]
    fn signatures_are_not_filename_guesses() {
        for (magic, guest, evidence) in [
            (*b"NUP\x01", "switch", "NUP"),
            ([0x80, 0x37, 0x12, 0x40], "n64", "z64"),
            ([0x37, 0x80, 0x40, 0x12], "n64", "v64"),
            ([0x40, 0x12, 0x37, 0x80], "n64", "n64"),
        ] {
            let mut data = [0; 0x100];
            data[..4].copy_from_slice(&magic);
            let info = identify(&data);
            assert_eq!(info.detected, Some(guest));
            assert!(info.evidence.contains(evidence));
            assert_eq!(identify(&magic).detected, None);
        }
        let mut sega = [0; 0x4000];
        sega[0x3ff0..0x3ff8].copy_from_slice(b"TMR SEGA");
        assert_eq!(identify(&sega).detected, Some("sms"));
    }

    #[test]
    fn gamecube_discs_are_found_by_signature_in_every_container() {
        let mut gcm = [0; 0x100];
        gcm[..6].copy_from_slice(b"GALE01");
        gcm[0x1c..0x20].copy_from_slice(&0xc233_9f3d_u32.to_be_bytes());
        gcm[0x20..0x2a].copy_from_slice(b"Test Disc\0");
        let info = identify(&gcm);
        assert_eq!(info.detected, Some("gc"));
        assert_eq!(info.title().as_deref(), Some("Test Disc"));
        assert!(info.evidence.contains("GameCube"));
        gcm[0x18..0x1c].copy_from_slice(&0x5d1c_9ea3_u32.to_be_bytes());
        assert_eq!(identify(&gcm).detected, None);
        for (magic, label) in [
            (&b"RVZ\x01"[..], "RVZ"),
            (b"WIA\x01", "WIA"),
            (b"CISO", "CISO"),
            (&[0x01, 0xc0, 0x0b, 0xb1], "GCZ"),
            (b"WBFS", "WBFS"),
        ] {
            let mut data = [0; 0x100];
            data[..4].copy_from_slice(magic);
            let info = identify(&data);
            assert_eq!(info.detected, Some("gc"), "{label}");
            assert!(info.evidence.contains(label));
            assert!(SOURCE_GUESTS.contains(&"gc"));
        }
    }

    #[test]
    fn handheld_headers_must_pass_checksum() {
        let mut gb = [0; 0x150];
        gb[0x101] = 0xc3;
        gb[0x14d] = 0xe7;
        let mut gba = [0; 0xc0];
        gba[3] = 0xea;
        gba[0xb2] = 0x96;
        gba[0xbd] = 0x51;
        let mut nds = [0; 0x160];
        nds[0x21] = 0x40;
        nds[0x31] = 0x80;
        nds[0x15c..].copy_from_slice(&[0x55, 0xe1, 0xc2, 0x51]);
        for (header, id, checksum) in [
            (&mut gb[..], "gb", 0x14d),
            (&mut gba[..], "gba", 0xbd),
            (&mut nds[..], "nds", 0x15e),
        ] {
            assert_eq!(identify(header).detected, Some(id));
            header[checksum] ^= 1;
            assert_eq!(identify(header).detected, None);
        }
    }

    #[test]
    fn desktop_headers_check_architecture_and_offsets() {
        let mut pe = [0; 256];
        pe[..2].copy_from_slice(b"MZ");
        pe[0x3c] = 0x80;
        pe[0x80..0x86].copy_from_slice(b"PE\0\0\x64\x86");
        pe[0x98..0x9a].copy_from_slice(&[0x0b, 2]);
        assert_eq!(identify(&pe).detected, Some("windows"));
        pe[0x3c..0x40].fill(0xff);
        assert_eq!(identify(&pe).detected, None);
        let mut macho = [0; 32];
        macho[..8].copy_from_slice(&[0xcf, 0xfa, 0xed, 0xfe, 12, 0, 0, 1]);
        macho[12] = 2;
        assert_eq!(identify(&macho).detected, Some("macos"));
        macho[4] = 0;
        assert_eq!(identify(&macho).detected, None);
    }

    #[test]
    fn a_project_keeps_the_display_title_instead_of_the_folder_slug() {
        let project = project_header(b"[game]\nguest='gb'\ntitle='Lane check'\n").unwrap();
        assert_eq!(project.title().as_deref(), Some("Lane check"));
    }

    #[test]
    fn gb_titles_respect_header_layout() {
        let mut gb = [0; 0x150];
        gb[0x101] = 0xc3;
        for (field, title) in [
            // The four-character manufacturer code is not part of the title.
            (b"LANTERN LABTQ7E\xc0", "LANTERN LAB"),
            (b"ABCDEFGHIJK XYZ\x80", "ABCDEFGHIJK XYZ"),
            (b"ABCDEFGHIJKLMNOP", "ABCDEFGHIJKLMNOP"),
            (b"SHORT TITLE  \0\0\0", "SHORT TITLE"),
        ] {
            gb[0x134..0x144].copy_from_slice(field);
            gb[0x14d] = complement(&gb[0x134..0x14d]);
            assert_eq!(identify(&gb).title().as_deref(), Some(title));
        }
    }

    #[test]
    fn titles_come_from_cartridge_headers() {
        let mut gb = [0; 0x150];
        gb[0x101] = 0xc3;
        gb[0x134..0x13f].copy_from_slice(b"LANTERN LAB");
        gb[0x143] = 0x80;
        gb[0x14d] = complement(&gb[0x134..0x14d]);
        assert_eq!(identify(&gb).title().as_deref(), Some("LANTERN LAB"));
        let mut gba = [0; 0xc0];
        gba[3] = 0xea;
        gba[0xb2] = 0x96;
        gba[0xa0..0xac].copy_from_slice(b"LANTERN LAB\0");
        gba[0xbd] = complement(&gba[0xa0..0xbd]);
        assert_eq!(identify(&gba).title().as_deref(), Some("LANTERN LAB"));
        let mut n64 = [0; 0x40];
        n64[..4].copy_from_slice(&[0x80, 0x37, 0x12, 0x40]);
        n64[0x20..0x34].copy_from_slice(b"CLOCKWORK HARBOR    ");
        assert_eq!(identify(&n64).title().as_deref(), Some("CLOCKWORK HARBOR"));
        for pair in n64.chunks_mut(2) {
            pair.swap(0, 1);
        }
        assert_eq!(identify(&n64).title().as_deref(), Some("CLOCKWORK HARBOR"));
        let mut nds = [0; 0x160];
        nds[..10].copy_from_slice(b"LANTERNLAB");
        let crc = crc16(&nds[0xc0..0x15c]);
        nds[0x15c..0x15e].copy_from_slice(&crc);
        let crc = crc16(&nds[..0x15e]);
        nds[0x15e..0x160].copy_from_slice(&crc);
        assert_eq!(identify(&nds).title().as_deref(), Some("LANTERNLAB"));
    }

    #[test]
    fn elf_and_unknown_have_no_title() {
        assert_eq!(identify(b"#!/bin/sh\nexit 0\n").title(), None);
        assert_eq!(
            inspect_source(&std::env::current_exe().unwrap())
                .unwrap()
                .title(),
            None
        );
    }

    #[test]
    fn nup_title_is_the_meta_name_else_the_title_id() {
        let mut nup = vec![0u8; 0x200];
        nup[..4].copy_from_slice(b"NUP\x01");
        nup[4..6].copy_from_slice(&0x80u16.to_le_bytes());
        nup[0xb0..0xb8].copy_from_slice(&0x0100_FEED_CAFE_0000u64.to_le_bytes());
        assert_eq!(nup_title(&nup, None).as_deref(), Some("0100FEEDCAFE0000"));
        let meta = [&[5u8, 0, 0, 0, 15, 0, 0, 0][..], b"Moonlit Foundry"].concat();
        assert_eq!(
            nup_title(&nup, Some(&meta)).as_deref(),
            Some("Moonlit Foundry")
        );
    }

    /// Opt in with explicit local ROM paths; supplied missing paths are errors.
    #[test]
    fn real_local_roms_have_their_header_titles() {
        let mut checked = 0;
        for (variable, guest) in [
            ("RELIFT_TEST_N64_ROM", "n64"),
            ("RELIFT_TEST_GBA_ROM", "gba"),
            ("RELIFT_TEST_SWITCH_NUP", "switch"),
            ("RELIFT_TEST_SWITCH2_NUP", "switch"),
        ] {
            let Some(path) = std::env::var_os(variable) else {
                continue;
            };
            let path = std::path::PathBuf::from(path);
            assert!(path.is_file(), "{variable}: expected an existing ROM file");
            let info = inspect_source(&path).unwrap();
            assert_eq!(info.detected, Some(guest));
            assert!(info.title().is_some_and(|title| !title.is_empty()));
            checked += 1;
        }
        if checked == 0 {
            eprintln!("No local ROM checks requested; set RELIFT_TEST_N64_ROM, RELIFT_TEST_GBA_ROM, RELIFT_TEST_SWITCH_NUP or RELIFT_TEST_SWITCH2_NUP to opt in.");
        }
    }

    #[test]
    fn unknown_folder_is_not_a_switch_dump() {
        let info = inspect_source(Path::new("src")).unwrap();
        assert!(!info.is_project);
        assert_eq!(info.detected, None);
        assert!(info.evidence.contains("folder"));
    }
}
