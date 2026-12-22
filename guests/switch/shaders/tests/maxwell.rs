//! SM53 (Switch 1) scans over crafted files: programs found by their NVN
//! code header in raw files, Yaz0 streams, SARC members, zstd frames and
//! UnityFS bundles, stored as SPH and code.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use relift_switch_shaders::carve::Kind;
use relift_switch_shaders::{Arch, DirSource, Options, maxwell, sarc, scan, unity, yaz0};

const EXIT: u64 = 0xe300_0000_0007_000f;
const NOP: u64 = 0x50b0_0000_0007_0f00;
const MOV32I: u64 = 0x0100_0000_0007_0000;

/// A program: code header, SPH (stage 1 to 5, or none for 0), then
/// `bundles` bundles of MOV32I with `seed` as the immediate, the last
/// ending in EXIT.
fn program(stage: u32, seed: u32, bundles: usize) -> Vec<u8> {
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30, 0);
    if stage != 0 {
        let kind = if stage == 5 { 2 } else { 1 };
        b.extend((kind | 3 << 5 | stage << 10).to_le_bytes());
        b.resize(0x30 + 0x50, 0);
    }
    for k in 0..bundles {
        b.extend(0u64.to_le_bytes());
        let mov = MOV32I | (u64::from(seed) << 20);
        let last = if k + 1 == bundles { EXIT } else { mov };
        for w in [mov, NOP, last] {
            b.extend(w.to_le_bytes());
        }
    }
    b
}

/// The bytes a scan stores for `p`: everything after the code header.
fn stored(p: &[u8]) -> Vec<u8> {
    p[0x30..].to_vec()
}

fn sha(b: &[u8]) -> String {
    relift_switch_formats::hex(&relift_switch_formats::sha256(b))
}

/// A Yaz0 stream of `b`: literals only, then one back reference that
/// repeats the last `len` bytes once (when `b` is long enough).
fn yaz0_of(b: &[u8]) -> Vec<u8> {
    let mut out = b"Yaz0".to_vec();
    out.extend((b.len() as u32).to_be_bytes());
    out.resize(16, 0);
    for chunk in b.chunks(8) {
        out.push(0xffu8 << (8 - chunk.len()));
        out.extend(chunk);
    }
    out
}

/// `data` LZMA-compressed as a UnityFS block holds it: the property bytes
/// and the stream, no size field.
fn lzma(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let opts = lzma_rs::compress::Options {
        unpacked_size: lzma_rs::compress::UnpackedSize::SkipWritingToHeader,
    };
    lzma_rs::lzma_compress_with_options(&mut &data[..], &mut out, &opts).expect("compresses");
    out
}

/// A UnityFS bundle (format 6, block table after the header) of one LZ4
/// block holding `data`.
fn unityfs(data: &[u8]) -> Vec<u8> {
    bundle(data, 2, lz4_flex::block::compress(data))
}

/// A UnityFS bundle of one block of compression `kind` with the bytes
/// `block` that decompress to `data`.
fn bundle(data: &[u8], kind: u16, block: Vec<u8>) -> Vec<u8> {
    let mut table = vec![0u8; 16];
    table.extend(1u32.to_be_bytes());
    table.extend((data.len() as u32).to_be_bytes());
    table.extend((block.len() as u32).to_be_bytes());
    table.extend(kind.to_be_bytes());
    let mut b = b"UnityFS\0".to_vec();
    b.extend(6u32.to_be_bytes());
    b.extend(b"5.x.x\0");
    b.extend(b"2019.4\0");
    b.extend(0u64.to_be_bytes());
    b.extend((table.len() as u32).to_be_bytes());
    b.extend((table.len() as u32).to_be_bytes());
    b.extend(0u32.to_be_bytes());
    b.extend(&table);
    b.extend(block);
    b
}

fn zstd(b: &[u8]) -> Vec<u8> {
    zstd::bulk::compress(b, 3).expect("compresses")
}

struct Scratch(PathBuf);

