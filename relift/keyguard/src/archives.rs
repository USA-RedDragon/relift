use std::io::{self, Cursor, Read, Seek, SeekFrom};
use std::path::Path;

use crate::{Fingerprint, Scanned, at, list_files, scan_file};

const MAX_DEPTH: u8 = 16;
const NESTED_ZIP_LIMIT: u64 = 256 * 1024 * 1024;

pub(crate) enum Format {
    Plain,
    Zip,
    Tar,
    Zstd,
    Gzip,
    Xz,
    AppImage,
}

impl Format {
    pub(crate) fn detect(name: &str, prefix: &[u8]) -> Self {
        let name = name.to_ascii_lowercase();
        if name.ends_with(".appimage") || is_appimage(prefix) {
            Self::AppImage
        } else if name.ends_with(".apk") && prefix.starts_with(b"\x1f\x8b\x08") {
            Self::Gzip
        } else if name.ends_with(".apk")
            || name.ends_with(".ipa")
            || name.ends_with(".zip")
            || matches!(
                prefix.get(..4),
                Some(b"PK\x03\x04" | b"PK\x05\x06" | b"PK\x07\x08")
            )
        {
            Self::Zip
        } else if name.ends_with(".zst")
            || name.ends_with(".tzst")
            || prefix.starts_with(b"\x28\xb5\x2f\xfd")
        {
            Self::Zstd
        } else if name.ends_with(".gz")
            || name.ends_with(".tgz")
            || prefix.starts_with(b"\x1f\x8b\x08")
        {
            Self::Gzip
        } else if name.ends_with(".xz")
            || name.ends_with(".txz")
            || prefix.starts_with(b"\xfd7zXZ\0")
        {
            Self::Xz
        } else if name.ends_with(".tar") || prefix.get(257..262) == Some(b"ustar") {
            Self::Tar
        } else {
            Self::Plain
        }
    }
}

pub(crate) fn prefix(reader: &mut dyn Read) -> io::Result<Vec<u8>> {
    let mut prefix = Vec::with_capacity(512);
    reader.take(512).read_to_end(&mut prefix)?;
    Ok(prefix)
}

fn next_level(depth: u8) -> io::Result<u8> {
    if depth >= MAX_DEPTH {
        return Err(io::Error::other("archive nesting limit exceeded"));
    }
    Ok(depth + 1)
}

fn uncompressed_name(name: &str) -> String {
    let name = name.to_ascii_lowercase();
    // Alpine APK v2 joins gzip-compressed tar segments, unlike Android's ZIP.
    if name.ends_with(".tgz")
        || name.ends_with(".tzst")
        || name.ends_with(".apk")
        || name.ends_with(".txz")
    {
        return "payload.tar".into();
    }
    name.strip_suffix(".gz")
        .or_else(|| name.strip_suffix(".xz"))
        .or_else(|| name.strip_suffix(".zst"))
        .unwrap_or(&name)
        .to_owned()
}

pub(crate) fn contents(
    format: Format,
    name: &str,
    label: &str,
    reader: impl Read + Seek,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    let depth = next_level(depth)?;
    match format {
        Format::Xz => xz(reader, name, label, fingerprints, depth),
        Format::Zip => zip(reader, label, fingerprints, depth),
        Format::Tar => tar(reader, label, fingerprints, depth),
        Format::Zstd => stream(
            &mut zstd::stream::read::Decoder::new(reader)?,
            &uncompressed_name(name),
            label,
            fingerprints,
            depth,
        ),
        Format::Gzip => stream(
            &mut flate2::read::MultiGzDecoder::new(reader),
            &uncompressed_name(name),
            label,
            fingerprints,
            depth,
        ),
        Format::Plain | Format::AppImage => unreachable!(),
    }
}

