use super::*;

pub(in super::super) mod oracle;

pub(in super::super) fn exercise(bytes: &[u8], accepts: impl Fn(&[u8]) -> bool) {
    assert!(accepts(bytes));
    let reject = |b: &[u8]| assert!(!accepts(b), "accepted malformed loop wire");
    let mut changed = bytes.to_vec();
    for i in [0, 4, 8] {
        changed[i] ^= 128;
        assert!(!accepts(&changed), "accepted changed preamble at {i}");
        changed[i] ^= 128;
    }
    let mut at = 12;
    for (section, width) in [
        5, 1, 1, 1, 2, 2, 1, 1, 1, 3, 1, 3, 9, 4, 7, 1, 1, 1, 1, 17, 6, 8, 2, 12,
    ]
    .into_iter()
    .enumerate()
    {
        reject(&bytes[..at]);
        let len = u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap()) as usize;
        changed[at..at + 4].fill(255);
        reject(&changed);
        changed[at..at + 4].copy_from_slice(&bytes[at..at + 4]);
        at += 4;
        assert_eq!(len % width, 0);
        let stride = width * 4;
        let end = at + len * 4;
        let checks = match section {
            1..=3 | 16 => 1,
            17 | 18 => 10,
            _ => len,
        };
        for j in 0..checks {
            let i = at + 4 * j;
            changed[i] ^= 1;
            assert!(!accepts(&changed), "accepted section {section} field {j}");
            changed[i] ^= 1;
        }
        if len > 0 {
            reject(&bytes[..end - 1]);
            changed[end - 1] ^= 128;
            reject(&changed);
            changed[end - 1] ^= 128;
        }
        if len >= 2 * width && bytes[at..at + stride] != bytes[at + stride..at + 2 * stride] {
            changed[at..at + 2 * stride].rotate_left(stride);
            reject(&changed);
            changed.copy_within(at..at + stride, at + stride);
            reject(&changed);
            changed[at..at + 2 * stride].copy_from_slice(&bytes[at..at + 2 * stride]);
        }
        at = end;
    }
    assert_eq!(at, bytes.len());
    changed.push(0);
    reject(&changed);
    reject(&bytes.repeat(2));
}

#[test]
fn wire_round_trip() {
    for (params, roots) in [(1, &[10][..]), (10, &[10, 8, 0][..])] {
        let (h, code) = input(params, roots);
        let compile_pin =
            || LoopPin::compile(&h, &code, &USERS, params == 1, PIXEL, Some(3)).unwrap();
        let pin = compile_pin();
        let bytes = pin.encode_wire().unwrap();
        let independent = compile_pin();
        let mut plain = bytes.clone();
        plain[8..12].copy_from_slice(&3u32.to_le_bytes());
        assert_eq!(
            independent.decode_wire(&plain).err(),
            Some("FAST loop wire plain profile unavailable")
        );
        assert!(independent.decode_wire(&bytes).unwrap() == *pin.record());
        assert_eq!(bytes, independent.encode_wire().unwrap());
        exercise(&bytes, |b| independent.decode_wire(b).is_ok());
        oracle::save(
            &format!("param{params}"),
            &bytes,
            independent.record(),
            None,
            |b| independent.decode_wire(b).err(),
        );
    }
}
