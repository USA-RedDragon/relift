//! Locate a PlayStation boot executable in the ISO 9660 data track. Only
//! `SYSTEM.CNF` and the named file are extracted; the runner opens the disc.

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

const BLOCK: usize = 2048;
const RAW: usize = 2352;
const SYNC: &[u8] = b"\x00\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00";
const MAX_CUE: u64 = 128 * 1024;
const MAX_DIR: usize = 4 * 1024 * 1024;
const MAX_CNF: usize = 16 * 1024;

#[derive(Clone, Copy)]
enum Format {
    Iso,
    Mode1,
    Mode2,
}

impl Format {
    fn stride(self) -> usize {
        match self {
            Self::Iso => BLOCK,
            Self::Mode1 | Self::Mode2 => RAW,
        }
    }

    fn of_raw(mode: u8) -> io::Result<Self> {
        match mode {
            1 => Ok(Self::Mode1),
            2 => Ok(Self::Mode2),
            _ => Err(bad("expected a Mode 1 or Mode 2 data sector")),
        }
    }
}

struct Image {
    file: File,
    format: Format,
    first: u64,
    blocks: u64,
}

#[derive(Clone, Copy)]
struct Extent {
    lba: u32,
    len: usize,
    dir: bool,
    linear: bool,
}

pub(super) struct Boot {
    image: Image,
    exe: Extent,
}