fn xz(
    mut reader: impl Read,
    name: &str,
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    use std::process::Stdio;
    let mut input = tempfile::tempfile()?;
    let mut buffer = [0; 8192];
    loop {
        let n = reader.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        io::Write::write_all(&mut input, &buffer[..n])?;
    }
    input.rewind()?;
    let mut child = relift_proc::command("xz")
        .env_remove("XZ_DEFAULTS")
        .env_remove("XZ_OPT")
        .args(["--decompress", "--stdout", "--format=xz", "--threads=1"])
        .stdin(input)
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| at(label, format!("XZ needs xz: {e}")))?;
    let result = stream(
        &mut child.stdout.take().unwrap(),
        &uncompressed_name(name),
        label,
        fingerprints,
        depth,
    );
    let status = child.wait()?;
    let bytes = result?;
    if !status.success() {
        return Err(at(label, "xz decompression failed"));
    }
    Ok(bytes)
}

fn stream(
    reader: &mut dyn Read,
    name: &str,
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    let prefix = prefix(reader)?;
    let format = Format::detect(name, &prefix);
    let mut reader = Scanned::new(Cursor::new(prefix).chain(reader), label, fingerprints);
    let extra = match format {
        Format::Xz => xz(&mut reader, name, label, fingerprints, next_level(depth)?)?,
        Format::Plain => 0,
        Format::Tar => tar(&mut reader, label, fingerprints, next_level(depth)?)?,
        Format::Zstd => stream(
            &mut zstd::stream::read::Decoder::new(&mut reader)?,
            &uncompressed_name(name),
            label,
            fingerprints,
            next_level(depth)?,
        )?,
        Format::Gzip => stream(
            &mut flate2::read::MultiGzDecoder::new(&mut reader),
            &uncompressed_name(name),
            label,
            fingerprints,
            next_level(depth)?,
        )?,
        Format::Zip => {
            // ZIP's central directory is at the end; only nested ZIPs need buffering.
            let mut bytes = Vec::new();
            reader
                .by_ref()
                .take(NESTED_ZIP_LIMIT + 1)
                .read_to_end(&mut bytes)?;
            if bytes.len() as u64 > NESTED_ZIP_LIMIT {
                return Err(at(label, "nested ZIP exceeds the size limit"));
            }
            zip(Cursor::new(bytes), label, fingerprints, next_level(depth)?)?
        }
        Format::AppImage => return Err(at(label, "nested AppImage must be a filesystem file")),
    };
    Ok(extra + reader.finish()?)
}

fn zip(
    reader: impl Read + Seek,
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    let mut zip = zip::ZipArchive::new(reader).map_err(|e| at(label, e))?;
    let unique = zip.len();
    let directory = zip.central_directory_start();
    let mut bytes = 0;
    for i in 0..unique {
        let mut entry = zip.by_index(i).map_err(|e| at(label, e))?;
        let name = entry.name().map_err(|e| at(label, e))?.into_owned();
        bytes += stream(
            &mut entry,
            &name,
            &format!("{label}!{name}"),
            fingerprints,
            depth,
        )?;
    }
    check_zip_count(zip.into_inner(), directory, unique).map_err(|e| at(label, e))?;
    Ok(bytes)
}

fn check_zip_count(mut reader: impl Read + Seek, directory: u64, unique: usize) -> io::Result<()> {
    // ZipArchive exposes only the last member of each name. Refuse archives with hidden members.
    reader.seek(SeekFrom::Start(directory))?;
    let mut header = [0u8; 46];
    for _ in 0..unique {
        reader.read_exact(&mut header)?;
        if header[..4] != *b"PK\x01\x02" {
            return Err(io::Error::other("invalid ZIP central directory"));
        }
        let variable = header[28..34]
            .as_chunks::<2>()
            .0
            .iter()
            .map(|word| i64::from(u16::from_le_bytes(*word)))
            .sum();
        reader.seek(SeekFrom::Current(variable))?;
    }
    reader.read_exact(&mut header[..4])?;
    if header[..4] == *b"PK\x01\x02" {
        return Err(io::Error::other("duplicate ZIP member name"));
    }
    Ok(())
}

fn tar(reader: impl Read, label: &str, fingerprints: &[Fingerprint], depth: u8) -> io::Result<u64> {
    tar_members(reader, label, fingerprints, depth, false)
}

