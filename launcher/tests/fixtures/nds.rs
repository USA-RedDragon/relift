use relift_nds_formats::synth;

pub fn cartridge() -> Vec<u8> {
    let mut spec = synth::Spec::default();
    spec.arm9.entry = spec.arm9.ram;
    spec.arm7.ram = 0x0380_0000;
    spec.arm7.entry = spec.arm7.ram;
    spec.arm7.autoloads.clear();
    let mut rom = synth::rom(&spec);
    let mut code = |header: usize, words: &[u32]| {
        let offset = u32::from_le_bytes(rom[header..header + 4].try_into().unwrap()) as usize;
        for (slot, word) in rom[offset..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            slot.copy_from_slice(&word.to_le_bytes());
        }
    };
    // ARM9: spin until power-off.
    code(0x20, &[0xeaff_fffe]);

    // ARM7: select power register 0 over SPI, wait for BUSY to clear,
    // then write bit 6. Only the guest's power-off should end the run.
    code(
        0x30,
        &[
            0xe3a00301, 0xe2800d07, // r0 = 0x040001c0 (SPICNT)
            0xe3a01b22, 0xe1c010b0, // SPICNT = 0x8800
            0xe3a01000, 0xe1c010b2, // SPIDATA = 0
            0xe1d010b0, 0xe3110080, 0x1afffffc, // while (SPICNT & 0x80) {}
            0xe3a01902, 0xe1c010b0, // SPICNT = 0x8000
            0xe3a01040, 0xe1c010b2, // SPIDATA = 0x40
            0xeafffffe,
        ],
    );
    synth::fix_crcs(&mut rom);
    rom
}
