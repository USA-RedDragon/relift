use relift_nds_analyze::{Loc, Program};
use relift_nds_formats::Rom;

const RET: u32 = 0xE12F_FF1E;
const NTR9: [u32; 2] = [0x01FF_8020, 0x0200_1000];
const NTR7: [u32; 2] = [0x0238_1000, 0x0380_0100];
const TWL: [u32; 2] = [0x0240_0100, 0x02E8_0100];

fn put(image: &mut [u8], at: usize, words: &[u32]) {
    for (slot, &word) in image[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
        *slot = word.to_le_bytes();
    }
}

fn authored() -> Vec<u8> {
    let mut image = vec![0; 0x4400];
    image[0x12] = 2;
    for (i, (base, ntr, twl_base, magic, size)) in [
        (0x0200_8000, NTR9, 0x0240_0000, 0x3944_4F4D, 40),
        (0x0238_0000, NTR7, 0x02E8_0000, 0x3744_4F4D, 32),
    ]
    .into_iter()
    .enumerate()
    {
        let off = 0x4000 + i * 0x100;
        let off_i = 0x4200 + i * 0x100;
        let twl = TWL[i];
        put(&mut image, 0x20 + i * 0x10, &[off as u32, base, base, 0x80]);
        put(
            &mut image,
            0x1C0 + i * 0x10,
            &[off_i as u32, 0, twl_base, 0x40],
        );
        put(
            &mut image,
            off,
            &[
                0xEA00_0000 | (size / 4 - 1),
                magic,
                size << 16 | 1,
                base + 0x50,
                base + 0x58,
                base + 0x70,
                twl_base + 0x20,
                twl_base + 0x24,
                twl_base + 0x30,
            ],
        );
        put(&mut image, off + 4 + size as usize, &[0xE51F_F004, ntr[1]]);
        put(
            &mut image,
            off + 0x50,
            &[
                RET,
                RET,
                ntr[0],
                ntr[0] + 4,
                ntr[0] + 8,
                ntr[1],
                ntr[1] + 4,
                ntr[1] + 4,
            ],
        );
        put(&mut image, off_i + 0x20, &[RET, twl, twl + 4, twl + 8]);
    }
    image
}

#[test]
fn calico_maps_each_cpu_and_mode() {
    let image = authored();
    let rom = Rom::parse(&image).unwrap();
    for twl in [false, true] {
        let p = Program::read_for(&rom, twl).unwrap();
        let reports = p.analyze(1, &|_| {});
        for (i, ntr) in [NTR9, NTR7].into_iter().enumerate() {
            assert!(
                reports[i]
                    .report
                    .functions
                    .contains_key(&Loc::rom(ntr[1], false))
            );
            for addr in ntr {
                assert_eq!(
                    p.processors[i]
                        .segments
                        .iter()
                        .find(|(base, _)| *base == addr)
                        .unwrap()
                        .1,
                    RET.to_le_bytes()
                );
            }
            assert_eq!(
                p.processors[i]
                    .segments
                    .iter()
                    .any(|(base, _)| *base == TWL[i]),
                twl
            );
        }
    }
}

fn copied_itcm_kernels(writer_store: u32) -> Vec<u8> {
    const FILE: usize = 0x4000;
    const BASE: u32 = 0x0200_8000;
    const ITCM: u32 = 0x01FF_8820;
    let mut image = vec![0; 0x4400];
    put(&mut image, 0x20, &[FILE as u32, BASE, BASE, 0x200]);
    put(&mut image, 0x30, &[0x4300, 0x0380_0000, 0x0380_0000, 4]);
    put(&mut image, 0x4300, &[RET]);
    put(
        &mut image,
        FILE,
        &[
            0xEA00_0009,
            0x3944_4F4D,
            0x0028_0001,
            BASE + 0x1A0,
            BASE + 0x180,
            BASE + 0x18C,
        ],
    );
    put(
        &mut image,
        FILE + 0x2C,
        &[
            0xE92D_4010,
            0xE3A0_4301,
            0xE1D4_30B0,
            0xE203_3003,
            0xE59F_4038,
            0xE794_1103,
            0xE59F_4034,
            0xE794_2103,
            0xE042_2001,
            0xE352_000C,
            0x8A00_0003,
            0xE59F_0024,
            0xEB00_0019,
            0xE59F_401C,
            0xE12F_FF34,
            0xE8BD_8010,
        ],
    );
    put(&mut image, FILE + 0x7C, &[BASE + 0x90, BASE + 0xA0, ITCM]);
    put(
        &mut image,
        FILE + 0x90,
        &[BASE + 0x110, BASE + 0x130, BASE + 0x150],
    );
    put(
        &mut image,
        FILE + 0xA0,
        &[BASE + 0x118, BASE + 0x13C, BASE + 0x160],
    );
    put(
        &mut image,
        FILE + 0xC8,
        &[0xE491_3004, writer_store, 0xE252_2004, 0x1AFF_FFFB, RET],
    );
    put(&mut image, FILE + 0x110, &[0xE3A0_0001, RET]);
    put(&mut image, FILE + 0x130, &[0xE3A0_0002, 0xE280_0003, RET]);
    put(
        &mut image,
        FILE + 0x150,
        &[0xE3A0_0003, 0xE280_0004, 0xE280_0005, RET],
    );
    put(
        &mut image,
        FILE + 0x180,
        &[ITCM - 4, ITCM + 0x20, ITCM + 0x20],
    );
    put(&mut image, FILE + 0x1A0, &[RET]);
    image
}