fn tar_members(
    reader: impl Read,
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
    pinned_zstd: bool,
) -> io::Result<u64> {
    let mut tar = tar::Archive::new(reader);
    tar.set_ignore_zeros(true);
    let mut bytes = 0;
    for entry in tar.entries()? {
        let mut entry = entry.map_err(|e| at(label, e))?;
        if entry.header().entry_type().is_file() {
            let name = entry.path()?.into_owned();
            let member = name.to_string_lossy();
            let location = format!("{label}!{member}");
            if member == "./source/zstd-1.5.6.tar.gz" && entry.size() == 2_425_452 {
                let mut source = Vec::new();
                entry.read_to_end(&mut source)?;
                bytes += zstd_source(&source, &location, fingerprints, depth)?;
                continue;
            }
            if pinned_zstd && let Some((size, digest, format)) = error_vector(&member) {
                next_level(depth)?;
                if entry.size() != size {
                    return Err(at(&location, "unexpected zstd vector length"));
                }
                let mut data = Vec::new();
                entry.read_to_end(&mut data)?;
                bytes += scan_vector(&data, digest, &location, fingerprints, format)?;
                continue;
            }
            bytes += stream(&mut entry, &member, &location, fingerprints, depth)?;
        }
    }
    Ok(bytes)
}

fn sha256(data: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    use std::fmt::Write;
    let mut hex = String::with_capacity(64);
    for byte in Sha256::digest(data) {
        write!(hex, "{byte:02x}").unwrap();
    }
    hex
}

/// Source pin from relift/licenses/appimage-runtime/manifest.json. Only direct
/// members of this authenticated tar may be upstream negative decoder tests.
fn zstd_source(
    source: &[u8],
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    let raw = crate::scan_bytes(source, label, fingerprints)?;
    if sha256(source) != "30f35f71c1203369dc979ecde0400ffea93c27391bfd2ac5a9715d2173d92ff7" {
        return Err(at(label, "wrong zstd source digest"));
    }
    let decoder = flate2::read::MultiGzDecoder::new(source);
    let mut decoded = Scanned::new(decoder, label, fingerprints);
    let extra = tar_members(
        &mut decoded,
        label,
        fingerprints,
        next_level(next_level(depth)?)?,
        true,
    )?;
    Ok(raw + extra + decoded.finish()?)
}

fn error_vector(name: &str) -> Option<(u64, &'static str, Format)> {
    match name.strip_prefix("zstd-1.5.6/tests/")? {
        "gzip/hufts-segv.gz" => Some((
            425,
            "f17d507a54c6816698890022e7684ac8800a417959e1a243ce296a29659a291d",
            Format::Gzip,
        )),
        "golden-decompression-errors/off0.bin.zst" => Some((
            17,
            "144e2f029389c67c361bd3879ac142671592802f01f805a6c0c2b3e564d8022c",
            Format::Zstd,
        )),
        "golden-decompression-errors/zeroSeq_extraneous.zst" => Some((
            27,
            "85d7b2010abde2ff96ab8e6798b422d3cb78f8dd2108f83dbdd488da7056a6db",
            Format::Zstd,
        )),
        _ => None,
    }
}

fn scan_vector(
    data: &[u8],
    digest: &str,
    label: &str,
    fingerprints: &[Fingerprint],
    format: Format,
) -> io::Result<u64> {
    let raw = crate::scan_bytes(data, label, fingerprints)?;
    if sha256(data) != digest {
        return Err(at(label, "wrong zstd vector digest"));
    }
    let (decoder, expected): (Box<dyn Read + '_>, _) = match format {
        Format::Gzip => (
            Box::new(flate2::read::MultiGzDecoder::new(data)),
            "corrupt deflate stream",
        ),
        Format::Zstd => (
            Box::new(zstd::stream::read::Decoder::new(data)?),
            "Data corruption detected",
        ),
        _ => unreachable!(),
    };
    let mut decoded = Scanned::new(decoder, label, fingerprints);
    let mut buffer = [0; 8192];
    loop {
        match decoded.read(&mut buffer) {
            Err(e) if e.to_string() == expected => return Ok(raw + decoded.bytes),
            Err(e) => return Err(at(label, e)),
            Ok(0) => return Err(at(label, "expected invalid zstd test vector")),
            Ok(_) => (),
        }
    }
}

