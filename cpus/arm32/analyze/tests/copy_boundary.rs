use relift_cpu_arm32_analyze::{
    BiosCall, Config, CopyKind, Dma, Edge, EdgeKind, Kind, Loc, Platform, Profile, RamCopy, Report,
    discover,
};

const DESTINATION: u32 = 0x0202_0000;
const LEAF: u32 = DESTINATION + 16;
const CONTINUATION: u32 = DESTINATION + 20;
const SOURCE: u32 = 0x0234_0000;
const PREFIX: [u32; 4] = [0xe92d_4000, 0xeb00_0001, 0xea00_0001, 0xe7f0_00f0];
const RETURN: u32 = 0xe12f_ff1e;
const POP_PC: u32 = 0xe8bd_8000;
const ADD: u32 = 0xe280_0003;
const SUB: u32 = 0xe240_0002;

struct Ram;

impl Platform for Ram {
    fn profile(&self) -> Profile {
        Profile::V4t
    }

    fn kind(&self, addr: u32) -> Kind {
        if (DESTINATION..DESTINATION + 0x400).contains(&addr) {
            Kind::Ram
        } else {
            Kind::Other
        }
    }

    fn image(&self, _: u32, _: u32) -> Option<&[u8]> {
        None
    }

    fn code_addr(&self, _: u32) -> bool {
        false
    }

    fn irq_vector(&self, _: u32) -> bool {
        false
    }

    fn bios_call(&self, _: u8) -> BiosCall {
        BiosCall::Returns
    }

    fn dma(&self, _: &Dma) -> Option<(u32, u32, u32)> {
        None
    }
}

fn loc(addr: u32, copy: u16) -> Loc {
    Loc {
        copy: Some(copy),
        ..Loc::rom(addr, false)
    }
}

fn copy(id: usize, prefix: &[u32], tail: &[u32]) -> RamCopy {
    RamCopy {
        site: Loc::rom(SOURCE + 4 * id as u32, false),
        kind: CopyKind::Table(false),
        src: Some(SOURCE + 0x100 * id as u32),
        dst: DESTINATION,
        bytes: prefix
            .iter()
            .chain(tail)
            .flat_map(|word| word.to_le_bytes())
            .collect(),
    }
}

fn analyze(prefix: &[u32], tails: [&[u32]; 3]) -> Report {
    discover(
        &Ram,
        &Config {
            roots: vec![loc(DESTINATION, 0)],
            loads: tails
                .into_iter()
                .enumerate()
                .map(|(i, tail)| copy(i, prefix, tail))
                .collect(),
            ..Config::default()
        },
    )
}

#[test]
fn a_branch_after_bl_does_not_borrow_another_copys_tail() {
    for (first, second) in [(ADD, SUB), (SUB, ADD)] {
        let r = analyze(
            &PREFIX,
            [&[], &[RETURN, first, POP_PC], &[RETURN, second, POP_PC]],
        );
        let caller = &r.functions[&loc(DESTINATION, 0)];
        assert!(caller.instructions.contains_key(&loc(DESTINATION + 8, 0)));
        assert!(
            caller.instructions.keys().all(|l| l.copy == Some(0)),
            "the short copy borrowed instructions after its BL: {:?}",
            caller.instructions
        );
        for id in [1, 2] {
            assert!(caller.edges.contains(&Edge {
                site: loc(DESTINATION + 4, 0),
                target: loc(LEAF, id),
                kind: EdgeKind::Call,
            }));
            let resume = loc(CONTINUATION, id);
            assert!(caller.edges.contains(&Edge {
                site: loc(DESTINATION + 8, 0),
                target: resume,
                kind: EdgeKind::Tail,
            }));
            assert!(r.functions[&resume].instructions.contains_key(&resume));
        }
    }
}

#[test]
fn a_branch_after_bl_keeps_its_own_tail_even_when_another_copy_agrees() {
    let r = analyze(
        &PREFIX,
        [
            &[RETURN, ADD, POP_PC],
            &[RETURN, ADD, POP_PC],
            &[RETURN, SUB, POP_PC],
        ],
    );
    let caller = &r.functions[&loc(DESTINATION, 0)];
    let resume = loc(CONTINUATION, 0);
    assert!(caller.instructions.contains_key(&resume));
    assert!(caller.edges.contains(&Edge {
        site: loc(DESTINATION + 4, 0),
        target: loc(LEAF, 0),
        kind: EdgeKind::Call,
    }));
    assert!(!caller.edges.iter().any(|e| e.target.addr == CONTINUATION));
}

#[test]
fn a_bl_can_return_to_the_middle_of_a_longer_copy() {
    let r = analyze(
        &PREFIX[..2],
        [&[], &[ADD, POP_PC, RETURN], &[SUB, POP_PC, RETURN]],
    );
    let caller = &r.functions[&loc(DESTINATION, 0)];
    let site = loc(DESTINATION + 4, 0);
    let ret = DESTINATION + 8;
    assert!(caller.instructions.keys().all(|l| l.addr < ret));
    for id in [1, 2] {
        assert!(caller.edges.contains(&Edge {
            site,
            target: loc(LEAF, id),
            kind: EdgeKind::Call,
        }));
        let resume = loc(ret, id);
        assert!(
            caller.edges.contains(&Edge {
                site,
                target: resume,
                kind: EdgeKind::Tail,
            }),
            "return address {resume:?} needs checked dispatch"
        );
        assert!(r.functions[&resume].instructions.contains_key(&resume));
    }
}

#[test]
fn a_shared_veneer_rechecks_the_loop_before_its_entry() {
    let veneer = loc(DESTINATION + 20, 0);
    let countdown = loc(DESTINATION + 4, 0);
    let branch = 0xeaff_ffff;
    let bx_r11 = 0xe12f_ff1b;
    let shared = [0xe250_0001, 0x1aff_fffc, RETURN, 0x46c0_4778, 0xeaff_fffa];
    let r = discover(
        &Ram,
        &Config {
            roots: vec![veneer],
            loads: vec![copy(0, &[branch], &shared), copy(1, &[bx_r11], &[])],
            ..Config::default()
        },
    );
    let stub = &r.functions[&veneer];
    assert!(
        !stub.instructions.contains_key(&loc(DESTINATION, 0)),
        "the shared veneer hardwired one copy's loop body"
    );
    assert!(stub.edges.contains(&Edge {
        site: veneer,
        target: countdown,
        kind: EdgeKind::Tail,
    }));
    let loop_end = &r.functions[&countdown];
    assert!(!loop_end.instructions.contains_key(&loc(DESTINATION, 0)));
    for id in [0, 1] {
        let target = loc(DESTINATION, id);
        assert!(loop_end.edges.contains(&Edge {
            site: loc(DESTINATION + 8, 0),
            target,
            kind: EdgeKind::Tail,
        }));
        assert!(r.functions[&target].instructions.contains_key(&target));
    }
}
