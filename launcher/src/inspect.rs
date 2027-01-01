//! Read-only source identification for New build, not import validation.
use crate::guest_catalog::{IMPORTED_ONLY_GUESTS, SOURCE_GUESTS};
use crate::platform::{Disk, Files};
use std::{io, path::Path};

pub(crate) mod original;

pub(crate) fn guest_name(id: &str) -> &str {
    match id {
        "switch" => "Nintendo Switch",
        "linux" => "Linux",
        "ios" => "iOS",
        "macos" => "macOS",
        "windows" => "Windows",
        "gb" => "Game Boy",
        "gba" => "Game Boy Advance",
        "nds" => "Nintendo DS",
        "n64" => "Nintendo 64",
        "gc" => "GameCube",
        "sms" => "Master System",
        "wasm" => "WebAssembly",
        "ps1" => "PlayStation",
        "orbis" => "PlayStation 4 / 5",
        "ps3" => "PlayStation 3",
        "3ds" => "Nintendo 3DS",
        "ngp" => "Neo Geo Pocket",
        "odyssey2" => "Odyssey²",
        "channelf" => "Channel F",
        "supervision" => "Supervision",
        "genesis" => "Genesis",
        "segacd" => "Sega CD",
        "c64" => "Commodore 64",
        "pokemini" => "Pokémon Mini",
        "pce" => "PC Engine",
        "vectrex" => "Vectrex",
        "vb" => "Virtual Boy",
        "java" => "Java ME",
        "vita" => "PlayStation Vita",
        "xbox" => "Xbox",
        _ => id,
    }
}

/// Evidence stays attached to the original selection, even after an override.
#[derive(Clone, Debug)]
pub struct SourceInspection {
    pub detected: Option<&'static str>,
    pub evidence: String,
    pub is_project: bool,
    name: Option<String>,
    ds_icon: Option<std::sync::Arc<[u8]>>,
}

impl SourceInspection {
    #[cfg(test)]
    pub(crate) fn named_for_test(guest: &'static str, name: &str) -> Self {
        Self {
            detected: Some(guest),
            evidence: String::new(),
            is_project: false,
            ds_icon: None,
            name: Some(name.into()),
        }
    }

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

    pub(crate) fn artwork(&self, files: &dyn Files, path: &Path) -> Option<egui::ColorImage> {
        if self.detected == Some("switch") && !self.is_project {
            return package_art(files, path);
        }
        let installed = (self.detected == Some("nds") && !self.is_project)
            .then(|| installed_ds_icon(files, path))
            .flatten();
        installed
            .as_deref()
            .or(self.ds_icon.as_deref())
            .map(|rgba| egui::ColorImage::from_rgba_unmultiplied([32, 32], rgba))
    }

    /// The title stored in the input's own metadata, never a filename guess.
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
fn nup_meta(files: &dyn Files, path: &Path, h: &[u8]) -> Option<Vec<u8>> {
    let record = usize::from(u16::from_le_bytes(h.get(4..6)?.try_into().ok()?)) + 0x30;
    let offset = u64::from_le_bytes(h.get(record + 0x20..record + 0x28)?.try_into().ok()?);
    let size = u32::from_le_bytes(h.get(record + 0x28..record + 0x2c)?.try_into().ok()?);
    if offset == 0 || size == 0 || size > 0x10_0000 {
        return None;
    }
    files.read_at(path, offset, size as usize).ok()
}

/// Use the revision in the application id for presentation; import still
/// uses the shared Switch pipeline. Skip malformed or oversized artwork.
fn package_art(files: &dyn Files, path: &Path) -> Option<egui::ColorImage> {
    let header = prefix(files, path).ok()?;
    let meta = nup_meta(files, path, &header)?;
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

/// Existing projects run from their folder, including when the picker returned
/// the manifest itself. Keep relative paths relative and leave directories alone.
pub(crate) fn project_dir<'a>(files: &dyn Files, path: &'a Path) -> &'a Path {
    if path.ends_with("relift.toml") && files.len(path).is_ok() {
        return path
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new("."));
    }
    path
}

fn ds_language(locale: &str) -> usize {
    let tag = locale
        .split(['_', '-', '.', '@'])
        .next()
        .unwrap_or_default();
    ["ja", "en", "fr", "de", "it", "es", "zh", "ko"]
        .iter()
        .position(|code| tag.eq_ignore_ascii_case(code))
        .unwrap_or(1)
}

