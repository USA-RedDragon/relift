use relift_objfile::{Machine, WordSize, elf};

#[test]
fn mips32_elf_uses_a_known_machine_in_both_byte_orders() {
    for big in [false, true] {
        let mut image = [0u8; 52];
        image[..7].copy_from_slice(&[0x7f, b'E', b'L', b'F', 1, 1 + u8::from(big), 1]);
        for (offset, value) in [(16, 2u16), (18, 8), (40, 52)] {
            let bytes = if big {
                value.to_be_bytes()
            } else {
                value.to_le_bytes()
            };
            image[offset..offset + 2].copy_from_slice(&bytes);
        }
        let object = elf::parse(&image).expect("well-formed static MIPS32 ELF header");
        assert_eq!(object.word_size, WordSize::Bits32);
        assert_ne!(object.machine, Machine::Other(8));
    }
}
