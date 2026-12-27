use super::*;

pub(super) fn control(b: &mut Builder, id: usize, word: u16) -> bool {
    let w = u128::from(word);
    match id {
        0 => {}
        120 => {
            let s1: u128 = w & 0x3;
            write(b, PS0, s1);
        }
        121 => {
            let s1: u128 = w & 0x7f;
            write(b, STEPI, s1);
        }
        122 => {
            let s1: u128 = w & 0x7f;
            write(b, STEPJ, s1);
        }
        123 => {
            let s1: u128 = w & 0xff;
            write(b, PAGE, s1);
        }
        124 => {
            let s1: u128 = w & 0x1ff;
            write(b, MODI, s1);
        }
        125 => {
            let s1: u128 = w & 0x1ff;
            write(b, MODJ, s1);
        }
        126 => {
            let s1: u128 = (w >> 1) & 0x3;
            write(b, PCMHI, s1);
        }
        127 => {
            let s2: u128 = w & 0x3;
            write(b, PS0, s2);
            let s3: u128 = (w >> 2) & 0x3;
            write(b, PS1, s3);
        }
        166 => {
            write(b, IE, 0x0u128);
        }
        167 => {
            write(b, IE, 0x1u128);
        }
        _ => return false,
    }
    true
}
