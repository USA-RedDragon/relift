use relift_emit::Output;
use relift_segacd::{lift_bios, lift_boot, lift_mode1};
use relift_segacd_analyze::{BIOS_LEN, SP_BASE};

fn write_words(image: &mut [u8], address: usize, words: &[u16]) {
    for (slot, word) in image[address..address + words.len() * 2]
        .as_chunks_mut::<2>()
        .0
        .iter_mut()
        .zip(words)
    {
        slot.copy_from_slice(&word.to_be_bytes());
    }
}

fn boot_rom() -> Vec<u8> {
    let mut image = vec![0; BIOS_LEN as usize];
    write_words(&mut image, 0, &[0x00ff, 0xff00, 0x0000, 0x0200]);
    let mut main = vec![0x13fc, 2, 0x00a1, 0x2001];
    for (addr, data) in [
        (0x0000, 0x0000_2000u32),
        (0x0004, 0x0000_0200),
        (0x0200, 0x4eb9_0000),
        (0x0204, 0x5f22_60fe),
        (0x0300, 0x31fc_cafe),
        (0x0304, 0x8020_4e75),
        (0x5f22, 0x4ef9_0000),
        (0x5f26, 0x0300_0000),
    ] {
        main.extend([0x23fc, (data >> 16) as u16, data as u16, 0x0002, addr]);
    }
    main.extend([0x13fc, 1, 0x00a1, 0x2001, 0x60fe]);
    write_words(&mut image, 0x200, &main);
    image
}

fn contains(output: &Output, needle: &str) -> bool {
    output.files.iter().any(|file| file.text.contains(needle))
}

#[test]
fn the_uploaded_bios_has_its_own_68000_unit_and_bus_calls() {
    let lifted = lift_bios(&boot_rom()).expect("the authored boot ROM lifts");
    assert!(lifted.report.main.instructions.contains_key(&0x200));
    assert!(lifted.report.sub.instructions.contains_key(&0x200));
    assert_eq!(lifted.report.jump_table[&0x5f22].target, 0x300);
    assert_eq!(lifted.main.undefined + lifted.sub.undefined, 0);
    assert!(contains(&lifted.main, "rl_unit_segacd_main"));
    assert!(contains(&lifted.sub, "rl_unit_segacd_sub"));
    assert!(contains(&lifted.main, "md_main_write("));
    assert!(contains(&lifted.sub, "segacd_sub_write("));
    assert!(!contains(&lifted.main, "segacd_sub_write("));
    assert!(!contains(&lifted.sub, "md_main_write("));
}

