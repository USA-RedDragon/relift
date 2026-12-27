use relift_orbis::{Program, discover};
use relift_orbis_formats::{
    elf::PT_GNU_EH_FRAME,
    synth::{self, Spec},
};
fn image(words: &[i32], size: i32, readonly: bool) -> Program {
    let mut code = vec![0x89, 0xf6, 0x48, 0x8d, 0x0d];
    code.extend((0x4000i32 - 9).to_le_bytes());
    code.extend([
        0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 1, 0, 0, 0, 0xc3, 0xb8, 2, 0,
        0, 0, 0xc3, 0xc3,
    ]);
    code.resize(4096, 0xc3);
    let mut data = vec![];
    for i in words {
        data.extend((i - 0x4000).to_le_bytes());
    }
    let lens = vec![(0i32, size)];
    let mut t = vec![1, 0x1b, 0xff, 0xff, 4, 0, 0, 0];
    let cie = t.len();
    t.extend_from_slice(&[
        16, 0, 0, 0, 0, 0, 0, 0, 1, 122, 82, 0, 1, 0x78, 16, 1, 0x1b, 0, 0, 0,
    ]);
    for (addr, len) in lens {
        t.extend_from_slice(&16u32.to_le_bytes());
        t.extend_from_slice(&((t.len() - cie) as u32).to_le_bytes());
        t.extend_from_slice(&(addr - (4096 + t.len() as i32)).to_le_bytes());
        t.extend_from_slice(&len.to_le_bytes());
        t.extend_from_slice(&[0; 4]);
    }
    t.extend_from_slice(&[0; 4]);
    code.extend(t);
    let mut bytes = synth::build_split(
        &Spec {
            code,
            ..Spec::default()
        },
        &data,
    );
    if readonly {
        bytes[124] = 4;
    }
    if size > 0 {
        let n = u16::from_le_bytes(bytes[56..58].try_into().unwrap());
        bytes[56..58].copy_from_slice(&(n + 1).to_le_bytes());
        let j = 64 + n as usize * 56;
        for (i, v) in [
            u64::from(PT_GNU_EH_FRAME) | (4 << 32),
            0x5000,
            synth::BASE + 4096,
            synth::BASE + 4096,
            8,
            8,
            4,
        ]
        .iter()
        .enumerate()
        {
            bytes[j + 8 * i..j + 8 * i + 8].copy_from_slice(&v.to_le_bytes());
        }
    }
    Program::parse(&bytes).unwrap()
}
#[test]
fn relative_register_jump_adds_only_in_range_boundaries() {
    let p = image(&[18, 24, 31, 30], 31, true);
    let d = discover(&p);
    let e = p.entry();
    assert_eq!(p.function_ranges(), vec![e..e + 31]);
    assert!(d.layout.functions[&e].tables.is_empty());
    assert!(d.layout.functions.contains_key(&(e + 18)));
    assert!(d.layout.functions.contains_key(&(e + 24)));
    assert!(!d.layout.functions.contains_key(&(e + 30)));
    assert!(!d.layout.functions.contains_key(&(e + 31)));
    assert!(d.unresolved.contains(&(e + 16)));
}

#[test]
fn speculative_words_are_dispatch_only() {
    let p = image(&[18, 24, 19, 30], 31, true);
    let e = p.entry();
    let d = discover(&p);
    let mut other = image(&[18, 31], 31, true);
    let original = discover(&other);
    assert_eq!(d.layout.functions[&e], original.layout.functions[&e]);
    assert!(d.layout.functions.contains_key(&(e + 24)));
    assert!(!d.layout.functions.contains_key(&(e + 19)));
    assert!(!d.layout.functions.contains_key(&(e + 30)));
    other
        .elf
        .dynamic
        .as_mut()
        .unwrap()
        .relr
        .push(e + 0x4000 - other.bias);
    assert!(!discover(&other).layout.functions.contains_key(&(e + 18)));
}
#[test]
fn a_byte_limit_or_missing_metadata_can_only_remove_coverage() {
    for (n, ro) in [(31, false), (0, true), (65537, true)] {
        let p = image(&[18, 24], n, ro);
        let d = discover(&p);
        assert!(!d.layout.functions.contains_key(&(p.entry() + 18)));
        assert!(d.unresolved.contains(&(p.entry() + 16)));
    }
    let mut words = vec![18; 256];
    words.push(24);
    let p = image(&words, 31, true);
    let d = discover(&p);
    assert!(d.layout.functions.contains_key(&(p.entry() + 18)));
    assert!(!d.layout.functions.contains_key(&(p.entry() + 24)));
}