impl Drop for Scratch {
    fn drop(&mut self) {
        if !std::thread::panicking() {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }
}

fn scratch(name: &str) -> Scratch {
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("maxwell-{name}"));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("the scratch dir is creatable");
    Scratch(dir)
}

fn put(root: &Path, files: &[(&str, Vec<u8>)]) {
    for (p, b) in files {
        let path = root.join(p);
        std::fs::create_dir_all(path.parent().expect("a parent")).expect("a dir");
        relift_cache::write_if_changed(&path, b).expect("the fixture is writable");
    }
}

#[test]
fn yaz0_decodes_literals_and_back_references() {
    let mut s = b"Yaz0".to_vec();
    s.extend(10u32.to_be_bytes());
    s.resize(16, 0);
    s.push(0b1110_0000);
    s.extend(b"abc");
    s.extend([0x50, 0x02]);
    assert_eq!(yaz0::decode(&s).expect("decodes"), b"abcabcabca");
    let mut long = b"Yaz0".to_vec();
    long.extend(21u32.to_be_bytes());
    long.resize(16, 0);
    long.push(0b1000_0000);
    long.push(b'z');
    long.extend([0x00, 0x00, 0x02]);
    assert_eq!(yaz0::decode(&long).expect("decodes"), vec![b'z'; 21]);
    assert!(yaz0::decode(&s[..s.len() - 1]).is_err());
    let mut before = b"Yaz0".to_vec();
    before.extend(4u32.to_be_bytes());
    before.resize(16, 0);
    before.extend([0x00, 0x20, 0x05]);
    assert!(yaz0::decode(&before).is_err());
}

#[test]
fn unityfs_joins_its_blocks() {
    let data: Vec<u8> = (0..5000u32).map(|i| (i % 7) as u8).collect();
    assert_eq!(unity::data(&unityfs(&data)).expect("reads"), data);
    let packed = bundle(&data, 1, lzma(&data));
    assert_eq!(unity::data(&packed).expect("reads LZMA"), data);
    let mut cut = bundle(&data, 1, lzma(&data));
    cut.truncate(cut.len() - 8);
    assert!(unity::data(&cut).is_err());
}

/// The Shader object fields that hold `segs` (one platform per segment
/// list): the platform list, offsets, compressed and decompressed lengths
/// (`nested` as from Unity 2021, else one value per platform) and the
/// blob.
fn shader_fields(segs: &[Vec<Vec<u8>>], nested: bool) -> Vec<u8> {
    let n = segs.len() as u32;
    let mut blob = Vec::new();
    let (mut offs, mut clens, mut dlens) = (Vec::new(), Vec::new(), Vec::new());
    for platform in segs {
        let (mut o, mut c, mut d) = (Vec::new(), Vec::new(), Vec::new());
        for s in platform {
            let z = lz4_flex::block::compress(s);
            o.push(blob.len() as u32);
            c.push(z.len() as u32);
            d.push(s.len() as u32);
            blob.extend(z);
        }
        offs.push(o);
        clens.push(c);
        dlens.push(d);
    }
    let mut b = n.to_le_bytes().to_vec();
    for k in 0..n {
        b.extend((19 + k).to_le_bytes());
    }
    for arr in [&offs, &clens, &dlens] {
        b.extend(n.to_le_bytes());
        for v in arr.iter() {
            if nested {
                b.extend((v.len() as u32).to_le_bytes());
                for x in v {
                    b.extend(x.to_le_bytes());
                }
            } else {
                b.extend(v[0].to_le_bytes());
            }
        }
    }
    b.extend((blob.len() as u32).to_le_bytes());
    b.extend(blob);
    b
}

#[test]
fn shader_probe_rejects_repeated_ranges() {
    let mut fields = shader_fields(&[vec![vec![42; 4096], vec![42; 4096]]], true);
    fields[20..24].copy_from_slice(&0u32.to_le_bytes());
    assert!(unity::shader_blobs(&fields).next().is_none());
}

