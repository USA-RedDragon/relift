use std::io::{self, Write};
use std::sync::mpsc::{self, Sender};
use std::time::Duration;

use relift_progress::{Discovery, ManualClock, Mode, Reporter, Verbosity, discover};

struct Log(Sender<String>);

impl Write for Log {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.0
            .send(String::from_utf8(buf.to_vec()).unwrap())
            .unwrap();
        Ok(buf.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

#[test]
fn a_plain_discovery_log_reports_elapsed_time_before_and_between_events() {
    let clock = ManualClock::new();
    let (tx, rx) = mpsc::channel();
    let mut ui = Reporter::new(
        Log(tx),
        Box::new(clock.clone()),
        Mode::Plain,
        false,
        120,
        Verbosity::Normal,
    );
    let row = ui.row("module 1");
    discover(&mut ui, row, "discover", "", |report| {
        let line = || rx.recv_timeout(Duration::from_secs(3)).unwrap();
        assert_eq!(line().trim(), "module 1 discover discovering code  0.0 s");
        clock.advance(Duration::from_secs(5));
        assert_eq!(line().trim(), "module 1 discover discovering code  5.0 s");
        report(Discovery::new(3, "entries explored").note("5 known".into()));
        assert!(rx.try_recv().is_err());
        clock.advance(Duration::from_secs(5));
        assert_eq!(
            line().trim(),
            "module 1 discover 3 entries explored  5 known  10.0 s"
        );
    });
}
