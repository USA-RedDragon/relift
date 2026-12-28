use relift_3ds_formats::dsp::{Component, discover};
use sha2::{Digest, Sha256};

fn fixture() -> Vec<u8> {
    let mut image = vec![0; 0x30c];
    image[0x100..0x104].copy_from_slice(b"DSP1");
    image[0x104..0x108].copy_from_slice(&0x30c_u32.to_le_bytes());
    image[0x108] = 0x81;
    image[0x109] = 4;
    image[0x10e] = 3;
    for (i, (kind, base)) in [(1, 0_u32), (0, 0x1fffe), (2, 0x8000)]
        .into_iter()
        .enumerate()
    {
        let at = 0x120 + i * 48;
        let offset = 0x300 + i * 4;
        image[at..at + 4].copy_from_slice(&u32::try_from(offset).unwrap().to_le_bytes());
        image[at + 4..at + 8].copy_from_slice(&base.to_le_bytes());
        image[at + 8] = 4;
        image[at + 15] = kind;
        image[offset] = kind;
        let hash = Sha256::digest(&image[offset..offset + 4]);
        image[at + 16..at + 48].copy_from_slice(&hash);
    }
    image
}

#[test]
fn unaligned_embedded_program_and_data() {
    let file = fixture();
    let mut packed = vec![0; 17];
    packed.extend_from_slice(&file);
    packed.push(42);
    let found: Vec<_> = discover(&packed).collect();
    assert_eq!(found.len(), 1);
    let c = &found[0];
    assert_eq!(c.bytes(), file);
    assert_eq!(c.word(0), Some(1));
    assert_eq!(c.word(0x1ffff), Some(0));
    assert_eq!(c.word(0x8000), None);
    assert_eq!(c.word(u32::MAX), None);
    assert_eq!(c.segments()[2].address(), 0x1ff5_0000);
    assert_eq!(c.segments()[1].address(), 0x1ff3_fffc);
    assert_eq!(c.roots(&[0, 1, 2, 0x8000]), [0, 1]);
}

#[test]
fn standard_special_segment_is_not_a_program_overlay() {
    let mut file = fixture();
    file[0x10f] = 3;
    file[0x10d] = 2;
    file[0x114..0x118].copy_from_slice(&0x214_u32.to_le_bytes());
    assert!(Component::parse(&file).is_ok());
    file[0x10d] = 0;
    assert!(Component::parse(&file).is_err());
    file[0x10d] = 2;
    file[0x110..0x114].copy_from_slice(&0xff00_u32.to_le_bytes());
    assert!(Component::parse(&file).is_err());
}

#[test]
fn malformed_candidates_never_become_roots() {
    for (i, byte) in [
        (0x10e, 11),
        (0x10f, 2),
        (0x108, 1),
        (0x109, 0),
        (0x128, 3),
        (0x12f, 3),
        (0x120, 4),
        (0x124, 1),
        (0x305, 1),
        (0x123, 255),
    ] {
        let mut file = fixture();
        file[i] = byte;
        assert!(Component::parse(&file).is_err(), "{i:x}");
        assert_eq!(discover(&file).count(), 0);
    }
    let mut file = fixture();
    file[0x154..0x158].fill(0);
    assert!(Component::parse(&file).is_err());
    for n in 0..file.len() {
        assert!(Component::parse(&file[..n]).is_err());
    }
}
