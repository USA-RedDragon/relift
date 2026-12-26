//! Discovery is open-ended: following one entry can reveal several more.
//! Report observations, never the fraction of an expanding work queue.

use std::io::Write;
use std::sync::{
    Mutex,
    mpsc::{self, RecvTimeoutError},
};
use std::time::Duration;

use crate::{Metrics, Reporter};

const INTERVAL: Duration = Duration::from_secs(5);

/// An absolute count observed by the analyzer, optionally with context.
pub struct Discovery {
    metrics: Metrics,
    prompt: bool,
}

impl Discovery {
    /// Report a measured count without assuming a final total.
    pub fn new(done: u64, unit: &'static str) -> Self {
        Self {
            metrics: Metrics {
                done,
                unit,
                elapsed: true,
                ..Metrics::default()
            },
            prompt: false,
        }
    }

    /// Attach the current item or pass to this observation.
    pub fn note(mut self, note: String) -> Self {
        self.metrics.note = Some(note);
        self
    }

    /// A phase boundary worth showing even in a fast plain build.
    pub fn milestone(mut self) -> Self {
        self.prompt = true;
        self
    }

    /// Shows this observation on `row` of `ui`.
    pub fn render(self, ui: &mut Reporter<impl Write>, row: usize) {
        if self.prompt {
            ui.every(row, Duration::ZERO);
        }
        ui.update(row, self.metrics);
        if self.prompt {
            ui.every(row, INTERVAL);
        }
    }
}

/// Start the row and keep it moving until `work` returns. The caller supplies
/// the final summary with `done` only after checking the result.
pub fn discover<W: Write + Send, R>(
    ui: &mut Reporter<W>,
    row: usize,
    stage: &str,
    scope: &str,
    work: impl FnOnce(&(dyn Fn(Discovery) + Sync)) -> R,
) -> R {
    discover_events(ui, row, stage, scope, work, |ui, event| {
        event.render(ui, row)
    })
}

/// For pipelines that switch from discovery to lifting inside the same call.
/// Keep analysis and notifications synchronous. A timer refreshes elapsed
/// time even before the first observation. Hosts without threads still
/// report start, measurements and completion on the caller's thread.
pub fn discover_events<W: Write + Send, E: Send, R>(
    ui: &mut Reporter<W>,
    row: usize,
    stage: &str,
    scope: &str,
    work: impl FnOnce(&(dyn Fn(E) + Sync)) -> R,
    render: impl FnMut(&mut Reporter<W>, E) + Send,
) -> R {
    track_events(
        ui,
        row,
        stage,
        format!("discovering code {scope}").trim_end().to_owned(),
        work,
        render,
    )
}

/// Show a stage immediately and refresh its elapsed time at the discovery
/// cadence while `work` runs. Measurements replace `initial` when supplied.
pub fn track<W: Write + Send, R>(
    ui: &mut Reporter<W>,
    row: usize,
    stage: &str,
    initial: &str,
    work: impl FnOnce(&(dyn Fn(Discovery) + Sync)) -> R,
) -> R {
    track_events(ui, row, stage, initial.to_owned(), work, |ui, event| {
        event.render(ui, row)
    })
}

fn track_events<W: Write + Send, E: Send, R>(
    ui: &mut Reporter<W>,
    row: usize,
    stage: &str,
    initial: String,
    work: impl FnOnce(&(dyn Fn(E) + Sync)) -> R,
    render: impl FnMut(&mut Reporter<W>, E) + Send,
) -> R {
    ui.begin_with(
        row,
        stage,
        Metrics {
            note: Some(initial),
            elapsed: true,
            ..Metrics::default()
        },
    );
    ui.every(row, INTERVAL);
    let state = Mutex::new((ui, render));
    std::thread::scope(|threads| {
        let (_stop, rx) = mpsc::channel::<()>();
        let state = &state;
        let _timer = std::thread::Builder::new().spawn_scoped(threads, move || {
            while let Err(RecvTimeoutError::Timeout) = rx.recv_timeout(Duration::from_millis(250)) {
                state.lock().unwrap().0.tick();
            }
        });
        work(&|event| {
            let mut guard = state.lock().unwrap();
            let (ui, render) = &mut *guard;
            render(ui, event);
        })
    })
}
