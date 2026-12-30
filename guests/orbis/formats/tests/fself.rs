use relift_orbis_formats::fself::{ElfFile, FakeSelf, PROP_COMPRESSED, PROP_ENCRYPTED};
use relift_orbis_formats::synth::{self, ImportSpec, Spec};
use relift_orbis_formats::{Error, SonyElf, to_elf};

const AUTH: u64 = 0x3800_0000_0000_0011;

fn elf() -> Vec<u8> {
    synth::build(&Spec {
        imports: vec![ImportSpec {
            library: "libkernel".into(),
            library_id: 1,
            module: "libkernel".into(),
            module_id: 1,
            funcs: vec!["sceKernelUsleep".into()],
        }],
        ..Spec::default()
    })
}

fn segment_bytes(f: &ElfFile<'_>) -> Vec<(u32, Vec<u8>)> {
    let e = SonyElf::from_file(f).unwrap();
    e.segments
        .iter()
        .map(|s| {
            (
                s.kind,
                f.range(s.offset, s.filesz, "segment").unwrap().to_vec(),
            )
        })
        .collect()
}

/// coverage-test: orbis/formats self.unwrap
#[test]
fn a_fake_self_unwraps_to_the_same_elf() {
    let f = elf();
    let s = synth::fake_self(&f, AUTH, 0);
    let fs = FakeSelf::parse(&s).unwrap();
    assert_eq!(fs.auth_id, AUTH);
    assert_eq!(fs.program_type, 1);
    assert!(fs.entries.iter().any(|e| e.has_blocks()));
    assert_eq!(segment_bytes(&fs.elf), segment_bytes(&ElfFile::plain(&f)));
    let a = SonyElf::from_file(&fs.elf).unwrap();
    let b = SonyElf::parse(&f).unwrap();
    assert_eq!(a.entry, b.entry);
    assert_eq!(a.e_type, b.e_type);
    assert_eq!(
        a.dynamic.as_ref().map(|d| d.imports().len()),
        b.dynamic.as_ref().map(|d| d.imports().len())
    );
    assert_eq!(to_elf(&s).unwrap(), fs.elf);
    assert_eq!(to_elf(&f).unwrap(), ElfFile::plain(&f));
}

#[test]
fn an_encrypted_segment_is_refused() {
    let s = synth::fake_self(&elf(), AUTH, PROP_ENCRYPTED);
    assert_eq!(FakeSelf::parse(&s), Err(Error::Encrypted));
    assert_eq!(to_elf(&s).err(), Some(Error::Encrypted));
}

#[test]
fn a_compressed_segment_is_refused() {
    let s = synth::fake_self(&elf(), AUTH, PROP_COMPRESSED);
    assert!(matches!(FakeSelf::parse(&s), Err(Error::Format(m)) if m.contains("compressed")));
}

#[test]
fn self_ranges_cannot_overlap_or_run_past_the_input() {
    let s = synth::fake_self(&elf(), AUTH, 0);
    let parsed = FakeSelf::parse(&s).unwrap();
    assert!(parsed.elf.range(0x400, 1, "hole").is_err());
    let mut blocks = parsed
        .entries
        .iter()
        .enumerate()
        .filter(|(_, e)| e.has_blocks());
    let (_, first) = blocks.next().unwrap();
    let (i, second) = blocks.next().unwrap();
    let mut changed = s.clone();
    let at = 32 + i * 32 + 8;
    changed[at..at + 8].copy_from_slice(&first.offset.to_le_bytes());
    assert!(FakeSelf::parse(&changed).is_err());
    changed[at..at + 8].copy_from_slice(&u64::MAX.to_le_bytes());
    assert!(FakeSelf::parse(&changed).is_err());
    let headers = 32 + 32 * parsed.entries.len() + 64;
    let off = |e: &relift_orbis_formats::fself::Entry| headers + usize::from(e.segment()) * 56 + 8;
    let mut changed = s.clone();
    changed[off(second)..off(second) + 8].copy_from_slice(&s[off(first)..off(first) + 8]);
    assert!(FakeSelf::parse(&changed).is_err());
}

fn elf_with_version() -> Vec<u8> {
    synth::build(&Spec {
        version: Some(b"synthetic-version\0libSynth".to_vec()),
        ..Spec::default()
    })
}

/// coverage-test: orbis/formats self.unwrap
#[test]
fn a_ps5_self_with_plain_segments_unwraps_to_the_same_elf() {
    let f = elf();
    let s = synth::ps5_self(&f, AUTH, 0);
    assert_eq!(&s[..4], &[0x54, 0x14, 0xF5, 0xEE]);
    let fs = FakeSelf::parse(&s).unwrap();
    assert!(fs.ps5);
    assert_eq!(fs.auth_id, AUTH);
    assert_eq!(segment_bytes(&fs.elf), segment_bytes(&ElfFile::plain(&f)));
    assert_eq!(to_elf(&s).unwrap(), fs.elf);
    assert!(!FakeSelf::parse(&synth::fake_self(&f, AUTH, 0)).unwrap().ps5);
}

