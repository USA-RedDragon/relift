//! The write-if-changed writers.

use std::io::Write;
use std::path::{Path, PathBuf};

use relift_cache::{StreamWriter, write_if_changed};

fn dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("test dir");
    d
}

fn stream(path: &Path, chunks: &[&[u8]]) -> bool {
    let mut w = StreamWriter::new(path).expect("open");
    for c in chunks {
        w.write_all(c).expect("write");
    }
    w.finish().expect("finish")
}

#[test]
fn stream_writes_new_then_skips_equal_then_rewrites_changed() {
    let d = dir("stream");
    let p = d.join("out.bin");
    assert!(stream(&p, &[b"hello ", b"world"]));
    assert_eq!(std::fs::read(&p).expect("read"), b"hello world");
    assert!(!stream(&p, &[b"hello", b" world"]));
    assert!(stream(&p, &[b"hello ", b"there"]));
    assert_eq!(std::fs::read(&p).expect("read"), b"hello there");
    assert!(stream(&p, &[b"hello there", b"!"]));
    assert_eq!(std::fs::read(&p).expect("read"), b"hello there!");
    assert!(stream(&p, &[b"hello"]));
    assert_eq!(std::fs::read(&p).expect("read"), b"hello");
    let names: Vec<String> = std::fs::read_dir(&d)
        .expect("dir")
        .map(|e| e.expect("entry").file_name().to_string_lossy().into_owned())
        .collect();
    assert_eq!(names, ["out.bin"], "no temporary file is left");
}

#[test]
fn write_if_changed_reports_changes() {
    let d = dir("whole");
    let p = d.join("a");
    assert!(write_if_changed(&p, b"x").expect("write"));
    assert!(!write_if_changed(&p, b"x").expect("write"));
    assert!(write_if_changed(&p, b"y").expect("write"));
}

#[test]
fn writers_of_one_file_at_once_all_succeed() {
    let d = dir("racers");
    let p = d.join("shared");
    std::thread::scope(|s| {
        for t in 0..8u8 {
            let p = &p;
            s.spawn(move || {
                for i in 0..200u8 {
                    write_if_changed(p, &[t, i]).expect("every concurrent write succeeds");
                }
            });
        }
    });
    assert_eq!(std::fs::read(&p).expect("read").len(), 2);
    assert_eq!(
        std::fs::read_dir(&d).expect("dir").count(),
        1,
        "no temporary file is left"
    );
}