fn bad(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

fn open_file(path: &Path) -> io::Result<File> {
    if !path.metadata()?.is_file() {
        return Err(bad("disc input is not a regular file"));
    }
    File::open(path)
}

fn msf(time: &str) -> Option<u64> {
    let [m, s, f] = time
        .split(':')
        .map(str::parse::<u64>)
        .collect::<Result<Vec<_>, _>>()
        .ok()?
        .try_into()
        .ok()?;
    (m <= 99 && s < 60 && f < 75).then(|| (m * 60 + s) * 75 + f)
}

fn cue_file(line: &str) -> Option<&str> {
    let (path, encoding) = if let Some(quoted) = line.strip_prefix('"') {
        quoted.split_once('"')?
    } else {
        line.split_once(char::is_whitespace)?
    };
    (!path.is_empty() && !path.contains('\0') && encoding.trim() == "BINARY").then_some(path)
}

fn is_cue(path: &Path) -> bool {
    path.extension()
        .and_then(|s| s.to_str())
        .is_some_and(|s| s.eq_ignore_ascii_case("cue"))
}

fn cue_text(path: &Path) -> io::Result<String> {
    let mut text = String::new();
    open_file(path)?
        .take(MAX_CUE + 1)
        .read_to_string(&mut text)?;
    if text.len() as u64 > MAX_CUE {
        return Err(bad("CUE sheet is too large"));
    }
    Ok(text)
}

/// Hash the external source in full, including the exact CUE and every
/// referenced file in CUE order. Fixed-width track digests frame the tracks.
pub(super) fn content_sha(path: &Path) -> io::Result<String> {
    use relift_stage::hex;
    use sha2::{Digest as _, Sha256};
    fn sha256(data: &[u8]) -> [u8; 32] {
        Sha256::digest(data).into()
    }
    fn file_sha(path: &Path) -> io::Result<[u8; 32]> {
        let mut digest = Sha256Writer::default();
        relift_cache::copy_stream(open_file(path)?, &mut digest)?;
        Ok(digest.finish())
    }
    if !is_cue(path) {
        return file_sha(path).map(|sha| hex(&sha));
    }
    use std::io::Write as _;
    let text = cue_text(path)?;
    let mut digest = Sha256Writer::default();
    digest.write_all(b"relift-ps1-cue-v1")?;
    digest.write_all(&sha256(text.as_bytes()))?;
    for line in text.lines() {
        if let Some(("FILE", rest)) = line.trim().split_once(char::is_whitespace) {
            let name = cue_file(rest.trim()).ok_or_else(|| bad("invalid CUE BINARY FILE line"))?;
            let track = path.with_file_name(name);
            let sha = file_sha(&track)
                .map_err(|e| io::Error::new(e.kind(), format!("{}: {e}", track.display())))?;
            digest.write_all(&sha)?;
        }
    }
    Ok(hex(&digest.finish()))
}

fn cue(path: &Path, check_files: bool) -> io::Result<(PathBuf, Format, u64)> {
    let text = cue_text(path)?;
    let mut file = None;
    let mut mode = None;
    let mut boot = None;
    for line in text.lines() {
        let line = line.trim();
        let (word, rest) = line.split_once(char::is_whitespace).unwrap_or((line, ""));
        let rest = rest.trim();
        let mut fields = rest.split_ascii_whitespace();
        match word {
            "FILE" => {
                let name = cue_file(rest).ok_or_else(|| bad("invalid CUE BINARY FILE line"))?;
                let track = path.with_file_name(name);
                if check_files {
                    open_file(&track).map_err(|e| {
                        io::Error::new(
                            e.kind(),
                            format!("cannot open CUE track {}: {e}", track.display()),
                        )
                    })?;
                }
                if boot.is_none() {
                    if mode.is_some() {
                        break;
                    }
                    file = Some(track);
                }
            }
            _ if boot.is_some() => {}
            "TRACK" if mode.is_some() => break,
            "TRACK" => {
                let track = fields.next().and_then(|v| v.parse::<u8>().ok());
                mode = match (track, fields.next()) {
                    (Some(1), Some("MODE1/2352")) => Some(Format::Mode1),
                    (Some(1), Some("MODE2/2352")) => Some(Format::Mode2),
                    _ => return Err(bad("first CUE track must be MODE1/2352 or MODE2/2352")),
                };
            }
            "INDEX" => {
                if let Some(mode) = mode
                    && fields.next().and_then(|v| v.parse::<u8>().ok()) == Some(1)
                {
                    let first = fields
                        .next()
                        .and_then(msf)
                        .ok_or_else(|| bad("invalid CUE INDEX 01"))?;
                    let file = file
                        .take()
                        .ok_or_else(|| bad("first CUE track has no BINARY file"))?;
                    boot = Some((file, mode, first));
                    if !check_files {
                        break;
                    }
                }
            }
            _ => {}
        }
    }
    boot.ok_or_else(|| bad("first CUE track has no INDEX 01"))
}

impl Image {
    fn open(path: &Path, check_cue_files: bool) -> io::Result<Self> {
        let extension = path
            .extension()
            .and_then(|s| s.to_str())
            .unwrap_or_default();
        let (file, format, first) = if is_cue(path) {
            let (bin, format, first) = cue(path, check_cue_files)?;
            (open_file(&bin)?, format, first)
        } else if extension.eq_ignore_ascii_case("bin") {
            let mut file = open_file(path)?;
            let mut header = [0; 16];
            file.read_exact(&mut header)?;
            if header.get(..12) != Some(SYNC) {
                return Err(bad("expected a raw 2352-byte PlayStation BIN"));
            }
            (file, Format::of_raw(header[15])?, 0)
        } else if extension.eq_ignore_ascii_case("iso") {
            (open_file(path)?, Format::Iso, 0)
        } else {
            return Err(bad("expected a CUE, raw BIN or cooked ISO"));
        };
        let size = file.metadata()?.len();
        let stride = format.stride() as u64;
        if size % stride != 0 || size / stride <= first + 16 {
            return Err(bad("disc image is short or not made of whole sectors"));
        }
        Ok(Self {
            file,
            format,
            first,
            blocks: size / stride - first,
        })
    }

    fn block(&mut self, lba: u32) -> io::Result<[u8; BLOCK]> {
        if u64::from(lba) >= self.blocks {
            return Err(bad("disc sector outside the data track"));
        }
        self.file.seek(SeekFrom::Start(
            (self.first + u64::from(lba)) * self.format.stride() as u64,
        ))?;
        let mut payload = [0; BLOCK];
        let (len, mode) = match self.format {
            Format::Iso => (0, 0),
            Format::Mode1 => (16, 1),
            Format::Mode2 => (24, 2),
        };
        if len != 0 {
            let mut header = [0; 24];
            self.file.read_exact(&mut header[..len])?;
            if header.get(..12) != Some(SYNC)
                || header[15] != mode
                || (mode == 2 && (header[16..20] != header[20..24] || header[18] & 0x20 != 0))
            {
                return Err(bad("expected a Mode 1 or Mode 2 Form 1 data sector"));
            }
        }
        self.file.read_exact(&mut payload)?;
        Ok(payload)
    }

    fn primary(&mut self) -> io::Result<Extent> {
        for lba in 16..48 {
            let b = self.block(lba)?;
            if &b[1..7] != b"CD001\x01" || b[0] == 0xff {
                break;
            }
            if b[0] == 1 {
                let blocks = u64::from(both32(&b[80..88])?);
                if b[128..132] != [0, 8, 8, 0] || blocks > self.blocks || blocks <= u64::from(lba) {
                    return Err(bad("invalid ISO 9660 volume size or block size"));
                }
                self.blocks = blocks;
                let root = record(&b[156..])?.0;
                if !root.dir {
                    return Err(bad("invalid ISO 9660 root directory"));
                }
                return Ok(root);
            }
        }
        Err(bad("no ISO 9660 primary volume descriptor"))
    }

    fn find(&mut self, dir: Extent, name: &str) -> io::Result<Extent> {
        if !dir.dir || !dir.linear || dir.len == 0 || dir.len > MAX_DIR {
            return Err(bad("invalid or oversized ISO 9660 directory"));
        }
        let mut found = None;
        for offset in 0..dir.len.div_ceil(BLOCK) {
            let block = self.block(
                dir.lba
                    .checked_add(offset as u32)
                    .ok_or_else(|| bad("invalid directory sector"))?,
            )?;
            let mut b = &block[..(dir.len - offset * BLOCK).min(BLOCK)];
            while b.first().is_some_and(|&n| n != 0) {
                let (entry, id) = record(b)?;
                if name.as_bytes().eq_ignore_ascii_case(id) {
                    return Ok(entry);
                }
                if !name.contains(';')
                    && id
                        .split(|&c| c == b';')
                        .next()
                        .is_some_and(|stem| name.as_bytes().eq_ignore_ascii_case(stem))
                {
                    found.get_or_insert(entry);
                }
                b = &b[usize::from(b[0])..];
            }
        }
        found.ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::NotFound,
                format!("{name} not found in disc image"),
            )
        })
    }

    fn read(&mut self, entry: Extent, limit: usize) -> io::Result<Vec<u8>> {
        if entry.dir || !entry.linear || entry.len == 0 || entry.len > limit {
            return Err(bad("invalid or oversized ISO 9660 file"));
        }
        let mut data = Vec::with_capacity(entry.len);
        for offset in 0..entry.len.div_ceil(BLOCK) {
            let block = self.block(
                entry
                    .lba
                    .checked_add(offset as u32)
                    .ok_or_else(|| bad("invalid file sector"))?,
            )?;
            data.extend_from_slice(&block[..(entry.len - data.len()).min(BLOCK)]);
        }
        Ok(data)
    }
}

