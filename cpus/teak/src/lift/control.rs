use super::*;
use relift_ir::{BinOp, CmpOp};

pub(super) fn control(b: &mut Builder, id: usize, word: u32, next: &mut Next) -> bool {
    let w = u128::from(word);
    match id {
        0 => {}
        1 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            alu::State::new(b).norm(s1, s3, s2);
        }
        2 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).swap(s1);
        }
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
        48 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x0u128);
        }
        49 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x20u128);
        }
        50 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x1u128);
        }
        51 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x21u128);
        }
        52 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x29u128);
        }
        53 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x10u128);
        }
        54 => {
            let s1: u128 = (w >> 2) & 0x3;
            alu::State::new(b).app(s1, 0x30u128);
        }
        55 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x15u128);
        }
        56 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x35u128);
        }
        57 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).app(s1, 0x3du128);
        }
        58 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).app(s1, 0x11u128);
        }
        59 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).app(s1, 0x5u128);
        }
        60 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).app(s1, 0x31u128);
        }
        61 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).app(s1, 0x25u128);
        }
        62 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x0u128);
        }
        63 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x1u128);
        }
        64 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x2u128);
        }
        65 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x3u128);
        }
        66 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).pair_sv(s2, s3, s1, 0x4u128);
        }
        67 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).pair_sv(s2, s3, s1, 0x5u128);
        }
        68 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x6u128);
        }
        69 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s2, s4, s3, s1, 0x7u128);
        }
        70 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x8u128);
        }
        71 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_sum(s1, s4, s3, s2, 0x9u128);
        }
        73 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = w & 0x7;
            alu::State::new(b).mul_rn(s2, s4, s3, s1);
        }
        74 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = w & 0x1f;
            alu::State::new(b).mul_reg(s2, s3, s1);
        }
        75 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 8) & 0x7;
            let s3: u128 = (w >> 5) & 0x3;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = w & 0x3;
            alu::State::new(b).mul_pair(s2, s5, s3, s6, s4, s1);
        }
        76 => {
            let s1: u128 = (w >> 1) & 0x7;
            let s2: u128 = w & 0x1;
            alu::State::new(b).mul_r6(s1, s2);
        }
        77 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 9) & 0x3;
            let s3: u128 = w & 0xff;
            alu::State::new(b).mul_page(s2, s3, s1);
        }
        78 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).mul_byte(s1);
        }
        79 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = w & 0x3;
            alu::State::new(b).msu_pair(s4, s2, s5, s3, s1);
        }
        81 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).msusu(s2, s3, s1);
        }
        82 => {
            let s1: u128 = (w >> 1) & 0x1;
            alu::State::new(b).mac_swap(s1);
        }
        83 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).mac_one(s2, s4, s3, s1);
        }
        84 if w & 0xeff0 == 0x6700 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x0u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6710 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x1u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6720 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x2u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6730 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x3u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6740 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x4u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6750 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x5u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6760 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x6u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6780 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x8u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x6790 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0x9u128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67a0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xau128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67b0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xbu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67c0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xcu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67d0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xdu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67e0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xeu128, s3, s2);
        }
        84 if w & 0xeff0 == 0x67f0 => {
            let s2: u128 = w & 0xf;
            let s3: u128 = (w >> 12) & 0x3;
            alu::State::new(b).modify(0xfu128, s3, s2);
        }
        85 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s3: u128 = w & 0xf;
            let s4: u128 = (w >> 4) & 0xf;
            let s5: u128 = s1;
            alu::State::new(b).modify(s4, s5, s3);
        }
        86 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).pacr(s1);
        }
        87 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).clear_pair(s1, s2, 0x0u128);
        }
        88 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).clear_pair(s1, s2, 0x1u128);
        }
        92 => {
            let s1: u128 = w & 0x3;
            let s2: u128 = s1;
            alu::State::new(b).repeat_frame(0x1u128, s2);
        }
        93 => {
            alu::State::new(b).repeat_frame(0x1u128, 0x4u128);
        }
        94 => {
            let s2: u128 = w & 0x3;
            let s3: u128 = s2;
            alu::State::new(b).repeat_frame(0x0u128, s3);
        }
        95 => {
            alu::State::new(b).repeat_frame(0x0u128, 0x4u128);
        }
        96 => {
            let s1: u128 = w & 0x3f;
            alu::State::new(b).bank(s1);
        }
        97 => {
            alu::State::new(b).bank_address(0x0u128, 0x0u128, 0x0u128);
        }
        98 => {
            let s2: u128 = w & 0x3;
            alu::State::new(b).bank_address(0x1u128, s2, 0x0u128);
        }
        99 => {
            let s2: u128 = w & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            alu::State::new(b).bank_address(0x2u128, s3, s2);
        }
        100 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).bank_address(0x3u128, 0x0u128, s1);
        }
        101 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x0u128);
        }
        102 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x1u128);
        }
        103 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).reverse(s1, 0x2u128);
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
        106 => {
            alu::State::new(b).leave_loop(0x0u128);
        }
        108 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).call_acc(s1, 0x0u128, next);
        }
        109 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).call_acc(s1, 0x1u128, next);
        }
        110 => {
            let s1: u128 = (w >> 4) & 0x7f;
            let s2: u128 = w & 0xf;
            let s3: u128 = rt::sext(s1, 7, 18);
            alu::State::new(b).call_direct(s3, 0x1u128, s2, next);
        }
        111 => {
            alu::State::new(b).context(0x0u128);
        }
        112 => {
            alu::State::new(b).context(0x1u128);
        }
        113 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x0u128, 0x0u128, next);
        }
        115 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x1u128, 0x0u128, next);
        }
        116 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).return_pc(s1, 0x2u128, 0x0u128, next);
        }
        119 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).return_pc(0x0u128, 0x0u128, s1, next);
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
        129 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).stack_bus(s1, 0x0u128);
        }
        130 => {
            let s1: u128 = (w >> 1) & 0x3;
            alu::State::new(b).stack_ext(s1, 0x0u128);
        }
        131 => {
            let s1: u128 = w & 0xf;
            alu::State::new(b).stack_status(s1, 0x0u128);
        }
        132 => {
            alu::State::new(b).stack_special(0x0u128, 0x0u128);
        }
        133 => {
            let s1: u128 = (w >> 1) & 0x1;
            alu::State::new(b).stack_product(s1, 0x0u128);
        }
        134 => {
            alu::State::new(b).stack_special(0x1u128, 0x0u128);
        }
        135 => {
            alu::State::new(b).stack_special(0x2u128, 0x0u128);
        }
        136 => {
            alu::State::new(b).stack_special(0x3u128, 0x0u128);
        }
        137 => {
            alu::State::new(b).stack_special(0x4u128, 0x0u128);
        }
        138 => {
            alu::State::new(b).stack_special(0x5u128, 0x0u128);
        }
        139 => {
            let s4: u128 = (w >> 6) & 0x3;
            alu::State::new(b).stack_acc(s4, 0x0u128);
        }
        140 => {
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).stack_acc(s3, 0x0u128);
        }
        141 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).stack_bus(s1, 0x1u128);
        }
        142 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).stack_ext(s1, 0x1u128);
        }
        143 => {
            let s1: u128 = (w >> 8) & 0xf;
            alu::State::new(b).stack_status(s1, 0x1u128);
        }
        144 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s3: u128 = (0x3u128 << 1) | s1;
            alu::State::new(b).stack_special(s3, 0x1u128);
        }
        145 => {
            alu::State::new(b).stack_special(0x0u128, 0x1u128);
        }
        146 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).stack_product(s1, 0x1u128);
        }
        147 => {
            alu::State::new(b).stack_special(0x1u128, 0x1u128);
        }
        148 => {
            alu::State::new(b).stack_special(0x2u128, 0x1u128);
        }
        149 => {
            alu::State::new(b).stack_special(0x3u128, 0x1u128);
        }
        150 => {
            alu::State::new(b).stack_special(0x4u128, 0x1u128);
        }
        151 => {
            alu::State::new(b).stack_special(0x5u128, 0x1u128);
        }
        152 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).stack_acc(s1, 0x1u128);
        }
        153 => {
            let s1: u128 = w & 0xff;
            alu::State::new(b).repeat_one(0x0u128, s1);
        }
        154 => {
            let s2: u128 = w & 0xff;
            alu::State::new(b).repeat_one(0x1u128, s2);
        }
        155 => {
            alu::State::new(b).repeat_one(0x2u128, 0x0u128);
        }
        156 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0xf;
            alu::State::new(b).shift_cond(s1, s2, s3);
        }
        157 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 7) & 0x3;
            let s3: u128 = w & 0x3f;
            alu::State::new(b).shift_imm(s1, s2, s3);
        }
        158 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).test_index(s1, s2, 0x0u128);
        }
        159 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).test_index(s2, s3, s4);
        }
        160 => {
            let s1: u128 = (w >> 8) & 0xf;
            let s2: u128 = w & 0xff;
            let v3 = b.get(PAGE);
            let v4 = paged(b, v3, s2);
            let v5 = data_read(b, v4);
            let s6: u128 = s1;
            let v7 = b.konst(Width::new(16), 0x0);
            let v8 = b.concat(v7, v5);
            let s9: i128 = s6 as i128;
            let v10 = b.konst(Width::new(128), (s9) as u128);
            let v11 = b.extract(v10, 0, Width::new(32));
            let v12 = b.bin(BinOp::LShr, v8, v11);
            let v13 = b.get(FLAGS);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.extract(v12, 0, Width::new(1));
            let v16 = b.concat(v14, v15);
            b.set(FLAGS, v16);
        }
        161 => {
            let s1: u128 = (w >> 8) & 0xf;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let v4 = alu::State::new(b).step(s3, s2);
            let v5 = data_read(b, v4);
            let s6: u128 = s1;
            let v7 = b.konst(Width::new(16), 0x0);
            let v8 = b.concat(v7, v5);
            let s9: i128 = s6 as i128;
            let v10 = b.konst(Width::new(128), (s9) as u128);
            let v11 = b.extract(v10, 0, Width::new(32));
            let v12 = b.bin(BinOp::LShr, v8, v11);
            let v13 = b.get(FLAGS);
            let v14 = b.extract(v13, 1, Width::new(15));
            let v15 = b.extract(v12, 0, Width::new(1));
            let v16 = b.concat(v14, v15);
            b.set(FLAGS, v16);
        }
        162 if w & 0xf0ff == 0x9000 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x0u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9001 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9002 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x2u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9003 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x3u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9004 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x4u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9005 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x5u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9006 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x6u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9007 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x7u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9008 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x8u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9009 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x9u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900a => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xau128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900b => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xbu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900c => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xcu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900d => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xdu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900e => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xeu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x900f => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0xfu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9010 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x10u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9011 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x11u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9012 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x12u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9013 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x13u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9014 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x14u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9015 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x15u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9016 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x16u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9017 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x17u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x9019 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x19u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901a => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1au128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901b => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1bu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901c => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1cu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901d => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1du128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901e => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1eu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        162 if w & 0xf0ff == 0x901f => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x1fu128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        163 => {
            let s1: u128 = (w >> 8) & 0xf;
            let v2 = alu::State::new(b).bus(0x28u128);
            let s3: u128 = s1;
            let v4 = b.konst(Width::new(16), 0x0);
            let v5 = b.concat(v4, v2);
            let s6: i128 = s3 as i128;
            let v7 = b.konst(Width::new(128), (s6) as u128);
            let v8 = b.extract(v7, 0, Width::new(32));
            let v9 = b.bin(BinOp::LShr, v5, v8);
            let v10 = b.get(FLAGS);
            let v11 = b.extract(v10, 1, Width::new(15));
            let v12 = b.extract(v9, 0, Width::new(1));
            let v13 = b.concat(v11, v12);
            b.set(FLAGS, v13);
        }
        165 => {
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            let v4 = b.get(alu::ACC[s2 as usize]);
            let v5 = b.get(alu::ACC[s3 as usize]);
            let v6 = b.bin(BinOp::And, v4, v5);
            let v7 = b.get(FLAGS);
            let v8 = b.konst(Width::new(64), 0x0);
            let v9 = b.cmp(CmpOp::Eq, v6, v8);
            let v10 = b.extract(v6, 0, Width::new(32));
            let v11 = b.sext(v10, Width::new(64));
            let v12 = b.cmp(CmpOp::Ne, v6, v11);
            let v13 = b.not(v12);
            let v14 = b.extract(v6, 31, Width::new(1));
            let v15 = b.extract(v6, 30, Width::new(1));
            let v16 = b.cmp(CmpOp::Ne, v14, v15);
            let v17 = b.and(v13, v16);
            let v18 = b.or(v9, v17);
            let v19 = b.extract(v7, 6, Width::new(10));
            let v21 = b.konst(Width::new(1), 0x1);
            let v22 = b.konst(Width::new(1), 0x0);
            let v23 = b.select(v12, v21, v22);
            let v24 = b.extract(v7, 3, Width::new(2));
            let v26 = b.konst(Width::new(1), 0x1);
            let v27 = b.konst(Width::new(1), 0x0);
            let v28 = b.select(v18, v26, v27);
            let v29 = b.extract(v6, 39, Width::new(1));
            let v31 = b.konst(Width::new(1), 0x1);
            let v32 = b.konst(Width::new(1), 0x0);
            let v33 = b.select(v9, v31, v32);
            let v34 = b.concat(v29, v33);
            let v35 = b.concat(v28, v34);
            let v36 = b.concat(v24, v35);
            let v37 = b.concat(v23, v36);
            let v38 = b.concat(v19, v37);
            b.set(FLAGS, v38);
            let s39: u128 = (w >> 12) & 0x3;
            b.set(alu::ACC[s39 as usize], v6);
        }
        166 => {
            write(b, IE, 0x0u128);
        }
        167 => {
            write(b, IE, 0x1u128);
        }
        168 => {
            let s1: u128 = w & 0x1;
            let s2: u128 = (0x11u128 << 1) | s1;
            alu::State::new(b).exp_reg(s2, 0x0u128);
        }
        169 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = (0x11u128 << 1) | s2;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(s3, s4);
        }
        170 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).exp_step(s2, s1, 0x0u128);
        }
        171 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_step(s3, s2, s4);
        }
        172 => {
            let s2: u128 = w & 0x3f;
            alu::State::new(b).exp_reg(s2, 0x0u128);
        }
        173 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s3: u128 = w & 0x3f;
            let s4: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(s3, s4);
        }
        174 => {
            alu::State::new(b).exp_reg(0x20u128, 0x0u128);
        }
        175 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).exp_reg(0x20u128, s2);
        }
        176 => {
            let s2: u128 = w & 0x7;
            let s3: u128 = (w >> 3) & 0x7;
            alu::State::new(b).adjust(s2, s3, 0x0u128);
        }
        177 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            let s3: u128 = s1;
            alu::State::new(b).adjust(s2, s3, 0x1u128);
        }
        178 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x4u128, 0x0u128);
        }
        179 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x4u128, 0x1u128);
        }
        180 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x5u128, 0x0u128);
        }
        181 => {
            let s1: u128 = w & 0x7;
            alu::State::new(b).adjust(s1, 0x5u128, 0x1u128);
        }
        182 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x0u128);
        }
        183 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x1u128);
        }
        184 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x2u128);
        }
        185 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 1) & 0x3;
            alu::State::new(b).adjust_pair(s1, s3, s2, 0x3u128);
        }
        186 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mov_acc(s1, s2);
        }
        188 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_low(s1, 0x0u128);
        }
        189 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x1u128);
        }
        190 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x2u128);
        }
        191 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).store_page(s1, s2, 0x0u128);
        }
        194 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).store_low(s1, s3, 0x1u128);
        }
        196 => {
            let s1: u128 = (w >> 11) & 0x3;
            let s2: u128 = w & 0xff;
            let s3: u128 = s1;
            alu::State::new(b).load_page(s2, s3, 0x0u128);
        }
        197 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).load_page(s2, s1, 0x1u128);
        }
        198 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = s1;
            alu::State::new(b).load_page(s2, s3, 0x2u128);
        }
        199 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).load_page(s2, s1, 0x3u128);
        }
        200 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = data_read(b, v3);
            b.set(SV, v4);
        }
        202 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x0u128);
        }
        205 => {
            let s1: u128 = w & 0x1f;
            let s2: u128 = s1;
            alu::State::new(b).load_immediate(s2, 0x0u128, 0x2u128);
        }
        206 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = rt::sext(s2, 8, 16);
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x3u128);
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
        211 => {
            let s1: u128 = (w >> 10) & 0x7;
            let s2: u128 = w & 0xff;
            let s3: u128 = rt::sext(s2, 8, 16);
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x4u128);
        }
        212 => {
            let s1: u128 = w & 0xff;
            let s2: u128 = rt::sext(s1, 8, 16);
            write(b, SV, s2);
        }
        213 => {
            let s1: u128 = (w >> 12) & 0x1;
            let s2: u128 = w & 0xff;
            let s3: u128 = s2;
            let s4: u128 = s1;
            alu::State::new(b).load_immediate(s3, s4, 0x5u128);
        }
        215 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x7f;
            let s3: u128 = rt::sext(s2, 7, 16);
            alu::State::new(b).load_ax(s3, s1, 0x1u128);
        }
        216 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = s1;
            alu::State::new(b).step_move(s3, s2, s4, 0x0u128);
        }
        217 => {
            let s1: u128 = (w >> 5) & 0x1f;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            alu::State::new(b).step_move(s3, s2, s1, 0x1u128);
        }
        218 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x0u128);
        }
        219 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x1u128);
        }
        220 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = w & 0xff;
            alu::State::new(b).store_page(s1, s2, 0x1u128);
        }
        221 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x2u128);
        }
        222 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x3u128);
        }
        223 if w & 0xffe0 == 0x1800 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1820 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1840 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x2u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1860 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x3u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1880 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x4u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18a0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x5u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18c0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x6u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x18e0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x7u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1900 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x8u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1920 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x9u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1940 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xau128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1960 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xbu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1980 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xcu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19a0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xdu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19c0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xeu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x19e0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0xfu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a00 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x10u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a20 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x11u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a40 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x12u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a60 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x13u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1a80 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x14u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1aa0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x15u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ac0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x16u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ae0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x17u128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b40 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1au128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b60 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1bu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1b80 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1cu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1ba0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1du128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1bc0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1eu128, 0x2u128);
        }
        223 if w & 0xffe0 == 0x1be0 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x1fu128, 0x2u128);
        }
        224 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).reg_to_b(s2, s1);
        }
        225 if w & 0xfc1f == 0x5800 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x0u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5801 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5802 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x2u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5803 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x3u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5804 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x4u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5805 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x5u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5806 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x6u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5807 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x7u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5808 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x8u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5809 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x9u128, s1, next);
        }
        225 if w & 0xfc1f == 0x580a => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xau128, s1, next);
        }
        225 if w & 0xfc1f == 0x580b => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xbu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580c => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xcu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580d => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xdu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580e => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xeu128, s1, next);
        }
        225 if w & 0xfc1f == 0x580f => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0xfu128, s1, next);
        }
        225 if w & 0xfc1f == 0x5810 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x10u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5811 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x11u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5812 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x12u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5813 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x13u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5814 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x14u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5815 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x15u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5816 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x16u128, s1, next);
        }
        225 if w & 0xfc1f == 0x5817 => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x17u128, s1, next);
        }
        225 if w & 0xfc1f == 0x581a => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1au128, s1, next);
        }
        225 if w & 0xfc1f == 0x581b => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1bu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581c => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1cu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581d => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1du128, s1, next);
        }
        225 if w & 0xfc1f == 0x581e => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1eu128, s1, next);
        }
        225 if w & 0xfc1f == 0x581f => {
            let s1: u128 = (w >> 5) & 0x1f;
            alu::State::new(b).reg_copy(0x1fu128, s1, next);
        }
        226 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x1u128);
        }
        227 => {
            let s1: u128 = w & 0xff;
            let v2 = b.get(PAGE);
            let v3 = paged(b, v2, s1);
            let v4 = b.get(SV);
            data_write(b, v3, v4);
        }
        228 => {
            let s1: u128 = (w >> 5) & 0x3;
            alu::State::new(b).move_special(s1, 0x2u128);
        }
        229 => {
            let s1: u128 = (w >> 4) & 0x3;
            alu::State::new(b).move_special(s1, 0x3u128);
        }
        230 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_special(s1, 0x4u128);
        }
        237 => {
            let s1: u128 = w & 0xf;
            write(b, PRPAGE, s1);
        }
        238 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = w & 0x3;
            alu::State::new(b).program_store(s4, s2, s3, s1);
        }
        239 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).program_load(s1, s2, 0x0u128);
        }
        240 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = w & 0x1f;
            alu::State::new(b).program_load(s1, s2, 0x1u128);
        }
        241 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = (w >> 3) & 0x3;
            let s4: u128 = w & 0x7;
            alu::State::new(b).program_copy(s4, s3, s2, s1);
        }
        242 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).program_jump(s2, 0x1u128, next);
        }
        243 => {
            alu::State::new(b).fixed_copy(0x0u128);
        }
        244 => {
            alu::State::new(b).fixed_copy(0x1u128);
        }
        245 => {
            alu::State::new(b).fixed_copy(0x2u128);
        }
        246 => {
            alu::State::new(b).fixed_copy(0x3u128);
        }
        247 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x3u128);
        }
        248 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_low(s1, 0x4u128);
        }
        249 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x0u128);
        }
        250 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x1u128);
        }
        251 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_special(s1, 0x5u128);
        }
        252 => {
            let s1: u128 = (w >> 10) & 0x3;
            alu::State::new(b).move_special(s1, 0x6u128);
        }
        253 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x2u128);
        }
        254 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).low_status(s1, s2, 0x3u128);
        }
        255 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).status_memory(s1, s2, 0x0u128, 0x0u128);
        }
        256 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = w & 0x7;
            alu::State::new(b).status_memory(s1, s2, s3, 0x1u128);
        }
        257 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = w & 0x7;
            alu::State::new(b).status_memory(s1, s2, s3, 0x2u128);
        }
        258 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).status_memory(s1, s2, 0x0u128, 0x3u128);
        }
        259 => {
            let s1: u128 = (w >> 8) & 0x7;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            alu::State::new(b).status_memory(s2, s3, s1, 0x4u128);
        }
        260 => {
            let s1: u128 = (w >> 8) & 0x7;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            alu::State::new(b).status_memory(s2, s3, s1, 0x5u128);
        }
        265 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).program_jump(s2, 0x0u128, next);
        }
        266 => {
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).program_jump(s2, 0x0u128, next);
        }
        267 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = s1;
            alu::State::new(b).move_special(s2, 0x7u128);
        }
        268 => {
            alu::State::new(b).fixed_copy(0x4u128);
        }
        269 => {
            let s1: u128 = w & 0x1;
            let s2: u128 = s1;
            alu::State::new(b).move_special(s2, 0x8u128);
        }
        270 => {
            alu::State::new(b).fixed_copy(0x5u128);
        }
        271 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x4u128);
        }
        272 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_product(s1, 0x0u128);
        }
        273 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).move_product(s1, 0x1u128);
        }
        274 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x0u128);
        }
        275 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x1u128);
        }
        276 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x1;
            let s4: u128 = s3;
            alu::State::new(b).wide_move(s4, s1, s2, 0x2u128);
        }
        277 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).wide_move(s1, s2, s3, 0x3u128);
        }
        278 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).wide_move(s1, s2, s3, 0x4u128);
        }
        279 => {
            let s2: u128 = (w >> 8) & 0x3;
            alu::State::new(b).move_special(s2, 0x9u128);
        }
        280 => {
            alu::State::new(b).fixed_copy(0x6u128);
        }
        281 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x5u128);
        }
        282 => {
            let s1: u128 = w & 0x1f;
            alu::State::new(b).special_bus(s1, 0x6u128);
        }
        283 => {
            let v4 = b.get(SP);
            let v5 = data_read(b, v4);
            b.set(R6, v5);
        }
        284 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x3u128);
        }
        285 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = w & 0x7;
            alu::State::new(b).step_move(s2, s1, 0x0u128, 0x4u128);
        }
        286 => {
            let s1: u128 = (w >> 11) & 0x3;
            let s2: u128 = w & 0xff;
            alu::State::new(b).move_shift(s2, s1, 0x0u128, 0x0u128);
        }
        287 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (s3 << 2) | s2;
            let s5: u128 = s4;
            alu::State::new(b).move_shift(s5, s1, 0x0u128, 0x1u128);
        }
        288 => {
            let s1: u128 = (w >> 5) & 0x3;
            let s2: u128 = w & 0x1f;
            let s3: u128 = s2;
            alu::State::new(b).move_shift(s3, s1, 0x0u128, 0x2u128);
        }
        289 => {
            let s2: u128 = w & 0x3;
            alu::State::new(b).move_shift(0x0u128, s2, 0x0u128, 0x3u128);
        }
        290 => {
            let s1: u128 = (w >> 9) & 0x7;
            let s2: u128 = (w >> 5) & 0x3;
            let s3: u128 = w & 0x1f;
            let s4: u128 = s1;
            alu::State::new(b).move_shift(s4, s2, s3, 0x4u128);
        }
        291 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).high_y(s1, s2, s3);
        }
        292 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x0u128);
        }
        293 => {
            let s1: u128 = (w >> 3) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x1u128);
        }
        294 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s1, s2, s4, s3, 0x2u128);
        }
        295 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).pair_move(s2, s1, s4, s3, 0x3u128);
        }
        296 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).high_pair(s1, s2, s3, s4);
        }
        297 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s2, s1, s4, s3, 0x0u128);
        }
        298 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x1u128);
        }
        299 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x2u128);
        }
        300 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).exchange(s1, s2, s4, s3, 0x3u128);
        }
        301 => {
            let s1: u128 = (w >> 8) & 0x3;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x3;
            let s4: u128 = (s2 << 2) | s3;
            let s5: u128 = s4;
            alu::State::new(b).rounded(s5, s1, 0x0u128);
        }
        302 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = w & 0x7;
            let s4: u128 = (s3 << 2) | s2;
            let s5: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(s4, s5, 0x1u128);
        }
        303 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1f;
            let s3: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(s2, s3, 0x2u128);
        }
        304 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = (0x1u128 << 1) | s2;
            alu::State::new(b).rounded(s3, s4, 0x3u128);
        }
        305 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).rounded(0x0u128, s2, 0x4u128);
        }
        306 => {
            let s1: u128 = (w >> 5) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            alu::State::new(b).limit(s1, s2);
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
        310 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_move(s1, 0x0u128);
        }
        311 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_move(s1, 0x1u128);
        }
        312 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).vtr_move(s1, 0x2u128);
        }
        313 => {
            alu::State::new(b).vtr_move(0x0u128, 0x3u128);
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
        317 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x0u128);
        }
        318 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x1u128);
        }
        319 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x2u128);
        }
        320 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x3u128);
        }
        321 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x4u128);
        }
        322 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x5u128);
        }
        323 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = w & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x6u128);
        }
        324 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = w & 0x3;
            alu::State::new(b).min_max(s1, s2, 0x7u128);
        }
        325 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0xff;
            alu::State::new(b).div_step(s2, s1);
        }
        326 => {
            let s1: u128 = (w >> 2) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).square(s1, s2);
        }
        327 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x3;
            let s3: u128 = w & 0x3;
            alu::State::new(b).square_mem(s1, s2, s3);
        }
        328 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = w & 0x3;
            alu::State::new(b).square_mix(s1, s2);
        }
        329 => {
            let s2: u128 = w & 0x1;
            let s3: u128 = (w >> 1) & 0x3;
            let s4: u128 = s2;
            alu::State::new(b).compare(s3, s4);
        }
        330 => {
            alu::State::new(b).compare(0x0u128, 0x1u128);
        }
        331 => {
            alu::State::new(b).compare(0x1u128, 0x0u128);
        }
        332 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s3: u128 = s1;
            let s4: u128 = w & 0x3;
            alu::State::new(b).compare(s3, s4);
        }
        333 => {
            let s1: u128 = (w >> 4) & 0x1;
            alu::State::new(b).compare_prod(s1);
        }
        334 => {
            let s1: u128 = (w >> 8) & 0x1;
            alu::State::new(b).vtr_counter(s1, 0x0u128);
        }
        335 => {
            let s1: u128 = w & 0x1;
            alu::State::new(b).vtr_counter(s1, 0x1u128);
        }
        336 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).vtr_select(s1, s2, 0x0u128);
        }
        337 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).vtr_select(s1, s2, 0x1u128);
        }
        338 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x0u128);
        }
        339 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x1u128);
        }
        340 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x2u128);
        }
        341 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x3u128);
        }
        342 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x4u128);
        }
        343 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s2, s1, s3, s4, 0x5u128);
        }
        344 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x6u128);
        }
        345 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).vtr_store(s1, s2, s3, s4, 0x7u128);
        }
        346 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x0u128);
        }
        347 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x1u128);
        }
        348 => {
            let s1: u128 = (w >> 11) & 0x1;
            let s2: u128 = (w >> 10) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x2u128);
        }
        349 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            alu::State::new(b).vtr_pair(s1, s2, s3, s5, s4, 0x3u128);
        }
        350 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = s2;
            let s6: u128 = w & 0x3;
            alu::State::new(b).load_app(s4, s5, s6, 0x6u128);
        }
        351 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x6u128);
        }
        352 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 3) & 0x3;
            let s5: u128 = s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x7u128);
        }
        353 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x7u128);
        }
        354 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x0u128, 0x16u128);
        }
        355 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 8) & 0x3;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x1u128, 0x16u128);
        }
        356 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x16u128);
        }
        357 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x0u128, 0x17u128);
        }
        358 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = w & 0x1;
            let s3: u128 = s1;
            let s4: u128 = s2;
            alu::State::new(b).load_app(s3, s4, 0x1u128, 0x17u128);
        }
        359 => {
            let s1: u128 = (w >> 4) & 0x1;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s1;
            let s5: u128 = (0x1u128 << 1) | s2;
            let s6: u128 = s3;
            alu::State::new(b).load_app(s4, s5, s6, 0x17u128);
        }
        360 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = w & 0x1;
            alu::State::new(b).search_a(s2, s1);
        }
        361 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = w & 0x1;
            alu::State::new(b).search_ab(s1, s2, s3);
        }
        362 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            alu::State::new(b).search_mem(s2, s4, s3, s1);
        }
        363 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma(s2, 0x3d0u128);
        }
        364 => {
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mma(s2, 0x3d0u128);
        }
        365 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3c0u128);
        }
        366 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3c1u128);
        }
        367 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3e1u128);
        }
        368 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3d5u128);
        }
        369 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x3f5u128);
        }
        370 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3e9u128);
        }
        371 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x3d1u128);
        }
        372 => {
            let s1: u128 = (w >> 1) & 0x1;
            let s2: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma(s2, 0x1d0u128);
        }
        373 => {
            let s2: u128 = (w >> 5) & 0x3;
            alu::State::new(b).mma(s2, 0x1d0u128);
        }
        374 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1c0u128);
        }
        375 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1c1u128);
        }
        376 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1e1u128);
        }
        377 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1d5u128);
        }
        378 => {
            let s1: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma(s1, 0x1f5u128);
        }
        379 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1e9u128);
        }
        380 => {
            let s1: u128 = w & 0x3;
            alu::State::new(b).mma(s1, 0x1d1u128);
        }
        381 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2b5u128);
        }
        382 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1b5u128);
        }
        383 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2bdu128);
        }
        384 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1bdu128);
        }
        385 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2a1u128);
        }
        386 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1a1u128);
        }
        387 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2a9u128);
        }
        388 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1a9u128);
        }
        389 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2d5u128);
        }
        390 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1d5u128);
        }
        391 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2f5u128);
        }
        392 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1f5u128);
        }
        393 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2c1u128);
        }
        394 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1c1u128);
        }
        395 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x2e1u128);
        }
        396 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 5) & 0x1;
            let s3: u128 = (w >> 4) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x1e1u128);
        }
        397 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s1;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x9e1u128);
        }
        398 => {
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = (w >> 3) & 0x3;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x5e1u128);
        }
        399 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s1;
            let s6: u128 = s3;
            let s7: u128 = s2;
            let s8: u128 = (0x1u128 << 1) | s4;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xde1u128);
        }
        400 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xbc1u128);
        }
        401 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x7c1u128);
        }
        402 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xfc1u128);
        }
        403 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xbe1u128);
        }
        404 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x7e1u128);
        }
        405 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = (w >> 2) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0xfe1u128);
        }
        406 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3d1u128);
        }
        407 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f1u128);
        }
        408 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3c0u128);
        }
        409 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3e0u128);
        }
        410 => {
            let s1: u128 = (w >> 10) & 0x3;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s4;
            let s6: u128 = s3;
            let s7: u128 = s2;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3e1u128);
        }
        411 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 2) & 0x1;
            let s3: u128 = (w >> 1) & 0x1;
            let s4: u128 = w & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f5u128);
        }
        412 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3d0u128);
        }
        413 => {
            let s1: u128 = (w >> 4) & 0x3;
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            alu::State::new(b).mma_pair(s5, s6, s7, s1, 0x3f0u128);
        }
        414 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x3c2u128);
        }
        415 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = s2;
            let s6: u128 = s4;
            let s7: u128 = s3;
            let s8: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_pair(s5, s6, s7, s8, 0x3c3u128);
        }
        416 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).mma_pair(s2, s4, s3, s1, 0x3c1u128);
        }
        417 => {
            let s1: u128 = (w >> 6) & 0x3;
            let s2: u128 = (w >> 4) & 0x3;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).mma_pair(s2, s4, s3, s1, 0x3d5u128);
        }
        418 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = (w >> 1) & 0x3;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x0u128);
        }
        419 => {
            let s1: u128 = (w >> 3) & 0x1;
            let s2: u128 = (w >> 1) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x0u128);
        }
        420 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x1u128);
        }
        421 => {
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 8) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x1u128);
        }
        422 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1d5u128, 0x2u128);
        }
        423 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1f5u128, 0x2u128);
        }
        424 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1c1u128, 0x2u128);
        }
        425 => {
            let s2: u128 = (w >> 3) & 0x1;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (w >> 4) & 0x3;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x1e1u128, 0x2u128);
        }
        426 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3d5u128, 0x2u128);
        }
        427 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2d5u128, 0x2u128);
        }
        428 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3f5u128, 0x2u128);
        }
        429 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2f5u128, 0x2u128);
        }
        430 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3c1u128, 0x2u128);
        }
        431 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2c1u128, 0x2u128);
        }
        432 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x3e1u128, 0x2u128);
        }
        433 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 3) & 0x1;
            let s4: u128 = s2;
            let s5: u128 = s3;
            let s6: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_ar(s4, s5, s6, 0x2e1u128, 0x2u128);
        }
        434 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            alu::State::new(b).mma_store(s1, s3, s6, s7, s2, 0x3c1u128);
        }
        435 => {
            let s1: u128 = (w >> 6) & 0x1;
            let s2: u128 = (w >> 3) & 0x3;
            let s3: u128 = (w >> 2) & 0x1;
            let s4: u128 = (w >> 1) & 0x1;
            let s5: u128 = w & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            alu::State::new(b).mma_store(s1, s3, s6, s7, s2, 0x3d1u128);
        }
        436 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3d2u128);
        }
        437 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3d3u128);
        }
        438 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3c2u128);
        }
        439 => {
            let s1: u128 = (w >> 10) & 0x1;
            let s2: u128 = (w >> 9) & 0x1;
            let s3: u128 = (w >> 8) & 0x1;
            let s4: u128 = (w >> 3) & 0x1;
            let s5: u128 = (w >> 2) & 0x1;
            let s6: u128 = s4;
            let s7: u128 = s5;
            let s8: u128 = (0x1u128 << 1) | s1;
            alu::State::new(b).mma_store(s2, s3, s6, s7, s8, 0x3c3u128);
        }
        440 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 6) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = (0x1u128 << 1) | s3;
            alu::State::new(b).mma_counter(s1, s4, s5, 0x3d2u128);
        }
        441 => {
            let s1: u128 = (w >> 7) & 0x3;
            let s2: u128 = (w >> 6) & 0x1;
            let s3: u128 = w & 0x1;
            let s4: u128 = s2;
            let s5: u128 = (0x1u128 << 1) | s3;
            alu::State::new(b).mma_counter(s1, s4, s5, 0x3d3u128);
        }
        442 => {
            let s1: u128 = (w >> 8) & 0x1;
            let s2: u128 = (w >> 4) & 0x1;
            let s3: u128 = (w >> 2) & 0x3;
            let s4: u128 = w & 0x3;
            alu::State::new(b).add_high(s3, s4, s2, s1);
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
        72 => {
            let s1: u128 = (w >> 27) & 0x1;
            let s2: u128 = (w >> 24) & 0x7;
            let s3: u128 = (w >> 19) & 0x3;
            let s4: u128 = (w >> 16) & 0x7;
            let s5: u128 = w & 0xffff;
            alu::State::new(b).mul_load(s2, s4, s3, s5, s1);
        }
        80 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = (w >> 19) & 0x3;
            let s3: u128 = (w >> 16) & 0x7;
            let s4: u128 = w & 0xffff;
            alu::State::new(b).msu_load(s3, s2, s4, s1);
        }
        89 => {
            let s1: u128 = (w >> 16) & 0xff;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s2;
            alu::State::new(b).block_repeat(0x0u128, s1, s3, next);
        }
        90 => {
            let s1: u128 = (w >> 21) & 0x3;
            let s2: u128 = (w >> 16) & 0x1f;
            let s3: u128 = w & 0xffff;
            let s4: u128 = s2;
            let s5: u128 = (s1 << 16) | s3;
            alu::State::new(b).block_repeat(0x1u128, s4, s5, next);
        }
        91 => {
            let s1: u128 = (w >> 16) & 0x3;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (s1 << 16) | s2;
            alu::State::new(b).block_repeat(0x2u128, 0x0u128, s3, next);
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
        107 => {
            let s1: u128 = (w >> 20) & 0x3;
            let s2: u128 = (w >> 16) & 0xf;
            let s3: u128 = w & 0xffff;
            let s4: u128 = (s1 << 16) | s3;
            alu::State::new(b).call_direct(s4, 0x0u128, s2, next);
        }
        128 => {
            let s1: u128 = w & 0xffff;
            alu::State::new(b).push_imm(s1);
        }
        164 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = (0x4u128 << 3) | s1;
            let v4 = alu::State::new(b).bus(s3);
            let v5 = b.konst(Width::new(16), 0x0);
            let v6 = b.concat(v5, v4);
            let s7: i128 = s2 as i128;
            let v8 = b.konst(Width::new(128), (s7) as u128);
            let v9 = b.extract(v8, 0, Width::new(32));
            let v10 = b.bin(BinOp::LShr, v6, v9);
            let v11 = b.get(FLAGS);
            let v12 = b.extract(v11, 1, Width::new(15));
            let v13 = b.extract(v10, 0, Width::new(1));
            let v14 = b.concat(v12, v13);
            b.set(FLAGS, v14);
        }
        192 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).store_low(s1, s2, 0x0u128);
        }
        193 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).store_low(s1, s2, 0x1u128);
        }
        195 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_ax(s2, s1, 0x0u128);
        }
        203 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x0u128);
        }
        204 => {
            let s1: u128 = (w >> 16) & 0x1f;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_immediate(s2, s1, 0x1u128);
        }
        214 => {
            let s1: u128 = (w >> 24) & 0x1;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).load_ax(s2, s1, 0x1u128);
        }
        231 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x6u128);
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
        236 => {
            let s1: u128 = (w >> 16) & 0x7;
            let s2: u128 = w & 0xffff;
            let s3: u128 = s1;
            alu::State::new(b).load_immediate(s2, s3, 0x7u128);
        }
        261 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = b.get(REPC);
            data_write(b, v6, v7);
        }
        262 => {
            let s1: u128 = (w >> 16) & 0xf;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).status_offset(s1, s2, 0x0u128);
        }
        263 => {
            let s4: u128 = w & 0xffff;
            let v5 = b.get(R7);
            let v6 = offset(b, v5, s4);
            let v7 = data_read(b, v6);
            b.set(REPC, v7);
        }
        264 => {
            let s1: u128 = (w >> 16) & 0xf;
            let s2: u128 = w & 0xffff;
            alu::State::new(b).status_offset(s1, s2, 0x1u128);
        }
        _ => return false,
    }
    true
}
