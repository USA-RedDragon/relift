use relift_wiiu::program::{Error, Program};
use relift_wiiu_formats::reloc::R_PPC_DTPMOD32;
use relift_wiiu_formats::synth::{self, Rel, Spec};

#[test]
fn distant_read_only_sections_are_packed_by_virtual_address() {
    let rpx = synth::build(&Spec {
        text: 0x4e80_0020u32.to_be_bytes().to_vec(),
        ..Spec::default()
    });
    let mut program = Program::load(&rpx).unwrap();
    let base = program.image.entry;
    for delta in [0x200000u32, 0x100000] {
        program
            .image
            .segments
            .push(relift_wiiu_formats::rpx::Segment {
                name: ".rodata".into(),
                addr: base + delta,
                data: delta.to_be_bytes().to_vec(),
                exec: false,
                write: false,
            });
    }
    let m = program.module();
    assert_eq!(m.image.len(), 12);
    assert_eq!(
        m.bytes_at(base.into()),
        Some(&0x4e80_0020u32.to_be_bytes()[..])
    );
    assert_eq!(m.bytes_at(u64::from(base) + 4), None);
    for delta in [0x200000u32, 0x100000] {
        assert_eq!(
            m.bytes_at(u64::from(base + delta + 1)),
            Some(&delta.to_be_bytes()[1..])
        );
        assert_eq!(m.bytes_at(u64::from(base + delta + 4)), None);
    }
}

#[test]
fn writable_jump_table_bytes_are_available_without_becoming_read_only() {
    let program = Program::load(include_bytes!("fixture/gx2_blend/gx2_blend.rpx")).unwrap();
    let table = program
        .image
        .segments
        .iter()
        .find(|s| s.name == ".rodata")
        .unwrap();
    assert!(table.write);
    let module = program.module();
    assert_eq!(
        module.bytes_at(table.addr.into()).map(<[u8]>::len),
        Some(table.data.len())
    );
    assert!(
        !module
            .sections
            .iter()
            .any(|s| s.addr == u64::from(table.addr)
                && matches!(s.kind, relift_guest::SectionKind::PackedReadOnly(_)))
    );
}

#[test]
fn reports_the_first_deferred_tls_relocation() {
    let mut spec = Spec {
        text: 0x4e80_0020u32.to_be_bytes().to_vec(),
        data: vec![0; 8],
        imports: vec!["tls_symbol".into()],
        ..Spec::default()
    };
    assert!(Program::load(&synth::build(&spec)).is_ok());
    spec.data_rels.push(Rel {
        at: 0x1000_0004,
        kind: R_PPC_DTPMOD32,
        sym: 1,
        addend: 0,
    });
    let result = Program::load(&synth::build(&spec));
    assert!(matches!(result, Err(Error::Reloc {
        at: 0x1000_0004, kind: R_PPC_DTPMOD32, why,
    }) if why.contains("TLS")));
}
