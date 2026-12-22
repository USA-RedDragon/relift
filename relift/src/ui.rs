//! The progress reporter a command writes to, set up from the settings and
//! the environment.

mod discovery;
mod weights;

pub(crate) use discovery::discover_events;
pub use discovery::{Discovery, discover};

use std::io::{IsTerminal, Stderr};

use relift_progress::{ColorChoice, Mode, Reporter, SystemClock, Terminal, Verbosity};

use crate::cli::Cli;
use crate::settings::Settings;

/// The progress output of one command, on standard error.
pub type Ui = Reporter<Stderr>;

/// A reporter for `settings` on the real standard error. Live lines and
/// color follow [`Terminal::detect`]; `color` comes from the settings and
/// `-q` and `-v` from the command line.
pub fn open(settings: &Settings, cli: &Cli) -> Ui {
    let term = Terminal::detect(std::io::stderr().is_terminal());
    from_parts(
        settings,
        cli,
        &term,
        Box::new(SystemClock::new()),
        std::io::stderr(),
    )
}

fn from_parts<W: std::io::Write>(
    settings: &Settings,
    cli: &Cli,
    term: &Terminal,
    clock: Box<dyn relift_progress::Clock>,
    out: W,
) -> Reporter<W> {
    let choice = ColorChoice::parse(&settings.color).unwrap_or(ColorChoice::Auto);
    let verbosity = if cli.quiet {
        Verbosity::Quiet
    } else if cli.verbose {
        Verbosity::Verbose
    } else {
        Verbosity::Normal
    };
    let json = cli.progress.is_some();
    let mode = if term.live && !json {
        Mode::Live
    } else {
        Mode::Plain
    };
    let mut reporter = Reporter::new(out, clock, mode, term.color(choice), term.width, verbosity);
    if json || matches!(cli.command, crate::cli::Command::Build { .. }) {
        reporter.observe(weights::Stream::new(settings, cli));
    }
    reporter
}

#[cfg(test)]
mod tests {
    use super::*;
    use clap::Parser;
    use relift_progress::{ManualClock, Metrics};

    #[test]
    fn discovery_delivers_observations_without_claiming_a_total() {
        use relift_progress::Line;
        use std::time::Duration;
        for (mode, verbosity) in [
            (Mode::Plain, Verbosity::Normal),
            (Mode::Live, Verbosity::Normal),
            (Mode::Plain, Verbosity::Quiet),
        ] {
            let clock = ManualClock::new();
            let mut ui = Reporter::new(
                Vec::new(),
                Box::new(clock.clone()),
                mode,
                false,
                120,
                verbosity,
            );
            let row = ui.row("module");
            let result = discover(&mut ui, row, "discover", "", |report| {
                clock.advance(Duration::from_secs(5));
                report(Discovery::new(11, "entries"));
                report(Discovery::new(12, "entries"));
                12
            });
            assert_eq!(result, 12);
            ui.done(row, Line::new().text("12 functions"));
            let output = std::str::from_utf8(ui.sink()).unwrap();
            if verbosity == Verbosity::Quiet {
                assert!(output.is_empty());
            } else {
                assert!(output.contains("discovering code"));
                assert!(output.contains("11 entries  5.0 s"), "{output}");
                assert!(!output.contains("12 entries"));
                assert!(output.contains("12 functions"));
                assert!(!output.contains('%'));
            }
        }
    }

    #[test]
    fn first_build_weights_follow_the_number_of_files() {
        let cli = Cli::try_parse_from(["relift", "build", "--progress", "json"]).unwrap();
        let settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        let mut ui = from_parts(
            &settings,
            &cli,
            &Terminal::detect(false),
            Box::new(ManualClock::new()),
            Vec::new(),
        );
        let row = ui.row("");
        ui.begin(row, "compile");
        for total in [120, 240] {
            ui.update(
                row,
                Metrics {
                    done: 1,
                    total: Some(total),
                    unit: "files",
                    ..Metrics::default()
                },
            );
        }
        let events: Vec<serde_json::Value> = std::str::from_utf8(ui.sink())
            .unwrap()
            .lines()
            .map(|s| serde_json::from_str(s).unwrap())
            .collect();
        assert_eq!(events[1]["weights"]["source"], "size");
        assert_eq!(
            events[2]["weights"]["current"].as_u64().unwrap(),
            2 * events[1]["weights"]["current"].as_u64().unwrap()
        );
    }

    #[test]
    fn json_progress_reports_first_item_before_plain_throttle() {
        let cli = Cli::try_parse_from(["relift", "build", "--progress", "json"]).unwrap();
        let settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        let mut ui = from_parts(
            &settings,
            &cli,
            &Terminal::detect(false),
            Box::new(ManualClock::default()),
            Vec::new(),
        );
        let row = ui.row("rom");
        ui.begin(row, "lift");
        ui.update(
            row,
            Metrics {
                done: 1,
                total: Some(200),
                ..Metrics::default()
            },
        );
        let events: Vec<serde_json::Value> = std::str::from_utf8(ui.sink())
            .unwrap()
            .lines()
            .map(|s| serde_json::from_str(s).unwrap())
            .collect();
        assert_eq!(events.len(), 2);
        assert!(events[0]["total"].is_null());
        assert_eq!(
            events[1],
            serde_json::json!({"stage":"lift","row":"rom","done":1,"total":200})
        );
    }
}