#[test]
fn shader_blobs_are_found_by_their_fields() {
    let (a, b2, c) = (program(1, 11, 2), program(5, 12, 1), program(5, 13, 3));
    let mut file = vec![0x5a; 37];
    file.extend(shader_fields(&[vec![a.clone()], vec![b2.clone()]], false));
    file.extend([1, 0, 0, 0, 9, 9]);
    file.extend(shader_fields(&[vec![c.clone(), b2.clone()]], true));
    let got: Vec<Vec<u8>> = unity::shader_blobs(&file).map(|(_, s)| s).collect();
    assert_eq!(got, vec![a, b2.clone(), c, b2]);
    let mut wrong = shader_fields(&[vec![program(1, 14, 1)]], false);
    wrong[28] += 1;
    assert!(
        unity::shader_blobs(&wrong).next().is_none(),
        "a segment that decompresses to another length is not a blob"
    );
}

#[test]
fn carve_takes_sph_and_reachable_code() {
    let vs = program(1, 1, 2);
    let cs = program(0, 2, 1);
    let mut b = vec![0xaa; 40];
    b.extend(&vs);
    b.extend([0xbb; 24]);
    b.extend(&cs);
    let (found, errors) = maxwell::carve(&b);
    assert!(errors.is_empty(), "{errors:?}");
    assert_eq!(found.len(), 2);
    assert_eq!(
        (found[0].at, found[0].kind, found[0].stage, found[0].sph),
        (40, Kind::Graphics, 1, 0x50)
    );
    assert_eq!(found[0].bytes, stored(&vs));
    assert_eq!(
        (found[1].kind, found[1].stage, found[1].sph),
        (Kind::Compute, 0, 0)
    );
    assert_eq!(found[1].bytes, stored(&cs));
}

#[test]
fn a_header_that_starts_no_program_is_reported() {
    let mut b = 0x1234_5678u32.to_le_bytes().to_vec();
    b.resize(0x30 + 0x50 + 32, 0);
    let (found, errors) = maxwell::carve(&b);
    assert!(found.is_empty());
    assert_eq!(errors.len(), 1);
}

