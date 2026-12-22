use super::*;
use std::io::{BufRead, BufReader, Write};
use std::process::{Child, Stdio};
use std::sync::mpsc::{Receiver, RecvTimeoutError, channel};
use std::time::Duration;

const DEVICE: &[u8] = br#"{"devices":[{}]}"#;
const HELPER: &str = "generation::process_tests::child_generation";
const WAIT: Duration = Duration::from_secs(15);

fn generation(root: &Path, n: u32) -> PathBuf {
    root.join(format!("{STAMP}-{n:064x}"))
}

struct Peer {
    child: Child,
    events: Receiver<String>,
}

impl Peer {
    fn spawn(root: &Path, role: &str) -> Self {
        let mut child = relift_proc::command(std::env::current_exe().unwrap())
            .args(["--exact", HELPER, "--nocapture"])
            .env("RELIFT_TABLE_TEST_ROOT", root)
            .env("RELIFT_TABLE_TEST_ROLE", role)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let (send, events) = channel();
        let stdout = child.stdout.take().unwrap();
        std::thread::spawn(move || {
            for line in BufReader::new(stdout).lines().map_while(Result::ok) {
                if let Some(event) = line.split_once("table-peer: ").map(|(_, s)| s)
                    && send.send(event.to_string()).is_err()
                {
                    break;
                }
            }
        });
        Self { child, events }
    }

    fn expect(&self, event: &str) {
        assert_eq!(self.events.recv_timeout(WAIT).unwrap(), event);
    }

    fn send(&mut self) {
        self.child.stdin.as_mut().unwrap().write_all(b"\n").unwrap();
    }

    fn finish(&mut self) {
        drop(self.child.stdin.take());
        loop {
            match self.events.recv_timeout(WAIT) {
                Ok(_) => (),
                Err(RecvTimeoutError::Disconnected) => break,
                Err(RecvTimeoutError::Timeout) => panic!("table peer did not exit"),
            }
        }
        assert!(self.child.wait().unwrap().success());
    }
}

impl Drop for Peer {
    fn drop(&mut self) {
        if self.child.try_wait().is_ok_and(|status| status.is_none()) {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
}

fn signal(event: &str) {
    println!("table-peer: {event}");
    io::stdout().flush().unwrap();
}

fn proceed() -> bool {
    io::stdin().read_line(&mut String::new()).unwrap() != 0
}

#[test]
fn child_generation() {
    let Some(role) = std::env::var_os("RELIFT_TABLE_TEST_ROLE") else {
        return;
    };
    let root = PathBuf::from(std::env::var_os("RELIFT_TABLE_TEST_ROOT").unwrap());
    let dir = generation(&root, 0);
    if role == "reader" {
        let reader = lease_generation(&Programs::none(), DEVICE, &dir)
            .unwrap()
            .unwrap();
        signal("leased");
        let _ = proceed();
        drop(reader);
        return;
    }
    let programs = Programs::open(&root).unwrap();
    signal("ready");
    assert!(proceed());
    signal("calling");
    let (built, _lease) = publish_generation(&programs, DEVICE, &dir, 1, &|_, _| {
        write_if_changed(&root.join(&role), b"translated").unwrap();
        signal("translated");
        let _ = proceed();
        true
    })
    .unwrap();
    assert_eq!(built.translated, 1);
}

fn damaged(root: &Path) -> (Programs, GenerationLease) {
    let src = root.join("programs");
    fs::create_dir(&src).unwrap();
    use crate::tests::{bra_self, exit, words};
    let code = words(&[exit(), bra_self()]);
    let key = crate::hex(&crate::sha256(&code));
    write_if_changed(&src.join(format!("{key}.bin")), &code).unwrap();
    let programs = Programs::open(root).unwrap();
    let dir = generation(root, 0);
    let (built, reader) = publish_generation(&programs, DEVICE, &dir, 1, &|_, _| true).unwrap();
    assert_eq!(built.translated, 1);
    fs::create_dir(dir.join(DAMAGED)).unwrap();
    (programs, reader)
}

#[test]
fn held_reader_prevents_translation_of_damaged_generation() {
    use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};
    let root = super::super::tests::scratch("repair-held");
    let (programs, reader) = damaged(&root);
    let callbacks = AtomicUsize::new(0);
    let result = publish_generation(&programs, DEVICE, &generation(&root, 0), 1, &|_, _| {
        callbacks.fetch_add(1, Relaxed);
        true
    });
    assert!(result.is_err(), "repaired a generation with a live reader");
    assert_eq!(
        callbacks.load(Relaxed),
        0,
        "translated despite a live reader"
    );
    drop(reader);
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn racing_repair_processes_translate_once() {
    let root = super::super::tests::scratch("repair-race");
    let (_, reader) = damaged(&root);
    let mut first = Peer::spawn(&root, "first");
    let mut second = Peer::spawn(&root, "second");
    first.expect("ready");
    second.expect("ready");
    drop(reader);
    first.send();
    first.expect("calling");
    first.expect("translated");
    let catalog = lock_file(&root.join(".catalog")).unwrap();
    catalog.try_lock().expect("translation held the catalog");
    drop(catalog);
    second.send();
    second.expect("calling");
    let _ = second.events.recv_timeout(Duration::from_secs(1));
    first.finish();
    second.finish();
    assert_eq!(
        ["first", "second"]
            .iter()
            .filter(|n| root.join(n).exists())
            .count(),
        1,
        "both repair processes translated"
    );
    assert!(!generation(&root, 0).join(DAMAGED).exists());
    fs::remove_dir_all(root).unwrap();
}
#[test]
fn live_reader_survives_legacy_cleanup() {
    let root = super::super::tests::scratch("legacy-cleanup");
    let dir = generation(&root, 0);
    drop(publish_generation(&Programs::none(), DEVICE, &dir, 1, &|_, _| true).unwrap());
    let mut reader = Peer::spawn(&root, "reader");
    reader.expect("leased");
    if let Some(old) = std::env::var_os("RELIFT_TABLE_LEGACY_BIN") {
        let status = relift_proc::command(old)
            .args(["--exact", "generation::legacy_cleanup_probe", "--nocapture"])
            .env("RELIFT_TABLE_TEST_ROOT", &root)
            .status()
            .unwrap();
        assert!(status.success(), "legacy cleanup probe failed to run");
        assert!(
            dir.join(TABLE).is_file(),
            "legacy cleanup evicted a live reader"
        );
    }
    let legacy = lock_file(&dir.join(LEASE)).unwrap();
    assert!(
        legacy.try_lock().is_err(),
        "legacy cleanup could lock a live reader"
    );
    reader.finish();
    legacy.try_lock().unwrap();
    drop(legacy);
    fs::remove_dir_all(root).unwrap();
}
