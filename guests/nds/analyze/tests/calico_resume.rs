use relift_nds_analyze::{Loc, Program, UnitId};
use relift_nds_formats::{Cpu, Rom};

fn put(image: &mut [u8], at: usize, words: &[u32]) {
    for (slot, word) in image[at..].chunks_exact_mut(4).zip(words) {
        slot.copy_from_slice(&word.to_le_bytes());
    }
}

#[test]
fn packed_context_reaches_a_disconnected_continuation() {
    let base = 0x023B_0000;
    let code = 0x0380_0300;
    let entry = Loc::rom(code, false);
    let resume = Loc::rom(code + 0x20, false);
    for banked_save in [true, false] {
        let mut image = vec![0; 0x4200];
        put(
            &mut image,
            0x20,
            &[
                0x4000,
                0x0200_6000,
                0x0200_6000,
                4,
                0x4100,
                base,
                base,
                0x100,
            ],
        );
        put(&mut image, 0x4000, &[0xE12F_FF1E]);
        put(
            &mut image,
            0x4100,
            &[
                0xEA00_0007,
                0x3744_4F4D,
                0x0020_0001,
                base + 0x80,
                base + 0xD0,
                base + 0xDC,
            ],
        );
        put(&mut image, 0x4124, &[0xE51F_F004, code]);
        put(
            &mut image,
            0x4180,
            &[
                0xE10F_C000,
                0xE28F_2014,
                0xE3A0_3012,
                0xE321_F0D3,
                if banked_save {
                    0xE940_7FF0
                } else {
                    0xE1A0_0000
                },
                0xE880_200C,
                0xE121_F00C,
                0xE12F_FF11,
                0xE3A0_0022,
                0xE12F_FF1E,
            ],
        );
        put(&mut image, 0x41D0, &[code, code + 40, code + 40]);
        let rom = Rom::parse(&image).unwrap();
        let reports = Program::read(&rom).unwrap().analyze(1, &|_| {});
        let arm7 = reports
            .iter()
            .find(|u| u.id == UnitId::Static(Cpu::Arm7))
            .unwrap();
        let f = &arm7.report.functions[&entry];
        assert_eq!(f.instructions.contains_key(&resume), banked_save);
        assert_eq!(arm7.resumes.get(&resume), banked_save.then_some(&entry));
        assert!(!arm7.report.functions.contains_key(&resume));
    }
}