#[test]
fn calico_finds_proven_copies_into_initialized_itcm() {
    let image = copied_itcm_kernels(0xE480_3004);
    let rom = Rom::parse(&image).unwrap();
    let program = Program::read_for(&rom, false).unwrap();
    let reports = program.analyze(1, &|_| {});
    let report = &reports[0].report;
    let dst = 0x01FF_8820;
    let mut found: Vec<_> = report
        .functions
        .keys()
        .filter_map(|loc| {
            let copy = report.copies.get(usize::from(loc.copy?))?;
            (loc.addr == dst && !loc.thumb).then_some((copy.dst, copy.bytes.as_ref()))
        })
        .collect();
    found.sort_unstable();
    let base = 0x4000;
    assert_eq!(
        found,
        [
            (dst, &image[base + 0x110..base + 0x118]),
            (dst, &image[base + 0x130..base + 0x13C])
        ],
        "each function needs the exact bytes written to ITCM"
    );
}

#[test]
fn calico_does_not_invent_copies_from_a_writer_that_misses_itcm_entry() {
    let image = copied_itcm_kernels(0xE5A0_3004);
    let rom = Rom::parse(&image).unwrap();
    let reports = Program::read_for(&rom, false).unwrap().analyze(1, &|_| {});
    let dst = 0x01FF_8820;
    assert!(
        !reports[0]
            .report
            .functions
            .keys()
            .any(|l| l.addr == dst && l.copy.is_some())
    );
}

#[test]
fn calico_bss_masks_stale_file_code() {
    let mut image = authored();
    let ntr_bss = 0x0200_8074;
    let twl_bss = 0x0240_0008;
    put(&mut image, 0x4044, &[ntr_bss, twl_bss]);
    put(&mut image, 0x4074, &[0xE3A0_002A, RET]);
    put(&mut image, 0x4058, &[ntr_bss, ntr_bss, ntr_bss + 8]);
    put(&mut image, 0x4208, &[0xE3A0_002B, RET]);
    put(&mut image, 0x4224, &[twl_bss, twl_bss, twl_bss + 8]);
    let rom = Rom::parse(&image).unwrap();
    let ds = Program::read_for(&rom, false).unwrap();
    let dsi = Program::read_for(&rom, true).unwrap();
    for (p, addresses) in [(&ds, &[ntr_bss][..]), (&dsi, &[ntr_bss, twl_bss][..])] {
        let r = p.analyze(1, &|_| {});
        for &addr in addresses {
            assert!(
                !p.processors[0].segments.iter().any(|(base, bytes)| {
                    addr.checked_sub(*base)
                        .is_some_and(|off| (off as usize) < bytes.len())
                }),
                "cleared span remains visible at {addr:08x}"
            );
            assert!(
                !r[0]
                    .report
                    .instructions()
                    .contains_key(&Loc::rom(addr, false))
            );
        }
        assert!(
            r[0].report
                .instructions()
                .contains_key(&Loc::rom(NTR9[1], false))
        );
    }
}

#[test]
fn calico_lifts_the_final_irq_vector_at_its_low_address() {
    let mut image = authored();
    put(&mut image, 0x2C, &[0x100]);
    put(&mut image, 0x400C, &[0x0200_8080, 0x0200_80B0, 0x0200_80BC]);
    put(&mut image, 0x4098, &[0xEA7F_E000, 0, RET]);
    put(&mut image, 0x40B0, &[0x01FF_8000, 0x01FF_8024, 0x01FF_8024]);
    let rom = Rom::parse(&image).unwrap();
    let program = Program::read(&rom).unwrap();
    assert!(
        program.processors[0]
            .segments
            .iter()
            .any(|(a, data)| *a == 0x18 && data == &0xEA7F_E000u32.to_le_bytes()),
        "{:?}",
        program.processors[0]
            .segments
            .iter()
            .map(|(a, b)| (*a, b.len()))
            .collect::<Vec<_>>()
    );
    assert!(
        program.units[0].roots.contains(&Loc::rom(0x18, false)),
        "{:?}",
        program.units[0].roots
    );
    let reports = program.analyze(1, &|_| {});
    let functions = &reports[0].report.functions;
    assert!(functions.contains_key(&Loc::rom(0x18, false)));
    assert!(
        reports[0]
            .report
            .instructions()
            .contains_key(&Loc::rom(0x01FF_8020, false))
    );
}

