use relift_objfile::synth::{Builder, SegmentSpec};
use relift_objfile::{Machine, WordSize, elf};

#[test]
fn rv64_elf_uses_a_known_machine() {
    let address = 0x10_000;
    let image = Builder {
        machine: 243,
        entry: address,
        segments: vec![SegmentSpec {
            addr: address,
            data: vec![0x73, 0, 0, 0],
            mem_size: 4,
            flags: 5,
        }],
        ..Builder::default()
    }
    .build();
    let object = elf::parse(&image).expect("well-formed static RV64 ELF");
    assert_eq!(object.word_size, WordSize::Bits64);
    assert_eq!(object.entry, address);
    assert_ne!(object.machine, Machine::Other(243));
}
