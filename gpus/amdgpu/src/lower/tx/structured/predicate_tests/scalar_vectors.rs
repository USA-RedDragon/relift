use super::{LT, PREFIX, TAIL, eval, sample};
use crate::{Decode, Isa};

#[test]
fn shader_scalar_vectors() {
    let hex = |s: &str| u64::from_str_radix(s, 16).unwrap();
    for line in include_str!("scalar_vectors.tsv").lines().skip(1) {
        let fields: Vec<_> = line.split('\t').collect();
        let [name, raw, a, b, old, carry, result, flag] = fields[..] else {
            panic!("{line}")
        };
        let word = hex(raw) as u32;
        let inst = Isa::Ps5.decode(&[word]).unwrap();
        assert_eq!(inst.name(), name);
        let mut code = Vec::new();
        for (index, value) in [a, b, old].map(hex).into_iter().enumerate() {
            let dst = 20 + index as u32 * 2;
            code.extend([
                0xbe8003ff | dst << 16,
                value as u32,
                0xbe8003ff | (dst + 1) << 16,
                (value >> 32) as u32,
            ]);
        }
        code.push(if carry == "1" { 0xbf068080 } else { 0xbf078080 });
        let mut moved = word;
        for (field, offset) in [("SDST", 16), ("SSRC0", 0), ("SSRC1", 8)] {
            if inst.field(field).is_some() {
                moved += 20 << offset;
            }
        }
        code.push(moved);
        code.push(0x851a8081);
        let check = |src: u32, expected: u32| {
            let mut body = code.clone();
            body.push(0x7e040200 | src);
            sample(&[&PREFIX, &body, &TAIL]).unwrap_or_else(|e| panic!("{line}: {e}"));
            assert_eq!(eval(&body, 0, 0), expected, "{line} s{src}");
        };
        check(26, hex(flag) as u32);
        if result != "-" {
            check(24, hex(result) as u32);
            if inst
                .op()
                .operands
                .iter()
                .any(|o| o.field == Some("SDST") && o.bits == 64)
            {
                check(25, (hex(result) >> 32) as u32);
            }
        }
    }
}

#[test]
fn uniform_comparison_survives_no_flag_multiply() {
    let body = [0xbf0f0a08, 0x93148283, 0xbf840001, 0x7e040281];
    sample(&[&PREFIX, &body, &TAIL]).expect("uniform bit guard");
    let mut bad = body;
    bad[0] = 0xbf0f0a14;
    assert!(sample(&[&PREFIX, &bad, &TAIL]).is_err());
}

#[test]
fn uniform_pairs_reject_mask_pending_and_partial_sources() {
    for body in [
        &[LT, 0xbf0f816a][..],
        &[0xbe940381, 0xbf128014],
        &[0xbf128015],
        &[0xbe94050a],
    ] {
        assert!(sample(&[&PREFIX, body, &TAIL]).is_err(), "{body:x?}");
    }
    assert!(sample(&[&PREFIX[..4], &[0xbf128008], &PREFIX[4..], &TAIL]).is_err());
}
