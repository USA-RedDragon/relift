//! Build-time decoder for TeakLite II program memory. Addresses count words.

mod generated;

/// Register combinations without a defined Teakra reference operation.
#[must_use]
pub fn named_stop(word: u16) -> Option<&'static str> {
    let (id, _, _) = decode(word)?;
    let reg = word & 31;
    match id {
        90 | 154 if reg == 12 => Some("teak.repeat.pc-bus"),
        3 => Some("teak.trap"),
        114 | 117 | 118 => Some("teak.delayed-return"),
        129 | 141 | 239 | 240 if reg == 12 => Some("teak.stack-program.pc-bus"),
        131 if matches!(word & 15, 6 | 7 | 11) => Some("teak.stack.reserved-status"),
        143 if matches!(word >> 8 & 15, 6 | 7 | 11) => Some("teak.stack.reserved-status"),
        187 | 201 => Some("teak.move.dvm"),
        204 | 218 | 219 | 221 | 222 | 224 | 271 | 281 | 282 | 288 | 303 if reg == 12 => {
            Some("teak.move.pc-bus")
        }
        217 | 223 if word >> 5 & 31 == 12 => Some("teak.move.pc-bus"),
        225 if word >> 5 & 31 == 12 && reg != 11 => Some("teak.move.pc-bus"),
        231 | 249 | 253 | 256 if word & 7 >= 6 => Some("teak.move.reserved-ar"),
        259 if (word >> 8) & 7 >= 6 => Some("teak.move.reserved-ar"),
        236 | 250 | 254 | 257 if word & 7 == 3 => Some("teak.move.reserved-stt"),
        260 if (word >> 8) & 7 == 3 => Some("teak.move.reserved-stt"),
        262 | 264 if matches!(word & 15, 6 | 7 | 11) => Some("teak.move.reserved-status"),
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

/// Rejection reason including selectors encoded in the extension word.
#[must_use]
pub fn named_stop_words(words: &[u16]) -> Option<&'static str> {
    let &word = words.first()?;
    named_stop(word)
        .or_else(|| (decode(word)?.0 == 164 && *words.get(1)? >= 32).then_some("teak.tstb.index"))
}

mod lift;
pub use lift::{lift, lift_interrupt, lift_sequenced, lift_words, registers};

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
