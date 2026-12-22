//! One build's stage weights, in microseconds. Keep batches separate: a
//! runtime, lifted objects and the final link can all be called `compile`.
use crate::cli::{Cli, Command};
use crate::settings::Settings;
use relift_progress::{Metrics, Observer};
use serde_json::json;
use std::io::Write;
use std::path::PathBuf;
use std::time::Duration;

#[derive(Default, serde::Serialize, serde::Deserialize)]
struct History {
    project: PathBuf,
    finished: u64,
    batches: Vec<Batch>,
}

#[derive(serde::Serialize, serde::Deserialize)]
struct Batch {
    row: String,
    stage: String,
    total: Option<u64>,
    start: u64,
    end: u64,
}

fn location(settings: &Settings, cli: &Cli) -> Option<PathBuf> {
    let Command::Build { target, dev, .. } = &cli.command else {
        return None;
    };
    let name = target.first().map_or("host", String::as_str);
    crate::cross::target(name).ok()?;
    let root = crate::import::cache_root(settings).ok()?;
    let project = crate::paths::canonical(".").ok()?;
    let mode = if *dev { "dev" } else { "release" };
    Some(
        root.join("projects")
            .join(project.file_name()?)
            .join("build")
            .join(name)
            .join(format!("timings-{mode}.json")),
    )
}

/// Same ExeFS measurement as the launcher Resources page: 585 x 64 KiB,
/// 70,697,179 object-ms and 18,170 link-ms on de77a72bc. Do not use a
/// cartridge reference or the size of the whole archive for module builds.
fn compile_work(settings: &Settings) -> Option<u64> {
    let source = crate::build::import_dir(settings)
        .or_else(|_| crate::import::import_dir_of(settings, None))
        .ok()?;
    let ("exefs", bytes) = crate::resources::workload(&source)? else {
        return None;
    };
    let jobs = u64::from(relift_build::job_count(settings.jobs)).max(1);
    let units = bytes.div_ceil(65_536);
    let work = units.saturating_mul(70_697_179) / 585;
    Some(
        work.div_ceil(jobs.min(units.max(1)))
            .saturating_add(18_170)
            .saturating_mul(1000),
    )
}

pub(super) struct Stream {
    compile: Option<u64>,
    json: bool,
    file: Option<PathBuf>,
    package: bool,
    old: History,
    current: History,
}

impl Stream {
    pub(super) fn new(settings: &Settings, cli: &Cli) -> Self {
        let file = location(settings, cli);
        let project = crate::paths::canonical(".").unwrap_or_default();
        let old = file
            .as_ref()
            .and_then(|p| std::fs::read(p).ok())
            .and_then(|bytes| serde_json::from_slice::<History>(&bytes).ok())
            .filter(|h| h.project == project)
            .unwrap_or_default();
        let package = cfg!(target_os = "linux")
            && settings.package.appimage != "never"
            && crate::guests::of_project().is_ok_and(|guest| {
                guest.is_none_or(|g| g.package == crate::guests::Package::Always)
            });
        Self {
            compile: file.as_ref().and_then(|_| compile_work(settings)),
            json: cli.progress.is_some(),
            file,
            package,
            old,
            current: History {
                project,
                ..History::default()
            },
        }
    }

    /// A stage can be replaced without an end notification (tools), and a
    /// compiler can restart its counts for each Ninja graph. Charge each
    /// interval only once and leave post-build time in the remaining tail.
    fn record(&mut self, row: &str, stage: &str, metrics: Option<&Metrics>, now: u64) {
        let batches = &mut self.current.batches;
        let total = metrics.and_then(|m| m.total);
        if let Some(last) = batches.last_mut().filter(|b| b.end == 0) {
            if last.row == row && last.stage == stage {
                if metrics.is_none() {
                    last.end = now;
                    return;
                }
                if last.total.is_none() || last.total == total {
                    last.total = total;
                    return;
                }
            }
            if metrics.is_none() {
                return;
            }
            last.end = now;
        }
        if metrics.is_some() {
            batches.push(Batch {
                row: row.into(),
                stage: stage.into(),
                total,
                start: now,
                end: 0,
            });
        }
    }

    fn measured(&self, row: &str, stage: &str, total: Option<u64>) -> Option<serde_json::Value> {
        let batch = self
            .old
            .batches
            .get(self.current.batches.len().checked_sub(1)?)?;
        if batch.stage != stage || batch.row != row || (total.is_some() && batch.total != total) {
            return None;
        }
        let current = batch.end.checked_sub(batch.start)?;
        let later = self.old.finished.checked_sub(batch.end)?;
        (current > 0).then(|| json!({"source":"history","current":current,"later":later}))
    }

