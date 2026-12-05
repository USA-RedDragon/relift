//! Lock files: every opener of one path gets the same file, so a lock one
//! holds keeps every other out.

use std::path::PathBuf;
use std::sync::{Arc, Barrier};

use relift_cache::lock_file;

fn dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("test dir");
    d
}

#[test]
fn openers_that_race_to_create_a_lock_file_all_lock_one_file() {
    for round in 0..50 {
        let d = dir(&format!("lock-race-{round}"));
        let path = d.join("lock");
        let start = Arc::new(Barrier::new(8));
        let openers: Vec<_> = (0..8)
            .map(|_| {
                let (path, start) = (path.clone(), Arc::clone(&start));
                std::thread::spawn(move || {
                    start.wait();
                    lock_file(&path).expect("lock file opens")
                })
            })
            .collect();
        let opened: Vec<_> = openers
            .into_iter()
            .map(|t| t.join().expect("opener thread"))
            .collect();
        let held = &opened[0];
        held.lock().expect("the first opener locks");
        for other in &opened[1..] {
            assert!(
                other.try_lock().is_err(),
                "round {round}: another opener got a file of its own"
            );
        }
        held.unlock().expect("unlock");
        assert_eq!(
            std::fs::read(&path).expect("read"),
            b"",
            "the file stays empty"
        );
    }
}
