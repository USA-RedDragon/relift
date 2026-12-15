use std::{hint::black_box, time::Instant};

use relift_cpu_ppc::regs::{DECLS, regs};
use relift_ir::RegFile;

#[test]
fn register_file_matches_all_declarations() {
    let expected = RegFile::new("ppc", &DECLS);
    assert_eq!(regs(), expected);
    assert_eq!(regs(), expected);
}

#[test]
#[ignore = "manual timing comparison"]
fn repeated_access_skips_validation() {
    black_box(regs());
    let start = Instant::now();
    for _ in 0..32 {
        black_box(RegFile::new("ppc", black_box(&DECLS)));
    }
    let validation = start.elapsed();
    let start = Instant::now();
    for _ in 0..1024 {
        black_box(regs());
    }
    let access = start.elapsed();
    eprintln!("32 validations: {validation:?}, 1024 warm accesses: {access:?}");
    assert!(access < validation);
}
