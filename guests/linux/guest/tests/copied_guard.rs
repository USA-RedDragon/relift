use relift_analyze::discover;
use relift_cpu_x86::X64;
use relift_guest::{Module, Root, RootKind, Section, SectionKind};

fn function(copy: &[u8], cmp: &[u8], broken: bool, late: bool) -> relift_analyze::Function {
    let mut image = copy.to_vec();
    image.extend([0xff, 0xcf, 0x74, 7]);
    image.extend(if broken {
        [0xba, 15, 0, 0, 0]
    } else {
        [0x90; 5]
    });
    image.extend([0xeb, 245]);
    image.resize(80 - cmp.len(), 0x90);
    image.extend(cmp);
    image.extend([0x77, 16, 0x48, 0x8d, 0x0d]);
    image.extend((256i32 - 89).to_le_bytes());
    image.extend([0x48, 0x63, 0x14, 0x91, 0x48, 1, 0xca, 0xff, 0xe2]);
    image.resize(256, 0xc3);
    image[128..133].copy_from_slice(&[0x83, 0xfe, 5, 0x77, 16]);
    image[133..136].copy_from_slice(&[0x48, 0x8d, 0x0d]);
    image[136..140].copy_from_slice(&(1280i32 - 140).to_le_bytes());
    image[140..149].copy_from_slice(&[0x48, 0x63, 0x34, 0xb1, 0x48, 1, 0xce, 0xff, 0xe6]);
    image[160..167].copy_from_slice(&[0xba, 15, 0, 0, 0, 0xeb, 166]);
    for i in 0..256i32 {
        let dest = match i {
            0 => 128,
            1 if late => 160,
            13 => 145,
            _ => 99 + i % 24,
        };
        image.extend((dest - 256).to_le_bytes());
    }
    for i in 0..6i32 {
        image.extend((180 + i - 1280).to_le_bytes());
    }
    analyze(image)
}

fn analyze(image: Vec<u8>) -> relift_analyze::Function {
    let m = Module {
        name: "guard".into(),
        base: 0x1000,
        image,
        sections: vec![
            Section {
                addr: 0x1000,
                size: 256,
                kind: SectionKind::Code,
            },
            Section {
                addr: 0x1100,
                size: 1048,
                kind: SectionKind::ReadOnly,
            },
        ],
        roots: vec![Root {
            addr: 0x1000,
            kind: RootKind::Entry,
            name: None,
        }],
        pads: vec![],
        entry_regs: Default::default(),
    };
    discover(&X64::zen2(), &m)
        .functions
        .remove(&0x1000)
        .unwrap()
}

fn slots(copy: &[u8], cmp: &[u8], broken: bool) -> Option<usize> {
    function(copy, cmp, broken, false)
        .tables
        .get(&(0x1000 + 96))
        .map(Vec::len)
}

#[test]
fn guarded_copies_must_survive_every_back_edge() {
    for (copy, cmp) in [
        (&[0x0f, 0xb6, 0xd1][..], &[0x80, 0xf9, 12][..]),
        (&[0x0f, 0xb7, 0xd1], &[0x66, 0x83, 0xf9, 12]),
        (&[0x89, 0xca], &[0x83, 0xf9, 12]),
    ] {
        assert_ne!(slots(copy, cmp, true), Some(13));
        assert_eq!(slots(copy, cmp, false), Some(13));
    }
}

#[test]
fn out_of_range_offsets_do_not_create_overlapping_decodes() {
    let f = function(&[0x0f, 0xb6, 0xd1], &[0x80, 0xf9, 12], false, false);
    assert_eq!(f.tables.get(&(0x1000 + 147)).map(Vec::len), Some(6));
    assert!(!f.insts.contains_key(&(0x1000 + 145)));
}

#[test]
fn a_later_table_edge_can_break_the_guarded_copy() {
    let f = function(&[0x0f, 0xb6, 0xd1], &[0x80, 0xf9, 12], false, true);
    assert_eq!(f.tables[&(0x1000 + 96)].len(), 256);
}
#[test]
fn bypassing_a_guard_keeps_the_larger_index() {
    let mut image = vec![
        0x85, 0xc0, 0x74, 86, 0x0f, 0xb6, 0x7b, 8, 0x8d, 0x77, 0xf0, 0x83, 0xfe, 7, 0x77, 64, 0x48,
        0x8d, 0x3d,
    ];
    image.extend((256i32 - 23).to_le_bytes());
    image.extend([0x48, 0x63, 0x34, 0xb7, 0x48, 1, 0xfe, 0xff, 0xe6]);
    image.resize(90, 0xc3);
    image.extend([0xbe, 10, 0, 0, 0, 0xeb, 175]);
    image.resize(256, 0xc3);
    for i in 0..11i32 {
        image.extend((32 + i - 256).to_le_bytes());
    }
    image.resize(1304, 0);
    assert_eq!(analyze(image).tables[&(0x1000 + 30)].len(), 11);
}