fn both32(bytes: &[u8]) -> io::Result<u32> {
    let le = u32::from_le_bytes(bytes[..4].try_into().unwrap());
    let be = u32::from_be_bytes(bytes[4..8].try_into().unwrap());
    if le == be {
        Ok(le)
    } else {
        Err(bad("inconsistent ISO 9660 extent"))
    }
}

fn record(b: &[u8]) -> io::Result<(Extent, &[u8])> {
    let record = b
        .first()
        .and_then(|&len| b.get(..usize::from(len)))
        .filter(|r| r.len() >= 34)
        .ok_or_else(|| bad("short ISO 9660 directory record"))?;
    let name = record
        .get(33..33 + usize::from(record[32]))
        .ok_or_else(|| bad("short ISO 9660 file identifier"))?;
    let lba = both32(&record[2..10])?
        .checked_add(u32::from(record[1]))
        .ok_or_else(|| bad("invalid ISO 9660 record LBA"))?;
    Ok((
        Extent {
            lba,
            len: both32(&record[10..18])? as usize,
            dir: record[25] & 2 != 0,
            linear: record[25] & 0x80 == 0 && record[26] == 0 && record[27] == 0,
        },
        name,
    ))
}

fn boot_name(cnf: &[u8]) -> io::Result<&str> {
    let cnf = str::from_utf8(cnf).map_err(|_| bad("SYSTEM.CNF is not text"))?;
    for line in cnf.trim_matches('\0').lines() {
        let Some((key, value)) = line.split_once('=') else {
            continue;
        };
        if key.trim().eq_ignore_ascii_case("BOOT") {
            let (device, name) = value
                .trim()
                .split_once(':')
                .ok_or_else(|| bad("BOOT in SYSTEM.CNF must name a CD-ROM file"))?;
            if device.eq_ignore_ascii_case("cdrom") {
                return Ok(name.trim().trim_start_matches(['/', '\\']));
            }
        }
    }
    Err(bad("no BOOT = cdrom: entry in SYSTEM.CNF"))
}

impl Boot {
    pub(super) fn open(path: &Path) -> io::Result<Self> {
        Self::open_image(path, true)
    }

    pub(super) fn is_input(path: &Path) -> bool {
        match Self::open_image(path, false) {
            Ok(_) => true,
            // Route a CUE with an absent data track to import for a named error.
            Err(e) if e.kind() == io::ErrorKind::NotFound && is_cue(path) => cue(path, false)
                .is_ok_and(|(file, _, _)| file.try_exists().is_ok_and(|exists| !exists)),
            Err(_) => false,
        }
    }

    fn open_image(path: &Path, check_cue_files: bool) -> io::Result<Self> {
        let mut image = Image::open(path, check_cue_files)?;
        let root = image.primary()?;
        let cnf = image.find(root, "SYSTEM.CNF")?;
        let cnf = image.read(cnf, MAX_CNF)?;
        let name = boot_name(&cnf)?;
        let mut exe = root;
        for (depth, part) in name.split(['/', '\\']).enumerate() {
            if depth >= 16 || matches!(part, "" | "." | "..") || part.contains('\0') {
                return Err(bad("invalid SYSTEM.CNF boot path"));
            }
            exe = image.find(exe, part)?;
        }
        if exe.dir || exe.len < super::HEADER || !image.block(exe.lba)?.starts_with(b"PS-X EXE") {
            return Err(bad("SYSTEM.CNF BOOT does not name a PS-EXE"));
        }
        Ok(Self { image, exe })
    }

    pub(super) fn read(mut self) -> io::Result<Vec<u8>> {
        self.image.read(self.exe, super::HEADER + super::RAM)
    }
}

/// A SHA-256 digest fed through [`io::Write`].
#[derive(Default)]
struct Sha256Writer(sha2::Sha256);

impl Sha256Writer {
    fn finish(self) -> [u8; 32] {
        sha2::Digest::finalize(self.0).into()
    }
}

impl io::Write for Sha256Writer {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        sha2::Digest::update(&mut self.0, b);
        Ok(b.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
