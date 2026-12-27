use super::*;

pub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {
    let w = u128::from(word);
    match id {
        0 => {}
        4 => {
            let s1: u128 = (w >> 9) & 0xf;
            let s2: u128 = (w >> 8) & 0x1;
            let s3: u128 = w & 0xff;
            alu::State::new(b).alm_page(s1, s3, s2);
        }
        5 => {
            let s1: u128 = (w >> 9) & 0xf;
            let s2: u128 = (w >> 8) & 0x1;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = w & 0x7;
            alu::State::new(b).alm_step(s1, s4, s3, s2);
        }
        6 => {
            let s1: u128 = (w >> 9) & 0xf;
            let s2: u128 = (w >> 8) & 0x1;
            let s3: u128 = w & 0x1f;
            alu::State::new(b).alm_reg(s1, s3, s2);
        }
        7 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x0u128, s1);
        }
        8 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x1u128, s1);
        }
        9 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x2u128, s1);
        }
        10 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x3u128, s1);
        }
        11 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x4u128, s1);
        }
        12 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x5u128, s1);
        }
        13 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x6u128, s1);
        }
        14 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).alm_r6(0x7u128, s1);
        }
        15 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).alm_r6(0x8u128, s1);
        }
        16 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).alm_r6(0x9u128, s1);
        }
        17 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).alm_r6(0xau128, s1);
        }
        18 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).alm_r6(0xbu128, s1);
        }
        19 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).alm_r6(0xcu128, s1);
        }
        20 => {
            alu::State::new(b).alm_r6(0xdu128, 0x0u128);
        }
        21 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).alm_r6(0xeu128, s1);
        }
        22 => {
            let s1: u128 = (w >> 3) & 0x1;
            alu::State::new(b).alm_r6(0xfu128, s1);
        }
        26 if w & 0xfe00 == 0xc000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x0u128, s2, s1);
        }
        26 if w & 0xfe00 == 0xc200 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x1u128, s2, s1);
        }
        26 if w & 0xfe00 == 0xc400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x2u128, s2, s1);
        }
        26 if w & 0xfe00 == 0xc600 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x3u128, s2, s1);
        }
        26 if w & 0xfe00 == 0xcc00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x6u128, s2, s1);
        }
        26 if w & 0xfe00 == 0xce00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).alu_byte(0x7u128, s2, s1);
        }
        27 if w & 0xfe80 == 0x4000 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x0u128, s3, s1);
        }
        27 if w & 0xfe80 == 0x4200 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x1u128, s3, s1);
        }
        27 if w & 0xfe80 == 0x4400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x2u128, s3, s1);
        }
        27 if w & 0xfe80 == 0x4600 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x3u128, s3, s1);
        }
        27 if w & 0xfe80 == 0x4c00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x6u128, s3, s1);
        }
        27 if w & 0xfe80 == 0x4e00 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).alu_offset(0x7u128, s3, s1);
        }
        28 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s3: u128 = (w >> 5) & 0x1;
            let s4: u128 = (w >> 6) & 0x3;
            alu::State::new(b).or_acc(s1, s4, s3);
        }
        29 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (0x1u128 << 1) | s1;
            let s5: u128 = s2;
            alu::State::new(b).or_acc(s4, s5, s3);
        }
        30 => {
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 10) & 0x3;
            let s5: u128 = s2;
            alu::State::new(b).or_acc(s4, s5, s3);
        }
        40 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            alu::State::new(b).acc_sum(0x0u128, s1, s3);
        }
        41 => {
            let s2: u128 = w & 0x1;
            let s3: u128 = (w >> 1) & 0x3;
            let s4: u128 = (0x1u128 << 1) | s2;
            alu::State::new(b).acc_sum(0x0u128, s3, s4);
        }
        42 => {
            let s2: u128 = w & 0x3;
            alu::State::new(b).product_sum(0x0u128, 0x1u128, s2);
        }
        43 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            alu::State::new(b).product_sum(0x0u128, s1, s3);
        }
        44 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = s1;
            alu::State::new(b).acc_sum(0x1u128, s2, s3);
        }
        45 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = s1;
            let s4: u128 = (0x1u128 << 1) | s2;
            alu::State::new(b).acc_sum(0x1u128, s3, s4);
        }
        46 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).product_sum(0x1u128, 0x1u128, s2);
        }
        47 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s2;
            alu::State::new(b).product_sum(0x1u128, s1, s3);
        }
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
        23 if w & 0xfeff0000 == 0xd4f80000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x0u128, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4f90000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x1u128, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4fa0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x2u128, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4fb0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x3u128, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4fe0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x6u128, s2, s1);
        }
        23 if w & 0xfeff0000 == 0xd4ff0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_abs(0x7u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4d80000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x0u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4d90000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x1u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4da0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x2u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4db0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x3u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4de0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x6u128, s2, s1);
        }
        24 if w & 0xfeff0000 == 0xd4df0000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_offset(0x7u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x80c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x0u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x82c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x1u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x84c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x2u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x86c00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x3u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x8cc00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x6u128, s2, s1);
        }
        25 if w & 0xfeff0000 == 0x8ec00000 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alu_immediate(0x7u128, s2, s1);
        }
        31 => {
            let s1: u128 = (w >> 25) & 0x7;
            let s2: u128 = (w >> 16) & 0xff;
            let s3: u128 = w & 0xffff;
            alu::State::new(b).alb_page(s1, s3, s2);
        }
        32 => {
            let s1: u128 = (w >> 25) & 0x7;
            let s2: u128 = (w >> 19) & 0x3;
            let s3: u128 = (w >> 16) & 0x7;
            let s4: u128 = w & 0xffff;
            alu::State::new(b).alb_step(s1, s4, s3, s2);
        }
        33 => {
            let s1: u128 = (w >> 25) & 0x7;
            let s2: u128 = (w >> 16) & 0x1f;
            let s3: u128 = w & 0xffff;
            alu::State::new(b).alb_reg(s1, s3, s2);
        }
        34 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_r6(s1, s2);
        }
        35 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_status(0x0u128, s2, s1);
        }
        36 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_status(0x1u128, s2, s1);
        }
        37 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_status(0x2u128, s2, s1);
        }
        38 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_status(0x4u128, s2, s1);
        }
        39 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).alb_status(0x5u128, s2, s1);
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
