//! Build-time decoder for TeakLite II program memory. Addresses count words.

mod generated;

/// Register combinations without a defined Teakra reference operation.
#[must_use]
pub fn named_stop(word: u16) -> Option<&'static str> {
    let (id, _, _) = decode(word)?;
    let reg = word & 31;
    match id {
        2 if word & 15 >= 14 => Some("teak.swap.reserved"),
        6 | 33 | 74 | 162 | 172 | 173 if reg == 12 => Some("teak.arithmetic.pc-bus"),
        6 if matches!(reg, 11 | 24 | 25) && !matches!((word >> 9) & 15, 0..=3 | 6 | 7) => {
            Some("teak.alm.undefined-wide-source")
        }
        33 if matches!(reg, 24 | 25) => Some("teak.alb.full-accumulator"),
        35..=39 | 164 if word & 7 == 3 => Some("teak.alb.reserved-stt"),
        _ => None,
    }
}

mod lift;
pub use lift::{lift, lift_words, registers};

/// The form number, mnemonic and instruction length in words. Unallocated
/// first words have no decoding. An extension is always a free operand.
#[must_use]
pub fn decode(word: u16) -> Option<(usize, &'static str, usize)> {
    generated::ROWS
        .iter()
        .find_map(|&(mask, value, form, name, words)| {
            (word & mask == value).then_some((form, name, words))
        })
}

#[test]
fn disjoint_and_reachable() {
    let mut seen = [false; 443];
    let mut owners = vec![None; 65536];
    for &(mask, value, form, _, words) in generated::ROWS {
        assert_eq!(mask & value, value);
        assert!(matches!(words, 1 | 2));
        let mut variable = !mask;
        loop {
            let word = value | variable;
            assert_eq!(owners[usize::from(word)].replace(form), None, "{word:04x}");
            seen[form] = true;
            if variable == 0 {
                break;
            }
            variable = (variable - 1) & !mask;
        }
    }
    assert!(seen.into_iter().all(|x| x));
    for word in 0..=u16::MAX {
        assert_eq!(decode(word).map(|x| x.0), owners[usize::from(word)]);
    }
}
