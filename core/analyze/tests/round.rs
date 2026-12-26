//! Discovery must not depend on which worker finishes first.

use std::sync::Mutex;
use std::sync::mpsc::channel;
use std::time::Duration;

use relift_analyze::{outline_visit, to_bytes, unresolved_transfers};
use relift_guest::toy::{Toy, branch, word};
use relift_guest::{Frontend, Module, Pad, Root, RootKind, Section, SectionKind};
use relift_proc::workers::set_jobs;

static JOBS: Mutex<()> = Mutex::new(());
const BASE: u64 = 0x1000;

fn many_roots() -> Module {
    let mut code = vec![word(3, 0, 0); 1024];
    code.extend([
        branch(2, 0, 3),
        word(0, 0, 0),
        word(3, 0, 0),
        word(6, 0, 0),
        word(3, 0, 0),
    ]);
    let site = BASE + 4096;
    Module {
        name: "round".into(),
        base: BASE,
        sections: vec![Section {
            addr: BASE,
            size: code.len() as u64 * 4,
            kind: SectionKind::Code,
        }],
        image: code.into_iter().flatten().collect(),
        roots: (0..=1024)
            .map(|i| Root {
                addr: BASE + 4 * i,
                kind: RootKind::Entry,
                name: None,
            })
            .collect(),
        pads: vec![Pad {
            site,
            len: 4,
            addr: site + 16,
        }],
        entry_regs: Default::default(),
    }
}

#[test]
fn discovery_and_visits_match_one_worker() {
    let _lock = JOBS.lock().unwrap();
    let m = many_roots();
    let run = |jobs| {
        set_jobs(jobs);
        let mut progress = Vec::new();
        let (layout, visits) = outline_visit(&Toy, &m, &mut |p| progress.push(p), &|f| {
            (f.entry, unresolved_transfers(f, &Toy.preserved()))
        });
        assert_eq!(visits.len(), 1026);
        assert_eq!(visits.last().unwrap().1.len(), 1);
        assert_eq!(layout.functions[&(BASE + 4096)].pads.len(), 1);
        (to_bytes(&layout, "round"), visits, progress)
    };
    let serial = run(1);
    for jobs in [2, 6] {
        assert_eq!(run(jobs), serial);
    }
}

#[test]
fn slow_function_does_not_block_the_next_step() {
    let _lock = JOBS.lock().unwrap();
    set_jobs(2);
    let (send, recv) = channel();
    let recv = Mutex::new(recv);
    let (_, visits) = outline_visit(&Toy, &many_roots(), &mut |_| {}, &|f| {
        if f.entry == BASE + 4 * 511 {
            recv.lock()
                .unwrap()
                .recv_timeout(Duration::from_secs(5))
                .unwrap();
        } else if f.entry == BASE + 4 * 512 {
            send.send(()).unwrap();
        }
        f.entry
    });
    assert!(visits.is_sorted());
}
