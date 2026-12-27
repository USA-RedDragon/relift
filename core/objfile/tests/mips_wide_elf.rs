use relift_objfile::{WordSize, elf};

fn put16(image: &mut [u8], at: usize, v: u16, big: bool) {
    image[at..at + 2].copy_from_slice(&if big {
        v.to_be_bytes()
    } else {
        v.to_le_bytes()
    });
}

fn put32(image: &mut [u8], at: usize, v: u32, big: bool) {
    image[at..at + 4].copy_from_slice(&if big {
        v.to_be_bytes()
    } else {
        v.to_le_bytes()
    });
}

fn image(big: bool, n64: bool, flags: u32) -> Vec<u8> {
    let (class, header_size, flags_at) = if n64 { (2, 64, 48) } else { (1, 52, 36) };
    let mut image = vec![0u8; header_size];
    image[..7].copy_from_slice(&[0x7f, b'E', b'L', b'F', class, 1 + u8::from(big), 1]);
    put16(&mut image, 16, 2, big);
    put16(&mut image, 18, 8, big);
    put32(&mut image, 20, 1, big);
    put32(&mut image, flags_at, flags, big);
    put16(&mut image, flags_at + 4, if n64 { 64 } else { 52 }, big);
    image
}

#[test]
fn mips_elf_class_and_abi2_distinguish_o32_n32_and_n64() {
    for (big, o32, n32, n64) in [
        (true, "Mips32", "MipsN32", "Mips64"),
        (false, "Mips32El", "MipsN32El", "Mips64El"),
    ] {
        for (is_n64, flags, machine, width) in [
            (false, 0x7000_1001, o32, WordSize::Bits32),
            (false, 0x8000_0021, n32, WordSize::Bits32),
            (true, 0x8000_0001, n64, WordSize::Bits64),
        ] {
            let object = elf::parse(&image(big, is_n64, flags)).expect("well-formed MIPS ELF");
            assert_eq!(object.word_size, width);
            assert_eq!(format!("{:?}", object.machine), machine, "flags {flags:#x}");
        }
    }
}