#[test]
fn a_bnsh_slot_pairs_the_vertex_code_with_its_capture_layout() {
    let root = scratch("bnsh-xfb");
    let p = program(1, 1, 1);
    let mut b = vec![0u8; 0x1000];
    b.extend(&p);
    b[..4].copy_from_slice(b"BNSH");
    let size = b.len() as u32;
    for (at, value) in [
        (0x1c, size),
        (0x68, 0x100),
        (0x70, 0x1000),
        (0x78, p.len() as u32),
        (0x7c, 0x880),
        (0x100, 0x9876_1234),
        (0x1dc, 32),
        (0x5dc, 4),
        (0x7dc, 16),
        (0x7e8, 1),
        (0x7ec, 1),
    ] {
        b[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }
    put(
        &root.0.join("tree"),
        &[("romfs/embedded", [&[0u8; 3][..], &b].concat())],
    );
    let r = scan(
        &DirSource::new(&root.0.join("tree")),
        &root.0.join("out"),
        &Options {
            arch: Arch::Sm53,
            jobs: 1,
            cache: None,
            package: None,
        },
    )
    .expect("scans");
    assert_eq!(
        r.xfb_json(),
        serde_json::json!([{"program":sha(&stored(&p)),"raw":false,"buffers":[{"attr":[32],"first":[0],"ncomp":[4],"stride":16,"stream":0}]}])
    );
}

#[test]
fn an_sm53_scan_finds_programs_in_every_container() {
    let root = scratch("containers");
    let (p1, p2, p3, p4, p5, p6) = (
        program(1, 1, 1),
        program(5, 2, 3),
        program(1, 3, 2),
        program(5, 4, 1),
        program(4, 5, 1),
        program(0, 6, 2),
    );
    let p7 = program(1, 7, 4);
    let p8 = program(5, 8, 2);
    let p9 = program(1, 9, 3);
    let mut raw = vec![0x11; 100];
    raw.extend(&p1);
    let mut bea = b"SCNE".to_vec();
    bea.resize(0x40, 0);
    bea.extend(zstd(&p7));
    bea.extend([0x28, 0xb5, 0x2f, 0xfd, 0xff, 0xff]);
    let archive = sarc::build(&[("a/b.bin", &yaz0_of(&p3)), ("a/c.txt", b"hello")]);
    put(
        &root.0.join("tree"),
        &[
            ("romfs/Shader/raw.dat", raw),
            ("romfs/Model/m.szs", yaz0_of(&[&p2[..], &p6[..]].concat())),
            ("romfs/Pack/x.pack", yaz0_of(&archive)),
            ("romfs/Data/z.zs", zstd(&p4)),
            ("romfs/Pack/e.bea", bea),
            (
                "romfs/Data/bundle",
                unityfs(&[vec![0; 33], p5.clone()].concat()),
            ),
            (
                "romfs/Data/shaders.assets",
                shader_fields(&[vec![p9.clone()]], true),
            ),
            ("romfs/Data/lzma", {
                let d = [vec![7; 20], p8.clone()].concat();
                bundle(&d, 1, lzma(&d))
            }),
        ],
    );
    let opts = Options {
        arch: Arch::Sm53,
        jobs: 2,
        cache: Some(root.0.join("cache")),
        package: None,
    };
    let r = scan(
        &DirSource::new(&root.0.join("tree")),
        &root.0.join("out"),
        &opts,
    )
    .expect("scans");
    let want: BTreeSet<String> = [&p1, &p2, &p3, &p4, &p5, &p6, &p7, &p8, &p9]
        .iter()
        .map(|p| sha(&stored(p)))
        .collect();
    let got: BTreeSet<String> = r.programs.keys().cloned().collect();
    assert_eq!(got, want, "errors: {:?}", r.errors);
    assert!(r.errors.is_empty(), "{:?}", r.errors);
    for (k, n) in [
        ("yaz0", 3),
        ("sarc", 1),
        ("zstd", 1),
        ("unityfs", 2),
        ("unity-shader-blob", 1),
        ("zstd-embedded", 1),
        ("zstd-embedded-undecodable", 1),
    ] {
        assert_eq!(r.containers.get(k), Some(&n), "{k}: {:?}", r.containers);
    }
    for p in r.programs.values() {
        let bytes = std::fs::read(root.0.join("out").join(format!(
            "{}.bin",
            r.programs.iter().find(|(_, q)| *q == p).expect("listed").0
        )))
        .expect("written");
        assert_eq!(bytes.len(), p.size);
    }
    let again = scan(
        &DirSource::new(&root.0.join("tree")),
        &root.0.join("out"),
        &opts,
    )
    .expect("scans");
    assert_eq!(again.stats.hits, again.stats.jobs);
    let sm86 = scan(
        &DirSource::new(&root.0.join("tree")),
        &root.0.join("out86"),
        &Options {
            arch: Arch::Sm86,
            ..opts
        },
    )
    .expect("scans");
    assert!(
        sm86.programs.is_empty(),
        "the SM86 scan takes no SM53 program"
    );
}

#[test]
fn a_compute_header_places_the_first_bundle_at_0x100() {
    let code = stored(&program(0, 42, 3));
    let mut file = 0x1234_5679u32.to_le_bytes().to_vec();
    file.resize(0x100, 0);
    file.extend(&code);
    let (found, errors) = maxwell::carve(&file);
    assert!(errors.is_empty());
    assert_eq!(found.len(), 1);
    assert_eq!(found[0].kind, Kind::Compute);
    assert_eq!(found[0].bytes, code);
}

#[test]
fn a_brx_bank_follows_the_unreachable_terminator_bundle() {
    use relift_gpu_sm53::lower::{BANK_WINDOW, split_bank};
    let mut p = program(1, 7, 4);
    assert_eq!(p.len(), 0x100);
    p[0xf0..0xf8].copy_from_slice(&0xe250_0000_0007_000fu64.to_le_bytes());
    // The driver reserves the terminator even when the last reachable
    // instruction already falls at the end of a 256-byte block.
    for word in [0, 0xe240_0fff_ff07_000f, NOP, NOP] {
        p.extend(word.to_le_bytes());
    }
    p.resize(0x200, 0);
    let bank = [0x42; BANK_WINDOW];
    p.extend(bank);
    let (found, _) = maxwell::carve(&p);
    assert_eq!(
        split_bank(&found[0].bytes),
        (&p[0x30..0x200], Some(bank.as_slice()))
    );
}

#[test]
fn a_program_with_a_brx_carries_the_window_of_the_bank_after_it() {
    use relift_gpu_sm53::lower::{BANK_WINDOW, split_bank};
    let brx = 0xe250_0000_0007_000fu64;
    let mut p = 0x1234_5678u32.to_le_bytes().to_vec();
    p.resize(0x30, 0);
    // One bundle: MOV32I, BRX, EXIT; the code is 32 bytes after the header, so the bank is at 0x100 from it.
    p.extend(0u64.to_le_bytes());
    for w in [MOV32I, brx, EXIT] {
        p.extend(w.to_le_bytes());
    }
    let code_end = p.len();
    p.resize(0x100, 0xaa);
    assert!(code_end <= 0x100);
    let bank: Vec<u8> = (0..BANK_WINDOW as u32).map(|k| (k % 251) as u8).collect();
    p.extend(&bank);
    let (found, _) = maxwell::carve(&p);
    let got = &found[0].bytes;
    let (code, window) = split_bank(got);
    assert_eq!(window, Some(&bank[..]));
    assert_eq!(code, &p[0x30..0xf0]);
    // Without a BRX the bytes are what they always were.
    let plain = program(0, 1, 2);
    let (found, _) = maxwell::carve(&plain);
    assert_eq!(found[0].bytes, stored(&plain));
}
#[test]
fn indirect_code_crosses_a_bank_alignment_boundary() {
    use relift_gpu_sm53::lower::{BANK_WINDOW, split_bank};
    let mut p = program(1, 7, 6);
    p[0x90..0x98].copy_from_slice(&0xe250_0000_0007_000fu64.to_le_bytes());
    for word in [0, 0xe240_0fff_ff07_000f, NOP, NOP] {
        p.extend(word.to_le_bytes());
    }
    p.resize(0x200, 0);
    let bank = [0x42; BANK_WINDOW];
    p.extend(bank);
    let (found, _) = maxwell::carve(&p);
    let (code, window) = split_bank(&found[0].bytes);
    assert_eq!(window, Some(bank.as_slice()));
    assert!(code.starts_with(&p[0x30..0x140]));
}
#[test]
fn indirect_exit_without_a_self_branch_preserves_the_bank() {
    use relift_gpu_sm53::lower::{BANK_WINDOW, split_bank};
    let mut p = program(1, 7, 6);
    p[0x90..0x98].copy_from_slice(&0xe250_0000_0007_000fu64.to_le_bytes());
    p.resize(0x200, 0);
    let bank = [0x42; BANK_WINDOW];
    p.extend(bank);
    let (found, _) = maxwell::carve(&p);
    let (code, window) = split_bank(&found[0].bytes);
    assert_eq!(window, Some(bank.as_slice()));
    assert_eq!(code, &p[0x30..0x200]);
}

#[test]
fn indirect_self_branch_ignores_unused_slots() {
    use relift_gpu_sm53::lower::{BANK_WINDOW, split_bank};
    let mut p = program(1, 7, 4);
    p[0x90..0x98].copy_from_slice(&0xe250_0000_0007_000fu64.to_le_bytes());
    p[0xf8..0x100].copy_from_slice(&NOP.to_le_bytes());
    assert!(relift_gpu_sm53::form::classify(0).is_none());
    for w in [0u64, 0xe240_0fff_ff07_000f, 0, 0] {
        p.extend(w.to_le_bytes());
    }
    p.resize(0x200, 0);
    let bank = [0x42; BANK_WINDOW];
    p.extend(bank);
    let (found, errors) = maxwell::carve(&p);
    assert!(errors.is_empty(), "{errors:?}");
    let (code, window) = split_bank(&found[0].bytes);
    assert_eq!(window.and_then(|b| b.first()), Some(&0x42));
    assert_eq!(window, Some(bank.as_slice()));
    assert_eq!(code, &p[0x30..0x200]);
}