fn ds_banner(files: &dyn Files, path: &Path, header: &[u8]) -> Option<relift_nds_formats::Banner> {
    let offset = u32::from_le_bytes(header.get(0x68..0x6c)?.try_into().ok()?);
    if (offset as usize) < relift_nds_formats::header::HEADER_LEN {
        return None;
    }
    // The largest banner includes the DSi animation data covered by its CRC.
    let bytes = files.read_at(path, offset.into(), 0x23c0).ok()?;
    relift_nds_formats::Banner::parse(&bytes)
}

fn installed_ds_icon(files: &dyn Files, path: &Path) -> Option<Vec<u8>> {
    let hex_word = |s: &str| s.len() == 8 && s.bytes().all(|b| b.is_ascii_hexdigit());
    if !path.extension()?.eq_ignore_ascii_case("app") || !hex_word(path.file_stem()?.to_str()?) {
        return None;
    }
    let content = path.parent()?;
    let title = content.parent()?;
    let group = title.parent()?;
    if !content.ends_with("content") || !group.ends_with("title/00030004") {
        return None;
    }
    let component = title.file_name()?.to_str()?;
    if !hex_word(component) || !files.safe_input(path) || files.len(path).ok()? < 0x1000 {
        return None;
    }
    let header = files.read_at(path, 0, 0x1000).ok()?;
    let dsi = relift_nds_formats::DsiHeader::parse(&header).ok()??;
    let id = dsi.title_id.0;
    if !matches!(dsi.unit_code, 2 | 3)
        || !dsi.custom_icon()
        || id >> 32 != 0x0003_0004
        || u32::from_str_radix(component, 16).ok()? != id as u32
        || header[0x0c..0x10] != (id as u32).to_be_bytes()
    {
        return None;
    }
    let save = title.join("data/banner.sav");
    if !files.safe_input(&save) || files.len(&save).ok()? != 0x4000 {
        return None;
    }
    let save = files.read_at(&save, 0, 0x4001).ok()?;
    Some(
        relift_nds_formats::Banner::parse_save(&save)?
            .into_iter()
            .next()?
            .rgba,
    )
}

/// Reads a fixed prefix and bounded metadata only. No imports or file writes.
pub fn inspect_source(path: &Path) -> io::Result<SourceInspection> {
    inspect_in(&Disk::ambient(), path)
}

/// [`inspect_source`] over any [`Files`].
pub fn inspect_in(files: &dyn Files, path: &Path) -> io::Result<SourceInspection> {
    if files.is_dir(path) {
        let manifest = path.join("relift.toml");
        if files.len(&manifest).is_ok() {
            if let Some(project) = project_header(&prefix(files, &manifest)?) {
                return Ok(project);
            }
        }
        for relative in ["exefs/main", "base/exefs/main"] {
            let main = path.join(relative);
            if files.len(&main).is_ok() && prefix(files, &main)?.starts_with(b"NSO0") {
                return Ok(SourceInspection {
                    detected: Some("switch"),
                    evidence: format!("NSO0 in {relative} · Switch family"),
                    is_project: false,
                    ds_icon: None,
                    name: None,
                });
            }
        }
        return Ok(SourceInspection {
            detected: None,
            evidence: "No project or ExeFS header in folder. Choose a guest manually.".into(),
            is_project: false,
            ds_icon: None,
            name: None,
        });
    }
    let (header, len) = sized_prefix(files, path)?;
    if crate::scan::is_library(path) {
        return Ok(SourceInspection {
            detected: Some("library"),
            evidence: "Shared library · Builds a library, not an executable.".into(),
            is_project: false,
            ds_icon: None,
            name: None,
        });
    }
    if path.ends_with("relift.toml") {
        if let Some(project) = project_header(&header) {
            return Ok(project);
        }
    }
    let mut info = identify(&header);
    if info.detected.is_none() && relift_supervision_formats::Cartridge::matches(path, len) {
        let size = if len < 1024 {
            format!("{len} bytes")
        } else {
            format!("{} KiB", len / 1024)
        };
        info.detected = Some("supervision");
        info.evidence = format!(".sv extension · {size} cartridge size");
    }
    if info.detected == Some("nds") {
        if let Some(banner) = ds_banner(files, path, &header) {
            let language = ds_language(&crate::platform::locale().unwrap_or_default());
            if let Some(title) = banner.display_title(language) {
                info.name = Some(title.to_owned());
            }
            info.ds_icon = Some(banner.icon_rgba.into());
        }
    }
    if info.detected == Some("switch") {
        info.name = nup_title(&header, nup_meta(files, path, &header).as_deref());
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

fn prefix(files: &dyn Files, path: &Path) -> io::Result<Vec<u8>> {
    sized_prefix(files, path).map(|(bytes, _)| bytes)
}

fn sized_prefix(files: &dyn Files, path: &Path) -> io::Result<(Vec<u8>, u64)> {
    let len = files
        .len(path)
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "Select a regular file"))?;
    Ok((files.read_at(path, 0, 0x8200)?, len))
}