fn overlapping_boot_rom() -> Vec<u8> {
    let mut image = vec![0; BIOS_LEN as usize];
    write_words(&mut image, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    let mut main = vec![0x13fc, 2, 0x00a1, 0x2001];
    for (address, size) in [(0u32, 0x5400), (0x6000, 0x800), (0x18000, 0x8000)] {
        let source = address + if address < 0x18000 { 0x800 } else { 0 };
        let target = address + 0x20000;
        main.extend([
            0x41f9,
            (source >> 16) as u16,
            source as u16,
            0x43f9,
            (target >> 16) as u16,
            target as u16,
            0x303c,
            size / 2 - 1,
            0x32d8,
            0x51c8,
            0xfffc,
        ]);
    }
    main.extend([0x13fc, 1, 0x00a1, 0x2001, 0x60fe]);
    write_words(&mut image, 0x200, &main);
    write_words(&mut image, 0x800, &[0, 0x2000, 0, 0x200]);
    write_words(&mut image, 0xa00, &[0x4eb8, 0x6000, 0x60fe]);
    write_words(&mut image, 0x6800, &[0x4eb8, 0x6030, 0x4e75]);
    write_words(&mut image, 0x6830, &[0x4eb9, 1, 0x8000, 0x4e75]);
    write_words(&mut image, 0x18000, &[0x31fc, 0xcafe, 0x8020, 0x4e75]);
    image
}

#[test]
fn lifts_both_sub_programs_with_shorter_and_longer_disc_payloads() {
    for len in [0x400, 0xc00] {
        let mut sp = vec![0; len];
        sp[..12].copy_from_slice(b"MAIN    SUB\0");
        write_words(&mut sp, 0x18, &[0, 0x20, 0, 0, 0x10, 0]);
        write_words(&mut sp, 0x30, &[0x31fc, 0x600d, 0x8022, 0x4e75]);
        let lifted = lift_boot(&overlapping_boot_rom(), &[], 0, &sp, 0)
            .expect("the released BIOS and replacement disc SP both lift");
        let release = lifted.report.sub_release.as_ref().unwrap();
        assert!(release.instructions.contains_key(&0x18000));
        let overlay = lifted.sub_overlay.as_ref().unwrap();
        assert_eq!(overlay.resident[&0x6030], [0x4e, 0xb9, 0, 1, 0x80, 0]);
        assert_eq!(
            overlay.replacement[&0x6030],
            [0x31, 0xfc, 0x60, 0x0d, 0x80, 0x22]
        );
    }
}

#[test]
fn bios_build_refuses_wrong_size_and_a_main_rom_that_never_uploads() {
    assert!(lift_bios(&[0; 8]).unwrap_err().contains("128 KiB"));
    let mut rom = boot_rom();
    write_words(&mut rom, 0x200, &[0x60fe]);
    assert!(lift_bios(&rom).unwrap_err().contains("sub BIOS upload"));
}

#[test]
fn mode1_cartridge_preserves_the_recovered_prg_image_outside_the_module() {
    let mut cart = vec![0; 0x1000];
    write_words(&mut cart, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    cart[0x100..0x110].copy_from_slice(b"SEGA GENESIS    ");
    write_words(&mut cart, 0x200, &[0x60fe]);
    let mut module = vec![0; 0x400];
    module[..12].copy_from_slice(b"MAIN    SUB\0");
    write_words(&mut module, 0x18, &[0, 0x20, 0, 0, 0x10, 0]);
    write_words(&mut module, 0x30, &[0x4eb9, 1, 0x8000, 0x4e75]);

    let (bios, cart) = lift_mode1(&overlapping_boot_rom(), cart, &module).unwrap();
    assert!(bios.report.sub.instructions.contains_key(&0x18000));
    let mut expected = bios.report.sub_image.unwrap().bytes;
    let start = SP_BASE as usize;
    expected[start..start + module.len()].copy_from_slice(&module);
    assert_eq!(
        cart.len() - 0x1000,
        expected.len(),
        "analyzed PRG-RAM tail is missing"
    );
    assert!(
        cart[0x1000..] == expected,
        "cartridge PRG-RAM differs from the analyzed image"
    );
}

fn command_cartridge(tail: &[u16]) -> Vec<u8> {
    let mut cart = vec![0; 0x1000];
    write_words(&mut cart, 0, &[0x00ff, 0xff00, 0, 0x0200]);
    cart[0x100..0x110].copy_from_slice(b"SEGA GENESIS    ");
    let mut main = vec![0x13fc, 2, 0xa1, 0x2001, 0x41f9, 0, 0x1000];
    for bank in 0..4 {
        main.extend([
            0x33fc,
            bank << 6,
            0xa1,
            0x2002,
            0x43f9,
            0x42,
            0,
            0x303c,
            0xffff,
            0x32d8,
            0x51c8,
            0xfffc,
        ]);
    }
    main.extend([0x33fc, 0, 0xa1, 0x2002]);
    main.extend_from_slice(tail);
    write_words(&mut cart, 0x200, &main);
    cart
}

fn command_upload() -> Vec<u8> {
    let mut rom = overlapping_boot_rom();
    write_words(
        &mut rom,
        0xa00,
        &[
            0x7000, 0x3039, 0x00ff, 0x8012, 0x31fc, 0x4ef9, 0x5f28, 0x21c0, 0x5f2a, 0x4ef8, 0x5f28,
        ],
    );
    write_words(&mut rom, 0xb00, &[0x4e75]);
    rom
}

#[test]
fn mode1_uses_only_a_stable_cartridge_command_for_sub_startup() {
    let cart = command_cartridge(&[
        0x33fc, 0x0300, 0xa1, 0x2012, 0x13fc, 1, 0xa1, 0x2001, 0x60fe,
    ]);
    let (bios, _) = lift_mode1(&command_upload(), cart, &[0; 0x40]).unwrap();
    assert_eq!(
        bios.report.sub_stubs,
        std::collections::BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])]),
        "{:?}",
        bios.report.sub_stub_counts
    );
}

#[test]
fn mode1_refuses_partial_and_cross_port_command_reads() {
    let cart = command_cartridge(&[
        0x33fc, 0x0300, 0xa1, 0x2012, 0x33fc, 0x0300, 0xa1, 0x2014, 0x13fc, 1, 0xa1, 0x2001, 0x60fe,
    ]);
    for opcode in [0x1039, 0x2039] {
        let mut upload = command_upload();
        write_words(&mut upload, 0xa02, &[opcode]);
        let (bios, _) = lift_mode1(&upload, cart.clone(), &[0; 0x40]).unwrap();
        assert!(bios.report.sub_stubs.is_empty());
        assert_eq!(
            bios.report
                .sub_stub_counts
                .get("hardware or external input"),
            Some(&1)
        );
    }
}

#[test]
fn mode1_refuses_unproved_main_commands() {
    let publish = [0x33fc, 0x0300, 0xa1, 0x2012];
    let release = [0x13fc, 1, 0xa1, 0x2001];
    let idle = [0x60fe];
    for tail in [
        [&release[..], &publish, &idle].concat(),
        [&[0x13fc, 3, 0xa1, 0x2012][..], &release, &idle].concat(),
        [&[0x33fc, 0x0300, 0xa1, 0x2022][..], &release, &idle].concat(),
        [&publish[..], &[0x13fc, 2, 0xa1, 0x2001], &release, &idle].concat(),
        [
            &publish[..],
            &release,
            &[0x4a79, 0xa1, 0x2020, 0x67f8],
            &publish,
            &idle,
        ]
        .concat(),
        [&publish[..], &release, &[0x4ed0]].concat(),
    ] {
        let (bios, _) =
            lift_mode1(&command_upload(), command_cartridge(&tail), &[0; 0x40]).unwrap();
        assert!(bios.report.sub_stubs.is_empty());
        assert_eq!(
            bios.report
                .sub_stub_counts
                .get("hardware or external input"),
            Some(&1)
        );
    }
}
