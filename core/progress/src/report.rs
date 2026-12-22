use std::io::Write;
use std::time::Duration;

use crate::clock::Clock;
use crate::fmt::{bar, bytes, count, duration};
use crate::line::{Line, Paint};
use crate::throttle::Throttle;

/// How much the reporter says.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verbosity {
    /// Only the final summary and errors.
    Quiet,
    /// Stages, counts and times.
    Normal,
    /// Also the detail lines passed to [`Reporter::detail`].
    Verbose,
}

/// Whether the reporter redraws a block of lines or only appends lines.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    /// Redraw the running stages in place at the bottom.
    Live,
    /// Plain lines, never a cursor move.
    Plain,
}

/// The measured state of a running stage.
#[derive(Clone, Debug, Default)]
pub struct Metrics {
    /// Items finished.
    pub done: u64,
    /// Items in all, when known.
    pub total: Option<u64>,
    /// What the items are, such as `functions` or `shards`.
    pub unit: &'static str,
    /// Items that could not be lifted, when the stage counts them.
    pub unlifted: Option<u64>,
    /// Extra text after the counts, such as the compiler and job count.
    pub note: Option<String>,
    /// Whether the counts are bytes (shown as `1.2 MB`) rather than items.
    pub bytes: bool,
    /// Whether a live line shows the elapsed time.
    pub elapsed: bool,
}

struct Row {
    label: String,
    stage: String,
    started: Duration,
    last_event: Duration,
    metrics: Option<Metrics>,
    throttle: Throttle,
}

/// A command's unthrottled progress stream, timed with the reporter's clock.
pub trait Observer<W>: Send {
    /// Open-ended stages showing elapsed time repeat their latest metrics
    /// after a quiet interval. `None` marks the end of the stage.
    fn event(
        &mut self,
        out: &mut W,
        row: &str,
        stage: &str,
        metrics: Option<&Metrics>,
        elapsed: Duration,
    );
    /// The whole command succeeded, including work after the last row.
    fn complete(&mut self, elapsed: Duration);
}

/// Progress output for one command.
pub struct Reporter<W: Write> {
    out: W,
    observer: Option<Box<dyn Observer<W>>>,
    clock: Box<dyn Clock>,
    mode: Mode,
    color: bool,
    width: usize,
    verbosity: Verbosity,
    label_width: usize,
    rows: Vec<Row>,
    drawn: usize,
    last_draw: Option<Duration>,
}

const STAGE_WIDTH: usize = 8;
const REDRAW: Duration = Duration::from_millis(80);
const LINE_PERCENT: u64 = 10;
const LINE_SECONDS: Duration = Duration::from_secs(10);

impl<W: Write> Reporter<W> {
    /// A reporter that writes to `out`.
    pub fn new(
        out: W,
        clock: Box<dyn Clock>,
        mode: Mode,
        color: bool,
        width: usize,
        verbosity: Verbosity,
    ) -> Reporter<W> {
        Reporter {
            out,
            observer: None,
            clock,
            mode,
            color,
            width,
            verbosity,
            label_width: 0,
            rows: Vec::new(),
            drawn: 0,
            last_draw: None,
        }
    }

    /// Observe each stage start, update and end before display throttling.
    /// `None` marks the end of this row's stage.
    pub fn observe(&mut self, observer: impl Observer<W> + 'static) {
        self.observer = Some(Box::new(observer));
    }

    /// Commit the observations only after a successful command.
    pub fn complete(&mut self) {
        if let Some(observer) = &mut self.observer {
            observer.complete(self.clock.elapsed());
        }
    }

    fn notify(&mut self, row: usize) {
        if let (Some(observer), Some(r)) = (&mut self.observer, self.rows.get_mut(row)) {
            r.last_event = self.clock.elapsed();
            observer.event(
                &mut self.out,
                &r.label,
                &r.stage,
                r.metrics.as_ref(),
                r.last_event,
            );
        }
    }

    /// The sink, for tests.
    pub fn sink(&self) -> &W {
        &self.out
    }

    /// Whether color is on.
    pub fn color(&self) -> bool {
        self.color
    }

    /// The verbosity.
    pub fn verbosity(&self) -> Verbosity {
        self.verbosity
    }

    /// Time since the reporter's clock started.
    pub fn elapsed(&self) -> Duration {
        self.clock.elapsed()
    }

    /// Registers a row (a module, or a build-wide line with an empty label)
    /// and returns its handle. Register every row before the first stage so
    /// the columns line up.
    pub fn row(&mut self, label: &str) -> usize {
        self.label_width = self.label_width.max(label.chars().count());
        let now = self.clock.elapsed();
        self.rows.push(Row {
            label: label.to_string(),
            stage: String::new(),
            started: now,
            last_event: now,
            metrics: None,
            throttle: Throttle::new(LINE_PERCENT, LINE_SECONDS, now),
        });
        self.rows.len() - 1
    }