#[test]
fn calico_relocated_data_table_names_arm_and_thumb_entries() {
    let mut image = authored();
    image[0x4000..0x4100].fill(0);
    put(&mut image, 0x24, &[0x0200_8080]);
    put(&mut image, 0x2C, &[0x100]);
    put(
        &mut image,
        0x4080,
        &[
            0xEA00_0009,
            0x3944_4F4D,
            0x0028_0001,
            0x0200_8010,
            0x0200_8070,
            0x0200_807C,
        ],
    );
    put(&mut image, 0x40AC, &[RET]);
    put(
        &mut image,
        0x4010,
        &[0xE3A0_002A, RET, 0, 0x4770_202B, 0xFFFF_FFFF],
    );
    put(&mut image, 0x4060, &[0x0200_7FC0, 0x0200_7FCD, 0x0200_7FD0]);
    put(&mut image, 0x4070, &[0x0200_7FC0, 0x0200_8020, 0x0200_8020]);
    let rom = Rom::parse(&image).unwrap();
    let reports = Program::read(&rom).unwrap().analyze(1, &|_| {});
    let functions = &reports[0].report.functions;
    assert!(functions.contains_key(&Loc::rom(0x0200_7FC0, false)));
    assert!(functions.contains_key(&Loc::rom(0x0200_7FCC, true)));
    assert!(!functions.contains_key(&Loc::rom(0x0200_7FD0, false)));
}

#[test]
fn calico_keeps_both_modes_in_a_cpsr_reading_arm7_function() {
    calico_arm7_mode_paths(0xE10F_3000);
}

#[test]
fn calico_keeps_both_modes_in_an_spsr_reading_arm7_function() {
    calico_arm7_mode_paths(0xE14F_3000);
}

fn calico_arm7_mode_paths(read_status: u32) {
    let code = 0x0380_0100;
    let irq = Loc::rom(code + 0x34, false);
    let normal = Loc::rom(code + 0x3C, false);
    let mut image = authored();
    put(&mut image, 0x3C, &[0x100]);
    put(&mut image, 0x4124, &[0xE51F_F004, code]);
    put(&mut image, 0x410C, &[0x0238_0080, 0x0238_00D0, 0x0238_00DC]);
    put(
        &mut image,
        0x4180,
        &[
            0xE92D_4000,
            0xEB00_0005,
            0xE8BD_8000,
            0,
            0,
            0,
            0,
            0,
            0xE92D_4000,
            read_status,
            0xE203_301F,
            0xE353_0012,
            0x1A00_0001,
            0xE3A0_002A,
            0xE8BD_8000,
            0xE3A0_0055,
            0xE8BD_8000,
            0xFFFF_FFFF,
            code + 0x20,
        ],
    );
    put(&mut image, 0x41D0, &[code, code + 76, code + 76]);
    let rom = Rom::parse(&image).unwrap();
    let reports = Program::read(&rom).unwrap().analyze(1, &|_| {});
    let instructions = reports[1].report.instructions();
    assert!(instructions.contains_key(&normal));
    assert!(instructions.contains_key(&irq));
    assert!(!instructions.contains_key(&Loc::rom(code + 0x44, false)));
}

#[test]
fn calico_recovers_a_saved_arm7_pc_with_a_banked_context() {
    let code = 0x0380_0100;
    let resume = Loc::rom(code + 0x20, false);
    for banked_save in [true, false] {
        let mut image = authored();
        put(&mut image, 0x3C, &[0x100]);
        put(&mut image, 0x4124, &[0xE51F_F004, code]);
        put(&mut image, 0x410C, &[0x0238_0080, 0x0238_00D0, 0x0238_00DC]);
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
                0xE3A0_0044,
                0xE3A0_0022,
                RET,
            ],
        );
        put(&mut image, 0x41D0, &[code, code + 40, code + 40]);
        let rom = Rom::parse(&image).unwrap();
        let reports = Program::read(&rom).unwrap().analyze(1, &|_| {});
        assert!(reports[1].report.instructions().contains_key(&resume));
        assert_eq!(
            reports[1].resumes.get(&resume).copied(),
            banked_save.then(|| Loc::rom(code, false))
        );
    }
}

#[test]
fn calico_rejects_malformed_load_lists_by_name() {
    for (at, value, twl, list) in [
        (0x4000 + 20, 0x0200_805A, false, "MOD9 NTR"),
        (0x4100 + 0x5C, 0x0238_0FFC, false, "MOD7 NTR"),
        (0x4100 + 28, 0x02E8_0044, true, "MOD7 TWL"),
        (0x4200 + 0x2C, 0x0240_0100, true, "MOD9 TWL"),
    ] {
        let mut image = authored();
        put(&mut image, at, &[value]);
        let rom = Rom::parse(&image).unwrap();
        let err = Program::read_for(&rom, twl).unwrap_err().to_string();
        assert!(err.contains(list), "{err}");
    }
}