#[test]
fn extended_information_must_fit_the_declared_ps5_header() {
    let mut bytes = synth::ps5_self(&elf(), AUTH, 0);
    let size = u16::from_le_bytes(bytes[12..14].try_into().unwrap());
    let ext = usize::from(size) - 64;
    for (at, value) in [(8, 9u64), (16, 0x1122_3344), (24, 0x5566_7788)] {
        bytes[ext + at..ext + at + 8].copy_from_slice(&value.to_le_bytes());
    }
    let digest: [u8; 32] = std::array::from_fn(|i| i as u8);
    bytes[ext + 32..ext + 64].copy_from_slice(&digest);
    let parsed = FakeSelf::parse(&bytes).unwrap();
    assert_eq!(parsed.auth_id, AUTH);
    assert_eq!(parsed.program_type, 9);
    assert_eq!(parsed.app_version, 0x1122_3344);
    assert_eq!(parsed.fw_version, 0x5566_7788);
    assert_eq!(parsed.digest, digest);
    for bad in [size - 1, u16::MAX] {
        bytes[12..14].copy_from_slice(&bad.to_le_bytes());
        assert!(matches!(FakeSelf::parse(&bytes), Err(Error::Range { .. })));
    }
}

#[test]
fn the_version_segment_is_read_from_the_end_of_the_self() {
    let f = elf_with_version();
    let want = SonyElf::parse(&f).unwrap().version;
    assert_eq!(want.as_deref(), Some(&b"synthetic-version\0libSynth"[..]));
    for s in [synth::ps5_self(&f, AUTH, 0), synth::fake_self(&f, AUTH, 0)] {
        let fs = FakeSelf::parse(&s).unwrap();
        assert_eq!(segment_bytes(&fs.elf), segment_bytes(&ElfFile::plain(&f)));
        assert_eq!(SonyElf::from_file(&fs.elf).unwrap().version, want);
    }
}

#[test]
fn a_version_segment_not_at_the_end_is_refused() {
    let mut s = synth::ps5_self(&elf_with_version(), AUTH, 0);
    s.extend_from_slice(&[0; 16]);
    assert!(matches!(FakeSelf::parse(&s), Err(Error::Format(m)) if m.contains("version")));
}

#[test]
fn an_encrypted_or_compressed_ps5_segment_is_refused() {
    let s = synth::ps5_self(&elf(), AUTH, PROP_ENCRYPTED);
    assert_eq!(FakeSelf::parse(&s), Err(Error::Encrypted));
    assert_eq!(to_elf(&s).err(), Some(Error::Encrypted));
    let s = synth::ps5_self(&elf(), AUTH, PROP_COMPRESSED);
    assert!(matches!(FakeSelf::parse(&s), Err(Error::Format(m)) if m.contains("compressed")));
}

#[test]
fn other_magics_are_refused() {
    assert!(matches!(to_elf(b"MZ\0\0"), Err(Error::Format(_))));
    assert!(matches!(FakeSelf::parse(b"\x7fELF"), Err(Error::Format(_))));
}

#[test]
fn an_entry_naming_a_missing_segment_is_refused() {
    let mut s = synth::fake_self(&elf(), AUTH, 0);
    let props = u64::from_le_bytes(s[64..72].try_into().unwrap());
    s[64..72].copy_from_slice(&(props | (0x7FF << 20)).to_le_bytes());
    assert!(matches!(FakeSelf::parse(&s), Err(Error::Format(_))));
}

#[test]
fn every_truncation_fails_cleanly() {
    for s in [
        synth::fake_self(&elf(), AUTH, 0),
        synth::ps5_self(&elf_with_version(), AUTH, 0),
    ] {
        for n in 0..s.len() {
            assert!(FakeSelf::parse(&s[..n]).is_err(), "truncated to {n}");
        }
    }
}

#[test]
fn single_byte_flips_never_panic() {
    let s = synth::fake_self(&elf(), AUTH, 0);
    for i in 0..s.len().min(0x400) {
        for x in [0x01u8, 0x80, 0xFF] {
            let mut g = s.clone();
            g[i] ^= x;
            if let Ok(f) = FakeSelf::parse(&g) {
                let _ = SonyElf::from_file(&f.elf);
            }
        }
    }
}

#[test]
fn local_fake_selfs_unwrap() {
    let Some(dir) = std::env::var_os("RELIFT_ORBIS_FSELF_DIR") else {
        return;
    };
    let mut n = 0;
    for p in std::fs::read_dir(dir).unwrap() {
        let p = p.unwrap().path();
        let b = std::fs::read(&p).unwrap();
        let e = to_elf(&b).unwrap_or_else(|e| panic!("{}: {e}", p.display()));
        SonyElf::from_file(&e).unwrap_or_else(|e| panic!("{}: {e}", p.display()));
        n += 1;
    }
    assert!(n > 0, "RELIFT_ORBIS_FSELF_DIR holds no files");
}