    /// Prints a heading line.
    pub fn title(&mut self, text: &str) {
        if self.verbosity != Verbosity::Quiet {
            self.permanent(&Line::new().paint(Paint::Bold, text));
        }
    }

    /// Starts `stage` on `row`; the stage's time starts now.
    pub fn begin(&mut self, row: usize, stage: &str) {
        self.start(row, stage, Metrics::default());
    }

    /// Show an initial status immediately, even in a plain log. The observer
    /// receives a single start event with the same metrics as the display.
    pub fn begin_with(&mut self, row: usize, stage: &str, metrics: Metrics) {
        self.start(row, stage, metrics);
        if self.mode == Mode::Plain {
            self.plain_line(row);
        }
    }

    fn start(&mut self, row: usize, stage: &str, metrics: Metrics) {
        let now = self.clock.elapsed();
        if let Some(r) = self.rows.get_mut(row) {
            r.stage = stage.to_string();
            r.started = now;
            r.metrics = Some(metrics);
            r.throttle = Throttle::new(LINE_PERCENT, LINE_SECONDS, now);
        }
        self.notify(row);
        self.redraw(true);
    }

    /// Makes a plain reporter write a line for the running stage of `row` at
    /// least every `every` (instead of every 10 seconds), for a long stage
    /// whose log should show it moving. Also sets the quiet interval for
    /// observer heartbeats; zero forces plain output but disables heartbeats.
    pub fn every(&mut self, row: usize, every: Duration) {
        let now = self.clock.elapsed();
        if let Some(r) = self.rows.get_mut(row) {
            r.throttle = Throttle::new(LINE_PERCENT, every, now);
        }
    }

    /// Records the counts of the running stage of `row`. A live reporter
    /// redraws at most about every 80 ms; a plain one writes a line every
    /// 10 percent or 10 seconds.
    pub fn update(&mut self, row: usize, metrics: Metrics) {
        let now = self.clock.elapsed();
        let mut due = false;
        if let Some(r) = self.rows.get_mut(row) {
            due = r.throttle.due(metrics.done, metrics.total, now);
            r.metrics = Some(metrics);
        }
        self.notify(row);
        match self.mode {
            Mode::Live => self.redraw(false),
            Mode::Plain if due => self.plain_line(row),
            Mode::Plain => {}
        }
    }

    /// Lets the reporter act on the passage of time: a live reporter
    /// refreshes its elapsed times, a plain one writes a line for a stage
    /// that is due. Observer heartbeats wait a full interval after each
    /// measurement, independently of when plain lines were printed.
    pub fn tick(&mut self) {
        if let Some(observer) = &mut self.observer {
            let now = self.clock.elapsed();
            for r in &mut self.rows {
                let Some(m) = &r.metrics else { continue };
                let interval = r.throttle.interval();
                if m.elapsed
                    && m.total.is_none()
                    && !interval.is_zero()
                    && now.saturating_sub(r.last_event) >= interval
                {
                    r.last_event = now;
                    observer.event(&mut self.out, &r.label, &r.stage, Some(m), now);
                }
            }
        }
        match self.mode {
            Mode::Live => self.redraw(false),
            Mode::Plain => {
                let now = self.clock.elapsed();
                let due: Vec<usize> = self
                    .rows
                    .iter_mut()
                    .enumerate()
                    .filter_map(|(i, r)| {
                        let m = r.metrics.as_ref()?;
                        r.throttle.due(m.done, None, now).then_some(i)
                    })
                    .collect();
                for i in due {
                    self.plain_line(i);
                }
            }
        }
    }

    /// Finishes the running stage of `row` with a one-line summary; the
    /// stage's name, `summary` and its time become a permanent line.
    pub fn done(&mut self, row: usize, summary: Line) {
        let now = self.clock.elapsed();
        let Some(r) = self.rows.get_mut(row) else {
            return;
        };
        let Some(_) = r.metrics.take() else {
            return;
        };
        let line = Self::stage_line(
            self.label_width,
            &r.label,
            Line::new().paint(Paint::Green, pad(&r.stage, STAGE_WIDTH)),
        )
        .then(summary)
        .text("  ")
        .paint(Paint::Dim, duration(now.saturating_sub(r.started)));
        self.notify(row);
        if self.verbosity != Verbosity::Quiet {
            self.permanent(&line);
        } else {
            self.redraw(true);
        }
    }

    /// A permanent line, unless quiet.
    pub fn note(&mut self, line: &Line) {
        if self.verbosity != Verbosity::Quiet {
            self.permanent(line);
        }
    }

    /// A permanent line shown only with `-v`.
    pub fn detail(&mut self, line: &Line) {
        if self.verbosity == Verbosity::Verbose {
            self.permanent(line);
        }
    }

