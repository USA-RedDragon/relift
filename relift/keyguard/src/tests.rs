use super::*;
use sha2::{Digest, Sha256};
use std::io::{Cursor, Write};

pub(super) const SAMPLE: &[u8; 16] = b"not-a-secret-key";

pub(super) fn sample_fingerprint() -> Fingerprint {
    let digest = Sha256::digest(SAMPLE);
    std::array::from_fn(|i| u32::from_be_bytes(digest.as_chunks::<4>().0[i]))
}

fn with_file<T>(name: &str, bytes: &[u8], run: impl FnOnce(&Path) -> T) -> T {
    let work = tempfile::tempdir().unwrap();
    let path = work.path().join(name);
    relift_cache::write_if_changed(&path, bytes).unwrap();
    run(work.path())
}

fn rejects(name: &str, bytes: &[u8], location: &str, offset: usize) {
    with_file(name, bytes, |work| {
        let clean = scan_paths(&[work], &[]);
        assert!(clean.is_ok(), "{clean:?}");
        let error = scan_paths(&[work], &[sample_fingerprint()])
            .expect_err("the scanner missed the synthetic fingerprint");
        assert!(error.to_string().contains(location), "{error}");
        assert!(
            error.to_string().contains(&format!("byte {offset}")),
            "{error}"
        );
    });
}

fn fixture() -> Vec<u8> {
    let mut bytes = vec![0u8; 65531];
    bytes.extend_from_slice(SAMPLE);
    bytes
}

#[test]
fn finds_unaligned_window_across_a_read_boundary() {
    rejects("plain.bin", &fixture(), "plain.bin", 65531);
}

#[test]
fn checks_every_wii_fingerprint_slot_at_the_end_of_a_cli_image() {
    let mut image = b"synthetic CLI".to_vec();
    let offset = image.len();
    image.extend_from_slice(SAMPLE);
    with_file("relift", &image, |work| {
        scan_paths(&[work], &WII_FINGERPRINTS).unwrap();
        for slot in 0..WII_FINGERPRINTS.len() {
            let mut fingerprints = WII_FINGERPRINTS;
            fingerprints[slot] = sample_fingerprint();
            let error =
                scan_paths(&[work], &fingerprints).expect_err("missed the planted CLI fixture");
            assert!(error.to_string().contains(&format!(
                "relift: forbidden Wii common-key fingerprint at byte {offset}"
            )));
        }
    });
}

fn runtime_stub() -> Vec<u8> {
    let mut elf = vec![0; 256];
    elf[..6].copy_from_slice(b"\x7fELF\x02\x01");
    elf[8..11].copy_from_slice(b"AI\x02");
    elf[40..48].copy_from_slice(&192u64.to_le_bytes());
    elf[58..60].copy_from_slice(&64u16.to_le_bytes());
    elf[60..62].copy_from_slice(&1u16.to_le_bytes());
    elf
}

#[test]
fn scans_standalone_runtime_but_requires_payload_for_appimages() {
    let mut stub = runtime_stub();
    stub[128..144].copy_from_slice(SAMPLE);
    rejects("runtime-x86_64", &stub, "runtime-x86_64", 128);
    for (name, bytes) in [
        ("broken.AppImage", stub.clone()),
        ("runtime-aarch64", stub[..255].to_vec()),
        ("runtime-x86_64", [stub.as_slice(), b"bad payload"].concat()),
    ] {
        with_file(name, &bytes, |work| {
            assert!(scan_paths(&[work], &[]).is_err(), "accepted {name}");
        });
    }
}

fn zip_fixture(name: &str, bytes: &[u8]) -> Vec<u8> {
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    let options = zip::write::SimpleFileOptions::default()
        .compression_method(zip::CompressionMethod::Deflated);
    zip.start_file(name, options).unwrap();
    zip.write_all(bytes).unwrap();
    zip.finish().unwrap().into_inner()
}

#[test]
fn finds_window_inside_a_deflated_zip() {
    rejects(
        "package.apk",
        &zip_fixture("payload.bin", &fixture()),
        "package.apk!payload.bin",
        65531,
    );
}

pub(super) fn tar_fixture(name: &str, bytes: &[u8]) -> Vec<u8> {
    let mut tar = tar::Builder::new(Vec::new());
    let mut header = tar::Header::new_ustar();
    header.set_size(bytes.len() as u64);
    header.set_mode(0o644);
    tar.append_data(&mut header, name, bytes).unwrap();
    tar.into_inner().unwrap()
}

