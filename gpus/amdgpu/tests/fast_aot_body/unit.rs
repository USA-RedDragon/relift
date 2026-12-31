use super::*;
use relift_gpu_amdgpu::lower::fast_aot::Obligation;

#[path = "budgets.rs"]
mod budgets;
#[path = "mubuf.rs"]
mod mubuf;
#[path = "offset.rs"]
mod offset;
#[path = "stores.rs"]
pub(crate) mod stores;

#[path = "unit_loops.rs"]
mod unit_loops;
#[path = "unithalf.rs"]
mod unithalf;

fn completion_only(compute: &[u32]) {
    let mut rest = &compute[5..];
    let mut barriers = 0;
    while let Some(&w) = rest.first() {
        barriers += usize::from(w as u16 == op::CONTROL_BARRIER);
        rest = &rest[(w >> 16) as usize..];
    }
    assert_eq!(barriers, 1, "completion rendezvous only");
}

fn tables(lds: u32, subgroup: u32) -> Result<Controls, &'static str> {
    with_count(lds, subgroup, 9)
}

fn with_count(lds: u32, subgroup: u32, users: u32) -> Result<Controls, &'static str> {
    let sh = [
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, lds << 19 | users << 1),
    ]
    .into();
    let ctx = [
        (0x1b1, 128),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, subgroup),
        (0x2e4, 0),
    ]
    .into();
    if lds == 0 && subgroup == 1 {
        assert_eq!(
            Controls::from_tables(2, WaveSize::Wave64, &sh, &ctx),
            Err("FAST LDS_SIZE")
        );
    }
    Controls::unit_from_tables(2, WaveSize::Wave64, &sh, &ctx)
}

fn body(skip: bool) -> Vec<u32> {
    let mut words = program(false);
    let z = if skip { 0.5_f32 } else { 0.25_f32 };
    words.splice(..10, [0xbefe0400, 0x7e0c02ff, z.to_bits()]);
    words
}

#[test]
fn single_phase_transactions() {
    for skip in [false, true] {
        let words = body(skip);
        let contract = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
        assert_eq!(contract.barrier(), None);
        assert_eq!(contract.limits().lds_words, 0);
        assert!(
            contract
                .open()
                .required
                .contains(&Obligation::UnitGroupDraw)
        );
        assert!(
            !contract
                .open()
                .required
                .contains(&Obligation::DirectPointDraw)
        );
        for waves in [1, 2] {
            let module = emit(&contract, waves, &USERS, false).unwrap();
            completion_only(&module.compute);
            let name = if skip { "unit_skip" } else { "unit" };
            Case {
                skip,
                ..Case::default()
            }
            .check(&format!("{name}{waves}"), &module);
            fixture(&format!("{name}{waves}"), "reader", &module.reader);
            if !skip {
                Case {
                    denied: true,
                    ..Case::default()
                }
                .check(&format!("unit_denied{waves}"), &module);
            }
        }
    }
}

#[test]
fn unit_domain_excludes_exchange_and_unguarded_access() {
    assert_eq!(tables(1, 1), Err("FAST LDS_SIZE"));
    assert_eq!(tables(0, 128), Err("FAST amplification"));
    assert_eq!(tables(0, 513), Err("FAST subgroup controls"));
    let controls = tables(0, 1).unwrap();
    for (insert, why) in [
        (&[BARRIER][..], "FAST unit barrier"),
        (&[0xd8340000, 0x00000601], "FAST unit LDS"),
        (&[0xd8d80000, 0x06000000], "FAST unit LDS"),
        (&[0xe0311000, 0x80010601], "FAST unit LDS"),
        (&[0xe0701000, 0x80010601], "FAST store"),
    ] {
        let mut words = body(false);
        words.splice(3..3, insert.iter().copied());
        assert_eq!(Contract::check(graph(&words), controls).unwrap_err(), why);
    }
    let mut words = body(false);
    let wait = words.iter().position(|w| *w == VM0).unwrap();
    words[wait] = 0xbf800000;
    let c = Contract::check(graph(&words), controls).unwrap();
    assert!(emit(&c, 1, &USERS, false).unwrap_err().contains("vmRead"));
}