    /// The final summary: shown at every verbosity.
    pub fn summary(&mut self, line: &Line) {
        self.permanent(line);
    }

    /// An error: shown at every verbosity, `text` in red when color is on.
    /// It ends the run, so the stages still running are dropped first.
    pub fn error(&mut self, text: &str) {
        for r in &mut self.rows {
            r.metrics = None;
        }
        self.permanent(&Line::new().paint(Paint::Red, text));
    }

    fn stage_line(label_width: usize, label: &str, stage: Line) -> Line {
        Line::new()
            .text(format!("  {} ", pad(label, label_width)))
            .then(stage)
            .text(" ")
    }

    fn permanent(&mut self, line: &Line) {
        let mut buf = String::new();
        self.erase_into(&mut buf);
        buf.push_str(&line.render(self.color, None));
        buf.push('\n');
        self.drawn = 0;
        self.draw_into(&mut buf);
        self.write(&buf);
    }

    fn erase_into(&mut self, buf: &mut String) {
        if self.mode == Mode::Live && self.drawn > 0 {
            buf.push_str(&format!("\x1b[{}A\r\x1b[J", self.drawn));
            self.drawn = 0;
        }
    }

    fn live_line(&self, r: &Row, m: &Metrics) -> Line {
        let now = self.clock.elapsed();
        let mut l = Self::stage_line(
            self.label_width,
            &r.label,
            Line::new().paint(Paint::Cyan, pad(&r.stage, STAGE_WIDTH)),
        );
        if let Some(t) = m.total {
            l = l.text(format!("{} ", bar(m.done, t, 20)));
        }
        l = l.then(counts(m, false));
        if m.elapsed {
            l = l
                .text("  ")
                .paint(Paint::Dim, duration(now.saturating_sub(r.started)));
        }
        l
    }

    fn draw_into(&mut self, buf: &mut String) {
        if self.mode != Mode::Live || self.verbosity == Verbosity::Quiet {
            return;
        }
        let width = self.width.saturating_sub(1);
        let mut n = 0;
        for r in &self.rows {
            if let Some(m) = &r.metrics {
                buf.push_str(&self.live_line(r, m).render(self.color, Some(width)));
                buf.push('\n');
                n += 1;
            }
        }
        self.drawn = n;
        self.last_draw = Some(self.clock.elapsed());
    }

    fn redraw(&mut self, force: bool) {
        if self.mode != Mode::Live {
            return;
        }
        let now = self.clock.elapsed();
        if !force
            && self
                .last_draw
                .is_some_and(|t| now.saturating_sub(t) < REDRAW)
        {
            return;
        }
        let mut buf = String::new();
        self.erase_into(&mut buf);
        self.draw_into(&mut buf);
        self.write(&buf);
    }

    fn plain_line(&mut self, row: usize) {
        if self.verbosity == Verbosity::Quiet {
            return;
        }
        let now = self.clock.elapsed();
        let Some(r) = self.rows.get(row) else {
            return;
        };
        let Some(m) = &r.metrics else {
            return;
        };
        if m.total.is_some_and(|t| m.done >= t) {
            return;
        }
        let line = Self::stage_line(
            self.label_width,
            &r.label,
            Line::new().paint(Paint::Cyan, pad(&r.stage, STAGE_WIDTH)),
        )
        .then(counts(m, true))
        .text("  ")
        .paint(Paint::Dim, duration(now.saturating_sub(r.started)));
        self.permanent(&line);
    }

    fn write(&mut self, buf: &str) {
        if buf.is_empty() {
            return;
        }
        let _ = self.out.write_all(buf.as_bytes());
        let _ = self.out.flush();
    }
}

fn pad(s: &str, width: usize) -> String {
    format!("{s:<width$}")
}

fn counts(m: &Metrics, percent: bool) -> Line {
    if m.total.is_none()
        && m.unit.is_empty()
        && m.done == 0
        && m.unlifted.is_none()
        && let Some(note) = &m.note
    {
        return Line::new().text(note);
    }
    let num = |n: u64| if m.bytes { bytes(n) } else { count(n) };
    let mut l = Line::new();
    match m.total {
        Some(t) => {
            l = l.text(format!("{}/{}", num(m.done), num(t)));
            if !m.unit.is_empty() {
                l = l.text(format!(" {}", m.unit));
            }
            if percent && t > 0 {
                l = l.text(format!(" ({}%)", m.done.min(t) * 100 / t));
            }
        }
        None => {
            l = l.text(num(m.done));
            if !m.unit.is_empty() {
                l = l.text(format!(" {}", m.unit));
            }
        }
    }
    if let Some(u) = m.unlifted {
        let paint = if u > 0 { Paint::Yellow } else { Paint::Plain };
        l = l.text("  ").paint(paint, format!("{} unlifted", count(u)));
    }
    if let Some(n) = &m.note {
        l = l.text(format!("  {n}"));
    }
    l
}
