#[test]
fn linux_discovery_reports_each_pass_then_only_the_final_layout() {
    use relift_progress::Line;
    use relift_progress::{ManualClock, Mode, Reporter, Verbosity};
    let clock = ManualClock::new();
    let mut ui = Reporter::new(
        Vec::new(),
        Box::new(clock.clone()),
        Mode::Plain,
        false,
        120,
        Verbosity::Normal,
    );
    let rows = [ui.row("main"), ui.row("lib")];
    relift_linux_stage::discover_elf(&mut ui, &rows, |on| {
        clock.advance(std::time::Duration::from_secs(5));
        on(relift_linux::lift::Progress::Analyze(
            0,
            0,
            relift_analyze::Progress::Found {
                entries: 19,
                explored: 8,
            },
        ));
        clock.advance(std::time::Duration::from_secs(5));
        on(relift_linux::lift::Progress::Cached(1, 1, 3));
        on(relift_linux::lift::Progress::Discovered {
            functions: 23,
            cached: 1,
        });
    });
    ui.done(rows[0], Line::new().text("emitted"));
    let log = std::str::from_utf8(ui.sink()).unwrap();
    for msg in [
        "discovering code",
        "19 entries",
        "8 explored",
        "module 2, pass 2",
        "3 cached functions",
        "23 functions",
        "1 of 2 modules cached",
        "emitted",
    ] {
        assert!(log.contains(msg), "{msg} missing: {log}");
    }
    assert!(!log.contains('%'));
}