fn is_appimage(prefix: &[u8]) -> bool {
    prefix.starts_with(b"\x7fELF") && prefix.get(8..11) == Some(b"AI\x02")
}

fn appimage_offset(header: &[u8]) -> Option<u64> {
    if header.len() < 64 || !is_appimage(header) || header[5] != 1 {
        return None;
    }
    // Type 2 AppImages put SquashFS immediately after the little-endian ELF section table.
    let (offset, size_at) = match header[4] {
        1 => (
            u32::from_le_bytes(header[32..36].try_into().ok()?) as u64,
            46,
        ),
        2 => (u64::from_le_bytes(header[40..48].try_into().ok()?), 58),
        _ => return None,
    };
    let size = u16::from_le_bytes(header[size_at..size_at + 2].try_into().ok()?);
    let count = u16::from_le_bytes(header[size_at + 2..size_at + 4].try_into().ok()?);
    if offset == 0 || count == 0 || size == 0 {
        return None;
    }
    offset.checked_add(u64::from(size) * u64::from(count))
}

pub(crate) fn appimage(
    path: &Path,
    header: &[u8],
    label: &str,
    fingerprints: &[Fingerprint],
    depth: u8,
) -> io::Result<u64> {
    let depth = next_level(depth)?;
    let offset =
        appimage_offset(header).ok_or_else(|| at(label, "invalid Type 2 AppImage header"))?;
    // Standalone relinking stubs end exactly where SquashFS would start. scan_file
    // still scans the entire ELF; even a single trailing byte requires extraction.
    if matches!(
        path.file_name().and_then(|s| s.to_str()),
        Some("runtime-x86_64" | "runtime-aarch64")
    ) && path.metadata()?.len() == offset
    {
        return Ok(0);
    }
    let temp = tempfile::Builder::new()
        .prefix("relift-keyguard-")
        .tempdir()?;
    let payload = temp.path().join("payload");
    let status = relift_proc::command("unsquashfs")
        .args([
            "-no-progress",
            "-no-xattrs",
            "-strict-errors",
            "-processors",
            "1",
            "-offset",
        ])
        .arg(offset.to_string())
        .arg("-dest")
        .arg(&payload)
        .arg(path.canonicalize()?)
        .output()
        .map_err(|e| at(label, format!("AppImage needs unsquashfs: {e}")))?;
    if !status.status.success() {
        return Err(at(
            label,
            format!(
                "unsquashfs failed: {}",
                String::from_utf8_lossy(&status.stderr)
            ),
        ));
    }
    let mut files = Vec::new();
    list_files(&payload, &mut files, false)?;
    files
        .iter()
        .map(|file| {
            let name = file.strip_prefix(&payload).unwrap().display();
            scan_file(file, &format!("{label}!{name}"), fingerprints, depth)
        })
        .sum()
}
#[cfg(test)]
mod vector_tests {
    use super::*;

    #[test]
    fn verified_source_still_requires_exact_vector_and_scans_it() {
        let name = "zstd-1.5.6/tests/golden-decompression-errors/off0.bin.zst";
        let mut bytes = [
            40, 181, 47, 253, 0, 0, 69, 0, 0, 8, 0, 2, 0, 47, 67, 11, 174,
        ];
        let check = |path: &str, bytes: &[u8], fingerprints: &[Fingerprint]| {
            let tar = crate::tests::tar_fixture(path, bytes);
            tar_members(tar.as_slice(), "source", fingerprints, 1, true)
        };
        assert_eq!(check(name, &bytes, &[]).unwrap(), 17);
        assert!(check("moved/off0.bin.zst", &bytes, &[]).is_err());
        assert!(check(name, &bytes[..16], &[]).is_err());
        bytes[16] ^= 1;
        assert!(
            check(name, &bytes, &[])
                .unwrap_err()
                .to_string()
                .contains("digest")
        );
        bytes[..16].copy_from_slice(crate::tests::SAMPLE);
        let error = check(name, &bytes, &[crate::tests::sample_fingerprint()]).unwrap_err();
        assert!(error.to_string().contains("byte 0"));
    }
}
