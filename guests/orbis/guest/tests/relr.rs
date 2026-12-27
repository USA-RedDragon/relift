use relift_orbis::{LOAD_BASE, Program};
use relift_orbis_formats::synth::{self, BASE, Spec};

fn ps5_relr_file(words: &[u64], address: u64, size: u64, ent: u64, tags: usize) -> Vec<u8> {
    let mut code = vec![0; 0x420];
    code[0] = 0xc3;
    for (slot, value) in [
        (0x100, 0x40u64),
        (0x108, 0x48),
        (0x110, 0x50),
        (0x2f8, 0x58),
        (0x300, 0x60),
    ] {
        code[slot..slot + 8].copy_from_slice(&value.to_le_bytes());
    }
    for (slot, &word) in code[0x400..].chunks_exact_mut(8).zip(words) {
        slot.copy_from_slice(&word.to_le_bytes());
    }
    let mut bytes = synth::build(&Spec {
        code,
        layout: relift_orbis_formats::Layout::Standard,
        ps5_tags: true,
        ..Spec::default()
    });
    let load = 64;
    let dynamic = load + 56;
    let read = |at: usize| u64::from_le_bytes(bytes[at..at + 8].try_into().unwrap());
    let offset = read(dynamic + 8);
    let old_size = read(dynamic + 32);
    let end = usize::try_from(offset + old_size - 16).unwrap();
    bytes.truncate(end);
    for (tag, value) in [(36u64, address), (35, size), (37, ent)]
        .into_iter()
        .take(tags)
        .chain([(0, 0)])
    {
        bytes.extend_from_slice(&tag.to_le_bytes());
        bytes.extend_from_slice(&value.to_le_bytes());
    }
    let added = 16 * tags as u64;
    for (header, size) in [
        (load, offset + old_size + added - 0x1000),
        (dynamic, old_size + added),
    ] {
        bytes[header + 32..header + 40].copy_from_slice(&size.to_le_bytes());
        bytes[header + 40..header + 48].copy_from_slice(&size.to_le_bytes());
    }
    bytes
}

#[test]
fn ps5_relr_applies_address_and_chained_bitmap_entries() {
    let words = [BASE + 0x100, (1 << 63) | 3, 3];
    let bytes = ps5_relr_file(&words, BASE + 0x400, 24, 8, 3);
    let p = Program::parse(&bytes).unwrap();
    assert!(p.ps5);
    for (slot, value) in [
        (0x100, 0x40),
        (0x108, 0x48),
        (0x110, 0x50),
        (0x2f8, 0x58),
        (0x300, 0x60),
    ] {
        let want = if slot == 0x110 {
            value
        } else {
            LOAD_BASE + value
        };
        assert_eq!(
            &p.image[slot..slot + 8],
            &want.to_le_bytes(),
            "slot {slot:#x}"
        );
    }
}

#[test]
fn ps5_relr_rejects_bad_tags_and_records() {
    for (words, address, size, ent, tags) in [
        ([BASE + 0x100, 3], BASE + 0x400, 16, 8, 2),
        ([BASE + 0x100, 3], BASE + 0x400, 16, 16, 3),
        ([BASE + 0x100, 3], BASE + 0x400, 15, 8, 3),
        ([BASE + 0x100, 3], BASE + 0x10000, 16, 8, 3),
        ([3, BASE + 0x100], BASE + 0x400, 16, 8, 3),
        ([BASE + 0x10000, 3], BASE + 0x400, 16, 8, 3),
        ([BASE + 0x100, BASE + 0x100], BASE + 0x400, 16, 8, 3),
    ] {
        let bytes = ps5_relr_file(&words, address, size, ent, tags);
        assert!(
            Program::parse(&bytes).is_err(),
            "{words:?} {address:#x} {size} {ent} {tags}"
        );
    }
}
