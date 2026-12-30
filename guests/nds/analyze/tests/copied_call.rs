use relift_nds_analyze::{CopyKind, EdgeKind, Loc, Program, Report, UnitId, UnresolvedKind};
use relift_nds_formats::{Cpu, Rom};

const BASE: u32 = 0x0238_0000;
const DST: u32 = 0x0220_0000;
const SOURCE: u32 = BASE + 0x110;
const LEAF: u32 = DST + 12;
const RET: u32 = 0xE12F_FF1E;

fn copied_arm7_kernel(len: u32) -> Report {
    let mut image = vec![0; 0x4400];
    let mut put = |at: usize, words: &[u32]| {
        for (slot, &word) in image[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            *slot = word.to_le_bytes();
        }
    };
    put(0x20, &[0x4000, 0x0200_0000, 0x0200_0000, 4]);
    put(0x30, &[0x4100, BASE, BASE, 0x200]);
    put(0x4000, &[RET]);
    put(
        0x4100,
        &[
            0xE92D_4010,
            0xEB00_0041,
            0xE3A0_4301,
            0xE1D4_30B0,
            0xE203_3001,
            0xE59F_4038,
            0xE794_1103,
            0xE59F_4034,
            0xE794_2103,
            0xE042_2001,
            0xE352_0010,
            0x8A00_0004,
            0xE59F_0024,
            0xEB00_0021,
            0xE59F_401C,
            0xE1A0_E00F,
            0xE12F_FF14,
            0xE8BD_8010,
        ],
    );
    put(0x4154, &[BASE + 0x70, BASE + 0x78, DST]);
    put(0x4170, &[SOURCE, BASE + 0x140, SOURCE + len, BASE + 0x144]);
    put(
        0x41C0,
        &[0xE491_3004, 0xE480_3004, 0xE252_2004, 0x1AFF_FFFB, RET],
    );
    put(0x4210, &[0xE92D_4000, 0xEB00_0000, 0xE8BD_8000, RET]);
    put(0x4240, &[RET]);
    let rom = Rom::parse(&image).unwrap();
    Program::read(&rom)
        .unwrap()
        .analyze(1, &|_| {})
        .into_iter()
        .find(|u| u.id == UnitId::Static(Cpu::Arm7))
        .unwrap()
        .report
}

#[test]
fn indexed_arm7_copy_keeps_its_internal_bl_leaf() {
    let r = copied_arm7_kernel(16);
    let (i, copy) = r
        .copies
        .iter()
        .enumerate()
        .find(|(_, c)| c.dst == DST && c.src == Some(SOURCE) && c.len() == 16)
        .expect("the writer copies all 16 bytes of the indexed kernel");
    assert_eq!(copy.kind, CopyKind::Table(false));
    let entry = Loc {
        copy: Some(u16::try_from(i).unwrap()),
        ..Loc::rom(DST, false)
    };
    let leaf = Loc {
        addr: LEAF,
        ..entry
    };
    assert!(
        r.functions[&entry]
            .edges
            .iter()
            .any(|e| { e.site.addr == DST + 4 && e.kind == EdgeKind::Call && e.target == leaf })
    );
    assert_eq!(r.functions[&leaf].instructions.get(&leaf), Some(&4));
}

#[test]
fn indexed_arm7_copy_does_not_take_a_leaf_past_its_end() {
    let r = copied_arm7_kernel(12);
    let (i, _) = r
        .copies
        .iter()
        .enumerate()
        .find(|(_, c)| c.dst == DST && c.src == Some(SOURCE) && c.len() == 12)
        .expect("the writer copies exactly 12 bytes before the leaf");
    let site = Loc {
        copy: Some(u16::try_from(i).unwrap()),
        ..Loc::rom(DST + 4, false)
    };
    assert!(
        r.unresolved
            .iter()
            .any(|u| u.at == site && u.kind == UnresolvedKind::RamNoCopy)
    );
    assert!(!r.instructions().keys().any(|l| l.addr == LEAF));
}
