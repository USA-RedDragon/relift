use std::borrow::Cow;

use relift_orbis_formats::fself::{FakeSelf, PROP_COMPRESSED, PROP_ENCRYPTED};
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

fn segment_bytes(f: &[u8]) -> Vec<(u32, Vec<u8>)> {
    let e = SonyElf::parse(f).unwrap();
    e.segments
        .iter()
        .map(|s| {
            let at = s.offset as usize;
            (s.kind, f[at..at + s.filesz as usize].to_vec())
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
    assert_eq!(segment_bytes(&fs.elf), segment_bytes(&f));
    let a = SonyElf::parse(&fs.elf).unwrap();
    let b = SonyElf::parse(&f).unwrap();
    assert_eq!(a.entry, b.entry);
    assert_eq!(a.e_type, b.e_type);
    assert_eq!(
        a.dynamic.as_ref().map(|d| d.imports().len()),
        b.dynamic.as_ref().map(|d| d.imports().len())
    );
    assert!(matches!(to_elf(&s), Ok(Cow::Owned(e)) if e == fs.elf));
    assert!(matches!(to_elf(&f), Ok(Cow::Borrowed(e)) if e == &f[..]));
}

/// coverage-test: orbis/formats self.refuse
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
fn a_ps5_self_and_other_magics_are_refused() {
    let mut s = synth::fake_self(&elf(), AUTH, 0);
    s[..4].copy_from_slice(&[0x54, 0x14, 0xF5, 0xEE]);
    assert_eq!(to_elf(&s).err(), Some(Error::Encrypted));
    assert!(matches!(to_elf(b"MZ\0\0"), Err(Error::Format(_))));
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
    let s = synth::fake_self(&elf(), AUTH, 0);
    for n in 0..s.len() {
        assert!(FakeSelf::parse(&s[..n]).is_err(), "truncated to {n}");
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
                let _ = SonyElf::parse(&f.elf);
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
        SonyElf::parse(&e).unwrap_or_else(|e| panic!("{}: {e}", p.display()));
        n += 1;
    }
    assert!(n > 0, "RELIFT_ORBIS_FSELF_DIR holds no files");
}