/// Looks for the stanza written by `relift import`, not arbitrary TOML syntax.
/// Leave all paths and settings untouched for the CLI to validate on open.
fn project_header(h: &[u8]) -> Option<SourceInspection> {
    let text = std::str::from_utf8(h).ok()?;
    if let Ok(table) = text.parse::<toml::Table>() {
        if let Some(value) = table.get("library") {
            if table.contains_key("game") {
                // The CLI rejects both shapes. Keep this a project so a manual
                // guest override cannot turn the manifest into a raw import.
                return Some(SourceInspection {
                    detected: None,
                    is_project: true,
                    ds_icon: None,
                    name: None,
                    evidence: "Cannot mix [game] and [library].".into(),
                });
            }
            let library = match value.as_array().map(Vec::as_slice) {
                Some([entry]) => entry,
                Some(_) => return None,
                None => value,
            };
            return Some(SourceInspection {
                detected: Some("library"),
                is_project: true,
                ds_icon: None,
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
            // Imported projects carry the guest key even when the raw picker doesn't offer it.
            SOURCE_GUESTS
                .iter()
                .copied()
                .chain(IMPORTED_ONLY_GUESTS.iter().map(|&(key, _)| key))
                .find(|name| *name == id)
        });
    Some(SourceInspection {
        is_project: true,
        detected,
        evidence: "Found [game] in TOML. Open this project instead.".into(),
        ds_icon: None,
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

fn crc16(bytes: &[u8]) -> [u8; 2] {
    relift_nds_formats::checksum::crc16(bytes).to_le_bytes()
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
        ds_icon: None,
        name,
    };
    let found = |guest, evidence: &str| titled(guest, evidence, None);
    let n64 = |order: fn(&[u8]) -> Vec<u8>, evidence: &str| {
        titled("n64", evidence, ascii_title(&order(&h[0x20..0x34])))
    };
    if h.starts_with(b"\0asm\x01\0\0\0") {
        return found("wasm", "WebAssembly binary module, version 1");
    }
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
                );
            }
            [0x40, 0x12, 0x37, 0x80] => {
                return n64(
                    |b| b.chunks(4).flat_map(|c| c.iter().rev().copied()).collect(),
                    "PI header · n64 byte order",
                );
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
        ds_icon: None,
        name: None,
    }
}

#[cfg(test)]
pub(crate) fn ds_fixture() -> Vec<u8> {
    let mut rom = vec![0; 0x10000 + 0x840];
    rom[..5].copy_from_slice(b"SHORT");
    rom[0x68..0x6c].copy_from_slice(&0x10000u32.to_le_bytes());
    let logo = crc16(&rom[0xc0..0x15c]);
    rom[0x15c..0x15e].copy_from_slice(&logo);
    let header = crc16(&rom[..0x15e]);
    rom[0x15e..0x160].copy_from_slice(&header);
    let banner = &mut rom[0x10000..];
    banner[0] = 1;
    banner[0x20] = 1;
    banner[0x222] = 31;
    for (at, unit) in banner[0x340..]
        .as_chunks_mut::<2>()
        .0
        .iter_mut()
        .zip("Long Title".encode_utf16())
    {
        at.copy_from_slice(&unit.to_le_bytes());
    }
    let checksum = crc16(&banner[0x20..]);
    banner[2..4].copy_from_slice(&checksum);
    rom
}

#[cfg(test)]
mod tests {
    #[test]
    fn installed_dsi_banner_overrides_icon_only_for_its_own_title() {
        let files = crate::platform::MemFiles::default();
        let path = Path::new("nand/title/00030004/4153594e/content/00000042.app");
        let save = Path::new("nand/title/00030004/4153594e/data/banner.sav");
        let decoy = Path::new("nand/title/00030004/4253594e/data/banner.sav");
        let mut srl = ds_fixture();
        srl[0x12] = 3;
        srl[0x0c..0x10].copy_from_slice(b"ASYN");
        srl[0x230..0x238].copy_from_slice(&0x0003_0004_4153_594e_u64.to_le_bytes());
        let header_crc = crc16(&srl[..0x15e]);
        srl[0x15e..0x160].copy_from_slice(&header_crc);
        let mut custom = vec![0; 0x4000];
        custom[..2].copy_from_slice(&0x0103_u16.to_le_bytes());
        custom[0x20] = 1;
        custom[0x1022..0x1024].copy_from_slice(&0x03e0_u16.to_le_bytes());
        custom[0x1120] = 2;
        let crc = crc16(&custom[0x20..0x11a0]);
        custom[8..10].copy_from_slice(&crc);
        files.write(decoy, &custom).unwrap();
        srl[0x1bf] = 4;
        files.write(path, &srl).unwrap();
        let info = inspect_in(&files, path).unwrap();
        assert_eq!(info.detected, Some("nds"));
        assert_eq!(info.title().as_deref(), Some("Long Title"));
        let pixel = || info.artwork(&files, path).unwrap().pixels()[0].to_array();
        assert_eq!(pixel(), [255, 0, 0, 255]);
        files.write(save, &custom).unwrap();
        assert_eq!(pixel(), [0, 255, 0, 255]);
        let crc = custom[0x20];
        custom[0x20] ^= 1;
        files.write(save, &custom).unwrap();
        assert_eq!(pixel(), [255, 0, 0, 255]);
        custom[0x20] = crc;
        files.write(save, &custom[..0x3fff]).unwrap();
        assert_eq!(pixel(), [255, 0, 0, 255]);
        files.write(save, &custom).unwrap();
        srl[0x1bf] = 0;
        files.write(path, &srl).unwrap();
        let no_flag = inspect_in(&files, path).unwrap();
        assert_eq!(
            no_flag.artwork(&files, path).unwrap().pixels()[0].to_array(),
            [255, 0, 0, 255]
        );
        srl[0x1bf] = 4;
        srl[0x12] = 2;
        let header_crc = crc16(&srl[..0x15e]);
        srl[0x15e..0x160].copy_from_slice(&header_crc);
        files.write(path, &srl).unwrap();
        assert_eq!(pixel(), [0, 255, 0, 255]);
        let non_content = path.with_file_name("backup.app");
        files.write(&non_content, &srl).unwrap();
        assert_eq!(
            info.artwork(&files, &non_content).unwrap().pixels()[0].to_array(),
            [255, 0, 0, 255]
        );
        files.write(path, &srl[..0x238]).unwrap();
        assert_eq!(pixel(), [255, 0, 0, 255]);
    }

    #[cfg(unix)]
    #[test]
    fn installed_dsi_banner_rejects_a_link_to_a_different_title() {
        let disk = Disk::ambient();
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path().canonicalize().unwrap();
        let title = root.join("title/00030004/4153594e");
        let app = title.join("content/00000042.app");
        let save = title.join("data/banner.sav");
        let decoy = root.join("title/00030004/4253594e/data/banner.sav");
        let mut rom = ds_fixture();
        rom[0x12] = 3;
        rom[0x0c..0x10].copy_from_slice(b"ASYN");
        rom[0x1bf] = 4;
        rom[0x230..0x238].copy_from_slice(&0x0003_0004_4153_594e_u64.to_le_bytes());
        let crc = crc16(&rom[..0x15e]);
        rom[0x15e..0x160].copy_from_slice(&crc);
        disk.write(&app, &rom).unwrap();
        let mut banner = vec![0; 0x4000];
        banner[..2].copy_from_slice(&0x0103_u16.to_le_bytes());
        banner[0x20] = 1;
        banner[0x1022..0x1024].copy_from_slice(&0x03e0_u16.to_le_bytes());
        banner[0x1120] = 2;
        let crc = crc16(&banner[0x20..0x11a0]);
        banner[8..10].copy_from_slice(&crc);
        disk.write(&decoy, &banner).unwrap();
        disk.write(&save, &banner).unwrap();
        let info = inspect_in(&disk, &app).unwrap();
        let pixel = || info.artwork(&disk, &app).unwrap().pixels()[0].to_array();
        assert_eq!(pixel(), [0, 255, 0, 255]);
        std::fs::remove_file(&save).unwrap();
        std::os::unix::fs::symlink(&decoy, &save).unwrap();
        assert_eq!(pixel(), [255, 0, 0, 255]);
    }

    #[test]
    fn ds_banner_language_follows_locale_with_english_default() {
        for (slot, locale) in [
            "ja_JP.UTF-8",
            "en",
            "fr-CA",
            "de_DE",
            "it",
            "es-MX",
            "zh-Hant",
            "KO_kr",
        ]
        .into_iter()
        .enumerate()
        {
            assert_eq!(ds_language(locale), slot, "{locale}");
        }
        assert_eq!(ds_language("C.UTF-8"), 1);
        assert_eq!(ds_language("pl_PL"), 1);
    }

    #[test]
    fn ds_banner_does_not_replace_project_titles_or_require_valid_metadata() {
        let files = crate::platform::MemFiles::default();
        let path = Path::new("project/cart.nds");
        let mut rom = ds_fixture();
        files.write(path, &rom).unwrap();
        files
            .write(
                Path::new("project/relift.toml"),
                b"[game]\nguest='nds'\ntitle='Chosen'\nsource='cart.nds'\n",
            )
            .unwrap();
        assert_eq!(
            inspect_in(&files, Path::new("project"))
                .unwrap()
                .title()
                .as_deref(),
            Some("Chosen")
        );
        rom[0x10002] ^= 1;
        for offset in [0x10000_u32, 0, u32::MAX] {
            rom[0x68..0x6c].copy_from_slice(&offset.to_le_bytes());
            let header = crc16(&rom[..0x15e]);
            rom[0x15e..0x160].copy_from_slice(&header);
            files.write(path, &rom).unwrap();
            let info = inspect_in(&files, path).unwrap();
            assert_eq!(info.title().as_deref(), Some("SHORT"));
            assert!(info.artwork(&files, path).is_none());
        }
    }

    #[test]
    fn ds_banner_beyond_prefix_supplies_the_source_title() {
        let rom = ds_fixture();
        let mem = crate::platform::MemFiles::default();
        let path = Path::new("cart.bin");
        mem.write(path, &rom).unwrap();
        let dir = tempfile::tempdir().unwrap();
        let file = dir.path().join(path);
        crate::fixture_file(&file, &rom).unwrap();
        for info in [
            inspect_in(&mem, path).unwrap(),
            inspect_source(&file).unwrap(),
        ] {
            assert_eq!(info.detected, Some("nds"));
            assert_eq!(info.title().as_deref(), Some("Long Title"));
        }
    }

    #[test]
    fn mixed_game_and_library_projects_cannot_select_a_guest() {
        for text in [
            "[game]\nguest='linux'\n[[library]]\nroot='lib.so'\n",
            "[[library]]\nnamespace='one'\n[[library]]\nnamespace='two'\n[game]\nguest='gb'",
            "library = [{ namespace='one' }]\n[game]\nguest='gb'",
            "[game]\nguest='gb'\n[library]\nnamespace='one'",
        ] {
            let info = project_header(text.as_bytes()).unwrap();
            assert!(info.is_project, "{text}");
            assert_eq!(info.detected, None, "{text}");
            assert_eq!(info.selected(Some("linux")), None, "{text}");
        }
    }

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
    #[test]
    fn singleton_library_arrays_are_detected_from_the_folder_or_manifest() {
        let files = crate::platform::MemFiles::default();
        let folder = Path::new("project");
        let manifest = folder.join("relift.toml");
        for text in [
            "[[library]]\nnamespace='adder'\nguest='linux'\nroot='adder.so'\nabi='abi.toml'\n",
            "library = [{ namespace='adder', guest='linux', root='adder.so', abi='abi.toml' }]\n",
        ] {
            files.write(&manifest, text.as_bytes()).unwrap();
            for path in [folder, manifest.as_path()] {
                let input = inspect_in(&files, path).unwrap();
                assert_eq!(input.detected, Some("library"), "{path:?}: {text}");
                assert!(input.is_project);
                assert_eq!(input.title().as_deref(), Some("adder"));
                assert_eq!(input.selected(Some("gb")), Some("library"));
            }
        }
    }

    #[test]
    fn ambiguous_or_non_table_library_arrays_are_not_single_library_projects() {
        for text in [
            "library = []",
            "library = ['adder']",
            "library = [{ guest='linux', root='adder.so', abi='abi.toml' }]",
            "library = [{ namespace=7, guest='linux', root='adder.so', abi='abi.toml' }]",
            "[[library]]\nnamespace='adder'\nguest='linux'\nroot='adder.so'\nabi='abi.toml'\n\
             [[library]]\nnamespace='sub'\nguest='linux'\nroot='sub.so'\nabi='abi.toml'\n",
        ] {
            assert!(project_header(text.as_bytes()).is_none(), "{text}");
        }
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
    fn imported_projects_keep_their_guest_even_without_a_raw_picker() {
        for guest in [
            "orbis",
            "supervision",
            "genesis",
            "c64",
            "pokemini",
            "pce",
            "vectrex",
            "java",
            "vita",
            "xbox",
            "ios",
        ] {
            let recipe = format!("[game]\nguest='{guest}'\n");
            let info = project_header(recipe.as_bytes()).unwrap();
            assert_eq!(info.detected, Some(guest));
            assert_eq!(info.selected(Some("gba")), Some(guest));
            assert_ne!(guest_name(guest), guest);
        }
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
    fn raw_wasm_source_uses_v1_header_and_not_extension() {
        let tmp = tempfile::tempdir().unwrap();
        let path = tmp.path().join("module.bin");
        crate::fixture_file(&path, b"\0asm\x01\0\0\0").unwrap();
        let info = inspect_source(&path).unwrap();
        assert_eq!(info.detected, Some("wasm"));
        assert!(info.evidence.contains("WebAssembly"));
        assert_eq!(info.title(), None);
        assert_eq!(info.selected(Some("wasm")), Some("wasm"));
        assert!(SOURCE_GUESTS.contains(&"wasm"));
        assert!(crate::releases::tag("runtime-wasm-v1.0.0").is_none());
        assert_eq!(identify(b"\0asm\x02\0\0\0").detected, None);
        assert_eq!(identify(b"\0asm").detected, None);
    }

    #[test]
    fn ps1_and_wasm_projects_keep_their_imported_guest() {
        let files = crate::platform::MemFiles::default();
        let manifest = Path::new("project/relift.toml");
        for (guest, text, title) in [
            (
                "ps1",
                "[game]\nguest = \"ps1\"\ntitle = \"Demo\"\nimport_dir = \"import\"\n",
                Some("Demo"),
            ),
            (
                "wasm",
                "[game]\nguest = \"wasm\"\ngame = false\nimport_dir = \"import\"\n",
                None,
            ),
        ] {
            files.write(manifest, text.as_bytes()).unwrap();
            for path in [manifest, Path::new("project")] {
                let info = inspect_in(&files, path).unwrap();
                assert!(info.is_project);
                assert_eq!(info.detected, Some(guest));
                assert_eq!(info.selected(Some("linux")), Some(guest));
                assert_eq!(info.title().as_deref(), title);
            }
        }
        assert_eq!(identify(b"").selected(Some("ps1")), None);
        assert_eq!(identify(b"").selected(Some("wasm")), Some("wasm"));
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

    fn gb_rom() -> Vec<u8> {
        let mut gb = vec![0; 0x150];
        gb[0x101] = 0xc3;
        gb[0x134..0x13f].copy_from_slice(b"HARRYPOTTER");
        gb[0x14d] = complement(&gb[0x134..0x14d]);
        gb
    }

    #[test]
    fn a_cartridge_is_inspected_through_files_with_no_disk() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        files.write(Path::new("input/pad.gb"), &gb_rom()).unwrap();
        let info = inspect_in(&files, Path::new("input/pad.gb")).unwrap();
        assert_eq!(info.detected, Some("gb"));
        assert!(inspect_in(&files, Path::new("input/missing.gb")).is_err());
        assert!(inspect_in(&files, Path::new("input")).is_ok());
    }

    #[test]
    fn a_project_folder_is_found_through_files() {
        use crate::platform::{Files, MemFiles};
        let files = MemFiles::default();
        files
            .write(
                Path::new("p/relift.toml"),
                b"[game]\nguest='gb'\ntitle='T'\n",
            )
            .unwrap();
        let info = inspect_in(&files, Path::new("p")).unwrap();
        assert!(info.is_project);
        assert_eq!(info.detected, Some("gb"));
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
            eprintln!(
                "No local ROM checks requested; set RELIFT_TEST_N64_ROM, RELIFT_TEST_GBA_ROM, RELIFT_TEST_SWITCH_NUP or RELIFT_TEST_SWITCH2_NUP to opt in."
            );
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