    /// A cold synthetic 32 KiB cartridge on 1496e3594 (Linux x64, eight
    /// jobs): 120 runtime files in 2.845 s, final compile/link 715 ms,
    /// AppImage 630 ms. These are relative costs, not an elapsed-time budget.
    fn weights(&self, stage: &str, metrics: &Metrics, now: u64) -> Option<serde_json::Value> {
        let total = metrics.total.filter(|&n| n > 0)?;
        let package: u64 = if self.package { 630_000 } else { 0 };
        let batch = self.current.batches.last()?;
        let (current, later) = match stage {
            "compile" => (total.saturating_mul(23_707), package + 715_000),
            "lift" | "emit" | "cold" if metrics.done > 0 && now > batch.start => {
                let measured = now.saturating_sub(batch.start).saturating_mul(total) / metrics.done;
                (measured, self.compile?.saturating_add(package))
            }
            _ => return None,
        };
        Some(json!({"source":"size", "current":current, "later":later}))
    }
}

impl<W: Write> Observer<W> for Stream {
    fn event(
        &mut self,
        out: &mut W,
        row: &str,
        stage: &str,
        metrics: Option<&Metrics>,
        elapsed: Duration,
    ) {
        if self.file.is_some() {
            self.record(row, stage, metrics, elapsed.as_micros() as u64);
        }
        if self.json {
            let mut event = json!({
                "row": row,
                "stage": stage,
                "done": metrics.map(|m| m.done),
                "total": metrics.and_then(|m| m.total),
            });
            if let Some(weights) = metrics.and_then(|m| {
                self.measured(row, stage, m.total)
                    .or_else(|| self.weights(stage, m, elapsed.as_micros() as u64))
            }) {
                event["weights"] = weights;
            }
            let _ = writeln!(out, "{event}");
        }
    }
    fn complete(&mut self, elapsed: Duration) {
        let Some(file) = &self.file else { return };
        let Some(last) = self.current.batches.last_mut() else {
            return;
        };
        self.current.finished = elapsed.as_micros() as u64;
        if last.end == 0 {
            last.end = self.current.finished;
        }
        if let Ok(bytes) = serde_json::to_vec(&self.current) {
            let _ = relift_cache::write_if_changed(file, &bytes);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use clap::Parser;

    #[test]
    fn cold_lift_uses_the_module_size_and_the_measured_rate() {
        let cli = Cli::try_parse_from(["relift", "build", "--progress", "json"]).unwrap();
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        settings.jobs = 8;
        let root = std::env::temp_dir().join(format!("relift-lift-{}", std::process::id()));
        settings.cache_dir = root.clone();
        let folder = root
            .join("projects")
            .join(crate::paths::canonical(".").unwrap().file_name().unwrap())
            .join("import/exefs");
        std::fs::create_dir_all(&folder).unwrap();
        relift_cache::write_if_changed(&folder.join("main"), &[0; 65536]).unwrap();
        let mut stream = Stream::new(&settings, &cli);
        let mut out = Vec::new();
        stream.event(
            &mut out,
            "main",
            "lift",
            Some(&Metrics::default()),
            Duration::ZERO,
        );
        out.clear();
        stream.event(
            &mut out,
            "main",
            "lift",
            Some(&Metrics {
                done: 25,
                total: Some(100),
                unit: "functions",
                ..Metrics::default()
            }),
            Duration::from_secs(3),
        );
        let event: serde_json::Value = serde_json::from_slice(&out).unwrap();
        std::fs::remove_dir_all(root).unwrap();
        assert_eq!(event["weights"]["current"], 12_000_000);
        assert!(event["weights"]["later"].as_u64().unwrap() > 18_170_000);
    }

    #[test]
    fn next_build_includes_later_batches_and_packaging() {
        let cli = Cli::try_parse_from(["relift", "build", "--progress", "json"]).unwrap();
        let mut settings = configulator::Configulator::<Settings>::new()
            .load()
            .unwrap();
        let root = std::env::temp_dir().join(format!("relift-timing-{}", std::process::id()));
        settings.cache_dir = root.clone();
        let mut stream = Stream::new(&settings, &cli);
        std::fs::create_dir_all(stream.file.as_ref().unwrap().parent().unwrap()).unwrap();
        let mut output = Vec::new();
        let files = |n| Metrics {
            done: 0,
            total: Some(n),
            unit: "files",
            ..Metrics::default()
        };
        stream.event(
            &mut output,
            "",
            "compile",
            Some(&files(120)),
            Duration::ZERO,
        );
        stream.event(
            &mut output,
            "",
            "compile",
            Some(&files(9)),
            Duration::from_secs(6),
        );
        stream.event(&mut output, "", "compile", None, Duration::from_secs(8));
        <Stream as Observer<Vec<u8>>>::complete(&mut stream, Duration::from_secs(9));
        let mut next = Stream::new(&settings, &cli);
        std::fs::remove_dir_all(root).unwrap();
        output.clear();
        next.event(
            &mut output,
            "",
            "compile",
            Some(&files(120)),
            Duration::ZERO,
        );
        let event: serde_json::Value = serde_json::from_slice(&output).unwrap();
        assert_eq!(
            event["weights"],
            json!({"current":6_000_000,"later":3_000_000,"source":"history"})
        );
    }
}