fn gzip(bytes: &[u8]) -> Vec<u8> {
    let mut encoder = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
    encoder.write_all(bytes).unwrap();
    encoder.finish().unwrap()
}

#[test]
fn scans_concatenated_alpine_apk_members_inside_the_kit() {
    let mut apk = gzip(&tar_fixture(".PKGINFO", b"metadata"));
    apk.extend(gzip(&tar_fixture(
        "lib/data.zip",
        &zip_fixture("data", SAMPLE),
    )));
    rejects(
        "kit.tar",
        &tar_fixture("apks/pkg.apk", &apk),
        "apks/pkg.apk!lib/data.zip!data",
        0,
    );
    for broken in [gzip(b"not tar"), apk[..apk.len() - 1].to_vec()] {
        with_file("bad.apk", &broken, |work| {
            assert!(scan_paths(&[work], &[]).is_err());
        });
    }
}

#[test]
fn finds_window_inside_a_tar() {
    rejects(
        "package.tar",
        &tar_fixture("payload.bin", &fixture()),
        "package.tar!payload.bin",
        65531,
    );
}

#[test]
fn scans_nested_xz_source_and_checks_its_trailer() {
    let source = tar_fixture("file", &fixture());
    let mut input = tempfile::tempfile().unwrap();
    input.write_all(&source).unwrap();
    input.rewind().unwrap();
    let output = relift_proc::command("xz")
        .args(["-c", "-T1"])
        .stdin(input)
        .output()
        .unwrap();
    assert!(output.status.success());
    let mut xz = output.stdout;
    rejects(
        "kit.tar",
        &tar_fixture("source.tar.xz", &xz),
        "kit.tar!source.tar.xz",
        512 + 65531,
    );
    xz.pop();
    with_file("source.tar.xz", &xz, |work| {
        assert!(scan_paths(&[work], &[]).is_err());
    });
}

#[test]
fn rejects_unpinned_or_changed_zstd_error_vectors() {
    let path = "zstd-1.5.6/tests/golden-decompression-errors/off0.bin.zst";
    let vector = [
        40, 181, 47, 253, 0, 0, 69, 0, 0, 8, 0, 2, 0, 47, 67, 11, 174,
    ];
    let mut changed = vector;
    changed[16] ^= 1;
    for (name, bytes) in [
        (path, &vector[..]),
        (path, &changed),
        ("elsewhere.zst", &vector),
        ("other.zst", b"broken"),
    ] {
        let source = gzip(&tar_fixture(name, bytes));
        let kit = tar_fixture("./source/zstd-1.5.6.tar.gz", &source);
        with_file("kit.tar", &kit, |work| {
            assert!(scan_paths(&[work], &[]).is_err(), "accepted {name}");
        });
    }
}

#[test]
fn finds_window_inside_a_zstd_tar() {
    let bytes =
        zstd::stream::encode_all(tar_fixture("payload.bin", &fixture()).as_slice(), 3).unwrap();
    rejects("package.tar.zst", &bytes, "package.tar.zst", 512 + 65531);
}

#[test]
fn finds_window_inside_a_zip_in_a_tar() {
    let bytes = tar_fixture("inner.zip", &zip_fixture("payload.bin", &fixture()));
    rejects(
        "package.tar",
        &bytes,
        "package.tar!inner.zip!payload.bin",
        65531,
    );
}

#[test]
fn rejects_zip_members_hidden_by_duplicate_names() {
    let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
    let options = zip::write::SimpleFileOptions::default();
    zip.start_file("data1", options).unwrap();
    zip.start_file("data2", options).unwrap();
    let mut bytes = zip.finish().unwrap().into_inner();
    let names = (0..bytes.len() - 5)
        .filter(|&i| &bytes[i..i + 5] == b"data2")
        .collect::<Vec<_>>();
    assert_eq!(names.len(), 2);
    for offset in names {
        bytes[offset..offset + 5].copy_from_slice(b"data1");
    }
    with_file("duplicate.zip", &bytes, |work| {
        let error = scan_paths(&[work], &[]).expect_err("duplicate ZIP names hid a member");
        assert!(
            error.to_string().contains("duplicate ZIP member name"),
            "{error}"
        );
    });
}

#[test]
fn fails_on_an_unreadable_archive() {
    with_file("broken.apk", b"not in ZIP format", |work| {
        let error = scan_paths(&[work], &[]).expect_err("invalid APK was treated as a plain file");
        assert!(error.to_string().contains("broken.apk"), "{error}");
    });
}
