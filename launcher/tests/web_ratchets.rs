//! Rules that keep the launcher buildable for the browser, checked on the
//! sources so a native-only call cannot return unnoticed.

use std::fs;
use std::path::{Path, PathBuf};

fn sources(dir: &Path, out: &mut Vec<PathBuf>) {
    for entry in fs::read_dir(dir).unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            sources(&path, out);
        } else if path.extension().is_some_and(|e| e == "rs") {
            out.push(path);
        }
    }
}

fn offenders(needles: &[&str]) -> Vec<String> {
    let mut files = Vec::new();
    sources(
        &Path::new(env!("CARGO_MANIFEST_DIR")).join("src"),
        &mut files,
    );
    let mut found = Vec::new();
    for file in files {
        let text = fs::read_to_string(&file).unwrap();
        let shipped = text
            .split("\npub(crate) mod tests")
            .next()
            .unwrap_or_default()
            .split("\nmod tests")
            .next()
            .unwrap_or_default();
        for (n, line) in shipped.lines().enumerate() {
            if needles.iter().any(|needle| line.contains(needle)) {
                found.push(format!("{}:{}: {}", file.display(), n + 1, line.trim()));
            }
        }
    }
    found
}

#[test]
fn clocks_come_from_web_time() {
    let bad = offenders(&[
        "std::time::Instant",
        "std::time::SystemTime::now",
        "std::time::UNIX_EPOCH",
    ]);
    assert!(
        bad.is_empty(),
        "std clocks panic in the browser:\n{}",
        bad.join("\n")
    );
    let grouped = offenders(&["time::{Duration, Instant"]);
    assert!(
        grouped.is_empty(),
        "std clocks panic in the browser:\n{}",
        grouped.join("\n")
    );
}

#[test]
fn background_work_goes_through_platform_tasks() {
    let bad: Vec<_> = offenders(&["thread::spawn"])
        .into_iter()
        .filter(|line| !line.contains("platform/tasks.rs"))
        .collect();
    assert!(
        bad.is_empty(),
        "threads do not exist in the browser:\n{}",
        bad.join("\n")
    );
}
