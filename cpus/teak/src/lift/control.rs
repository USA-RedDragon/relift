use super::*;

pub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {
    let w = u128::from(word);
    match id {
        0 => {}
        105 => {
            let s1: u128 = (w >> 4) & 0x7f;
            let s2: u128 = w & 0xf;
            let s3: u128 = rt::sext(s1, 7, 18);
            let table = [0x4003002002003001001000u128, 0x4002002001000c0020010008u128];
            let mask = table[(s2 >> 3) as usize] >> (12 * (s2 & 7)) & 0xfff;
            let clear = 0x309du128 >> s2 & 1 != 0;
            *next = branch(b, *next, s3, 0x1u128, mask, clear);
        }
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
        200 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = data_read(b, v3);
            b.set(SV, v4);
        }
        207 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT0, s2);
        }
        208 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT1, s2);
        }
        209 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT2, s2);
        }
        210 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, EXT3, s2);
        }
        212 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, SV, s2);
        }
        227 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = b.get(SV);
            data_write(b, v3, v4);
        }
        237 => {
            let s1: u128 = w & 0xf;
            write(b, PRPAGE, s1);
        }
        283 => {
            let v4 = b.get(SP);
            let v5 = data_read(b, v4);
            b.set(R6, v5);
        }
        307 => {
            write(b, VTR0, 0x0u128);
        }
        308 => {
            write(b, VTR1, 0x0u128);
        }
        309 => {
            write(b, VTR0, 0x0u128);
            write(b, VTR1, 0x0u128);
        }
        314 => {
            write(b, P0, 0x0u128);
            write(b, PE0, 0x0u128);
        }
        315 => {
            write(b, P1, 0x0u128);
            write(b, PE1, 0x0u128);
        }
        316 => {
            write(b, P0, 0x0u128);
            write(b, PE0, 0x0u128);
            write(b, P1, 0x0u128);
            write(b, PE1, 0x0u128);
        }
        104 => {
            let s1: u128 = (w >> 20) & 0x3;
            let s2: u128 = (w >> 16) & 0xf;
            let s3: u128 = w & 0xffff;
            let s4: u128 = (s1 << 16) | s3;
            let table = [0x4003002002003001001000u128, 0x4002002001000c0020010008u128];
            let mask = table[(s2 >> 3) as usize] >> (12 * (s2 & 7)) & 0xfff;
            let clear = 0x309du128 >> s2 & 1 != 0;
            *next = branch(b, *next, s4, 0x0u128, mask, clear);
        }
        232 => {
            let s1: u128 = w & 0xffff;
            write(b, R6, s1);
        }
        233 => {
            let s1: u128 = w & 0xffff;
            write(b, REPC, s1);
        }
        234 => {
            let s1: u128 = w & 0xffff;
            write(b, STEPI0, s1);
        }
        235 => {
            let s1: u128 = w & 0xffff;
            write(b, STEPJ0, s1);
        }
        261 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = b.get(REPC);
            data_write(b, v6, v7);
        }
        263 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = data_read(b, v6);
            b.set(REPC, v7);
        }
        _ => return false,
    }
    true
}
