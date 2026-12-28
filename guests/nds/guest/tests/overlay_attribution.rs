use relift_nds::program::lift;
use relift_nds_analyze::{Loc, Processor, Program, Unit, UnitId};
use relift_nds_formats::Cpu::Arm9;

const STATIC: u32 = 0x0200_0400;
const OVERLAY: u32 = 0x0210_0000;
const EXTERNAL: u32 = 0x0220_0000;
const HELPER: u32 = STATIC + 16;

fn call(pc: u32, destination: u32) -> u32 {
    0xeb00_0000 | ((destination.wrapping_sub(pc + 8) >> 2) & 0x00ff_ffff)
}

fn words(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

#[test]
fn overlay_discovery_emits_the_shared_helper_only_in_its_static_unit() {
    let static_id = UnitId::Static(Arm9);
    let overlay_id = UnitId::Overlay(Arm9, 4);
    for static_root in [false, true] {
        let static_bytes = words(&[
            0xe12f_ff1e,
            0,
            0,
            0,
            0xe92d_4010,
            call(HELPER + 4, EXTERNAL),
            0xe8bd_8010,
        ]);
        let mut roots = vec![Loc::rom(STATIC, false)];
        if static_root {
            roots.push(Loc::rom(HELPER, false));
        }
        let program = Program {
            processors: vec![Processor {
                cpu: Arm9,
                segments: vec![(STATIC, static_bytes.clone())],
                irq_vector: 0x027e_3ffc,
                dynamic_mode: false,
            }],
            units: vec![
                Unit {
                    id: static_id,
                    base: STATIC,
                    bytes: static_bytes,
                    sha256: None,
                    roots,
                },
                Unit {
                    id: overlay_id,
                    base: OVERLAY,
                    bytes: words(&[0xe92d_4010, call(OVERLAY + 4, HELPER), 0xe8bd_8010]),
                    sha256: Some([1; 32]),
                    roots: vec![Loc::rom(OVERLAY, false)],
                },
            ],
        };
        let reports = program.analyze(1, &|_| {});
        let target = format!("{EXTERNAL:#010x}");
        let runs: Vec<_> = reports
            .iter()
            .filter(|run| {
                run.report
                    .unresolved
                    .iter()
                    .any(|edge| edge.at == Loc::rom(HELPER + 4, false) && edge.detail == target)
            })
            .map(|run| run.id)
            .collect();
        let expected = if static_root {
            &[static_id, overlay_id][..]
        } else {
            &[overlay_id][..]
        };
        assert_eq!(runs, expected, "static_root={static_root}");
        let lifted = lift(&program, &reports, [0; 32], None);
        let owners: Vec<_> = lifted
            .units
            .iter()
            .flat_map(|unit| {
                unit.functions
                    .iter()
                    .filter(|entry| entry.at == HELPER)
                    .map(|_| unit.id)
            })
            .collect();
        assert_eq!(owners, [static_id], "static_root={static_root}");
    }
}
