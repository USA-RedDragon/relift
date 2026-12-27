use relift_emit::Output;
use relift_segacd::lift_bios;
use relift_segacd_analyze::BIOS_LEN;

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

#[test]
fn bios_build_refuses_wrong_size_and_a_main_rom_that_never_uploads() {
    assert!(lift_bios(&[0; 8]).unwrap_err().contains("128 KiB"));
    let mut rom = boot_rom();
    write_words(&mut rom, 0x200, &[0x60fe]);
    assert!(lift_bios(&rom).unwrap_err().contains("sub BIOS upload"));
}
