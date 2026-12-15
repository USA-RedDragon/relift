//! The Queue screen: every build this session knows, with the progress the CLI reported.
//! Only measured values are shown: stage counts from the CLI's JSON progress stream, elapsed
//! time, and a stage-scoped estimate once the stage's rate is known.
use super::source_view::build::{percent, remaining, stage_eta, status};
use super::source_view::ERROR;
use super::*;
use crate::{Job, JobId, JobState};
use egui::{vec2, Sense, Stroke};
use std::time::Instant;

/// What one queue row says, in plain words.
#[derive(Debug, PartialEq)]
pub(super) struct Row {
    pub headline: String,
    /// Share of the current stage, only when the CLI reported a total.
    pub fraction: Option<f64>,
    pub eta: Option<String>,
    pub note: Option<String>,
}

pub(super) fn describe(job: &Job, now: Instant) -> Row {
    let p = &job.progress;
    let elapsed = |end: Instant| {
        p.started
            .map(|s| format!("{} sec elapsed", end.saturating_duration_since(s).as_secs()))
    };
    let plain = |headline: &str, note: Option<String>| Row {
        headline: headline.into(),
        fraction: None,
        eta: None,
        note,
    };
    match job.state() {
        JobState::Waiting => plain("Waiting for its turn", None),
        JobState::Cancelling => plain("Stopping build", None),
        JobState::Cancelled => plain("Cancelled", None),
        JobState::Failed(message) => plain("Build failed", Some(message.clone())),
        JobState::Done => plain("Build complete", elapsed(p.finished.unwrap_or(now))),
        JobState::Active => {
            let importing = job
                .request
                .as_ref()
                .and_then(|r| r.commands.get(p.command))
                .is_some_and(|c| c.first().is_some_and(|a| a == "import"));
            let name = if importing {
                "Importing source"
            } else {
                p.stage
                    .as_ref()
                    .and_then(|s| status(&s.stage))
                    .unwrap_or("Building program")
            };
            let fraction = p.stage.as_ref().and_then(crate::jobs::Stage::fraction);
            let eta = fraction.and_then(|f| {
                let whole = now.saturating_duration_since(p.started?).as_millis() as u64;
                let stage = now.saturating_duration_since(p.stage_started?).as_millis() as u64;
                stage_eta(whole, stage, f)
                    .filter(|ms| *ms > 0)
                    .map(|ms| format!("{} in this step", remaining(ms)))
            });
            Row {
                headline: fraction
                    .map_or_else(|| name.to_string(), |f| format!("{name} · {}%", percent(f))),
                fraction,
                eta,
                note: elapsed(now),
            }
        }
    }
}

/// Running builds first (in queue order), then waiting ones, then finished ones newest first.
pub(super) fn ordered(jobs: &[Job]) -> (Vec<&Job>, Vec<&Job>) {
    let running = |j: &&Job| matches!(j.state(), JobState::Active | JobState::Cancelling);
    let mut live: Vec<&Job> = jobs.iter().filter(running).collect();
    live.extend(jobs.iter().filter(|j| *j.state() == JobState::Waiting));
    let over = jobs
        .iter()
        .rev()
        .filter(|j| {
            !matches!(
                j.state(),
                JobState::Waiting | JobState::Active | JobState::Cancelling
            )
        })
        .collect();
    (live, over)
}

fn outlined(label: &str) -> egui::Button<'_> {
    egui::Button::new(RichText::new(label).font(bold(13.)).color(INK))
        .fill(PAPER)
        .stroke(Stroke::new(1., LINE))
}

/// What the Queue screen asks the launcher to do.
#[derive(Debug, PartialEq)]
pub(super) enum Outcome {
    Details(JobId),
    NewBuild,
}

#[derive(Default)]
pub(super) struct QueueView {
    confirm: Option<JobId>,
    focused: bool,
}

/// The cancel confirmation shared by the build screen and the queue. Returns whether it is
/// still open.
pub(in crate::ui) fn cancel_modal(
    ui: &mut egui::Ui,
    id: JobId,
    width: f32,
    grab_focus: bool,
    queue: &mut dyn QueueSink,
) -> bool {
    let mut open = true;
    let frame = egui::Frame::popup(&ui.ctx().global_style())
        .inner_margin(20)
        .corner_radius(12);
    let modal = egui::Modal::new(egui::Id::new(("cancel", id.0)))
        .frame(frame)
        .show(ui.ctx(), |ui| {
            ui.set_width(width);
            ui.heading("Cancel this build?");
            ui.label("Other queued builds will continue.");
            ui.add_space(12.);
            ui.horizontal(|ui| {
                let w = ((ui.available_width() - 12.) / 2.).min(136.);
                ui.spacing_mut().item_spacing.x = 12.;
                ui.add_space((ui.available_width() - w * 2. - 12.).max(0.));
                let keep = ui.add_sized([w, 44.], egui::Button::new("Keep building"));
                if grab_focus || ui.memory(|m| m.focused().is_none()) {
                    keep.request_focus();
                }
                if keep.clicked() {
                    open = false;
                }
                if ui
                    .add_sized(
                        [w, 44.],
                        egui::Button::new(RichText::new("Cancel build").color(PAPER)).fill(ERROR),
                    )
                    .clicked()
                {
                    queue.cancel_job(id);
                    open = false;
                }
            });
        });
    open && !modal.should_close()
}

impl QueueView {
    pub(super) fn confirming(&self) -> bool {
        self.confirm.is_some()
    }

    pub(super) fn show(
        &mut self,
        ui: &mut egui::Ui,
        rect: egui::Rect,
        queue: &mut dyn QueueSink,
    ) -> Option<Outcome> {
        let phone = rect.width() <= 730.;
        let jobs = queue.jobs();
        let (live, over) = ordered(&jobs);
        let now = Instant::now();
        let mut outcome = None;
        let mut asked = None;
        let inset = 15.;
        let area = rect.shrink2(vec2(inset, 0.));
        ui.scope_builder(egui::UiBuilder::new().max_rect(area), |ui| {
            egui::ScrollArea::vertical()
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    ui.spacing_mut().item_spacing.y = 8.;
                    ui.add_space(14.);
                    ui.label(RichText::new("Activity").font(bold(15.)));
                    ui.add_space(6.);
                    let count = live.len();
                    let tab = format!("Queue ({count})");
                    let (tab_rect, _) =
                        ui.allocate_exact_size(vec2(ui.available_width(), 26.), Sense::hover());
                    let galley = ui.painter().layout_no_wrap(tab, bold(13.), ACCENT);
                    let text = egui::Align2::LEFT_CENTER
                        .anchor_size(tab_rect.left_center() + vec2(10., 0.), galley.size());
                    ui.painter().galley(text.min, galley, ACCENT);
                    ui.painter().hline(
                        tab_rect.x_range(),
                        tab_rect.bottom() + 4.,
                        Stroke::new(1., LINE),
                    );
                    ui.painter().hline(
                        tab_rect.left()..=tab_rect.left() + text.width() + 20.,
                        tab_rect.bottom() + 4.,
                        Stroke::new(2., ACCENT),
                    );
                    ui.add_space(12.);
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(format!("Builds · {count}")).font(bold(17.)));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            let new = ui.add_sized([112., 44.], outlined("+ New build"));
                            if !std::mem::replace(&mut self.focused, true) {
                                new.request_focus();
                            }
                            if new.clicked() {
                                outcome = Some(Outcome::NewBuild);
                            }
                        });
                    });
                    if jobs.is_empty() {
                        ui.separator();
                        ui.label(RichText::new("No builds queued.").color(MUT));
                    }
                    for job in live.iter().chain(over.iter()) {
                        ui.separator();
                        self.row(ui, phone, job, now, queue, &mut outcome, &mut asked);
                    }
                    ui.separator();
                    ui.add_space(6.);
                    ui.label(RichText::new("Downloads").font(bold(17.)));
                    ui.label(RichText::new("No downloads queued.").color(MUT));
                    ui.add_space(18.);
                });
        });
        if let Some(id) = asked {
            self.confirm = Some(id);
        }
        if let Some(id) = self.confirm {
            let width = (rect.width() - 72.).clamp(260., 380.);
            if !cancel_modal(ui, id, width, asked.is_some(), queue) {
                self.confirm = None;
            }
        }
        outcome
    }

    fn row(
        &mut self,
        ui: &mut egui::Ui,
        phone: bool,
        job: &Job,
        now: Instant,
        queue: &mut dyn QueueSink,
        outcome: &mut Option<Outcome>,
        asked: &mut Option<JobId>,
    ) {
        let row = describe(job, now);
        let title = job
            .request
            .as_ref()
            .map_or(job.game(), |r| r.title.as_str());
        let targets = job.request.as_ref().map_or("", |r| r.targets.as_str());
        let name = |ui: &mut egui::Ui| {
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = 2.;
                ui.label(RichText::new(title).font(bold(15.)));
                if !targets.is_empty() {
                    ui.label(RichText::new(targets).size(12.).color(MUT));
                }
            });
        };
        let status = |ui: &mut egui::Ui| {
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = 4.;
                let color = if matches!(job.state(), JobState::Failed(_)) {
                    ERROR
                } else {
                    INK
                };
                ui.label(RichText::new(&row.headline).color(color));
                if *job.state() == JobState::Active {
                    let (rail, _) = ui.allocate_exact_size(
                        vec2(
                            if phone {
                                ui.available_width()
                            } else {
                                ui.available_width().min(520.)
                            },
                            12.,
                        ),
                        Sense::hover(),
                    );
                    ui.painter().rect_filled(rail, 5, SOFT);
                    let mut bar = rail;
                    if let Some(f) = row.fraction {
                        bar.set_width(rail.width() * f as f32);
                    } else {
                        let t = ui.input(|i| i.time) as f32;
                        bar.set_width(rail.width() * 0.18);
                        bar = bar.translate(vec2(
                            (rail.width() - bar.width()) * (0.5 + 0.5 * (t * 3.).sin()),
                            0.,
                        ));
                        ui.ctx().request_repaint();
                    }
                    ui.painter().rect_filled(bar, 5, ACCENT);
                }
                let line = [row.note.as_deref(), row.eta.as_deref()]
                    .into_iter()
                    .flatten()
                    .collect::<Vec<_>>()
                    .join(" · ");
                if !line.is_empty() {
                    ui.label(RichText::new(line).size(12.).color(MUT));
                }
            });
        };
        let mut buttons = |ui: &mut egui::Ui| match job.state() {
            JobState::Waiting | JobState::Active => {
                if ui
                    .add_sized([128., 44.], outlined("Cancel build"))
                    .clicked()
                {
                    *asked = Some(job.id());
                }
                if ui.add_sized([88., 44.], outlined("Details")).clicked() {
                    *outcome = Some(Outcome::Details(job.id()));
                }
            }
            JobState::Done => {
                let launch = job.progress.executable.as_deref().is_some();
                if launch
                    && ui
                        .add_sized(
                            [100., 44.],
                            egui::Button::new(RichText::new("Launch").color(PAPER)).fill(ACCENT),
                        )
                        .clicked()
                {
                    if let Some((id, _)) = job
                        .progress
                        .executable
                        .as_deref()
                        .and_then(|p| queue.register_output(p))
                    {
                        queue.send(QueueEvent::Launch(id));
                    }
                }
                if ui.add_sized([88., 44.], outlined("Details")).clicked() {
                    *outcome = Some(Outcome::Details(job.id()));
                }
            }
            JobState::Failed(_) | JobState::Cancelled => {
                if ui.add_sized([88., 44.], outlined("Details")).clicked() {
                    *outcome = Some(Outcome::Details(job.id()));
                }
            }
            JobState::Cancelling => {}
        };
        if phone {
            name(ui);
            status(ui);
            ui.horizontal(|ui| buttons(ui));
        } else {
            ui.horizontal(|ui| {
                ui.allocate_ui(vec2(220., 46.), name);
                ui.add_space(8.);
                ui.allocate_ui(vec2((ui.available_width() - 330.).max(160.), 46.), status);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.horizontal(|ui| buttons(ui))
                });
            });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::jobs::BuildQueue;
    use std::time::Duration;

    fn active(q: &mut BuildQueue) -> JobId {
        let id = q.enqueue("g", "", &["relift".into()], &[]);
        q.start_next();
        id
    }
    fn ago(now: Instant, s: u64) -> Option<Instant> {
        now.checked_sub(Duration::from_secs(s))
    }

    #[test]
    fn a_waiting_build_says_so_and_shows_no_progress() {
        let mut q = BuildQueue::with_limit(1);
        active(&mut q);
        let id = q.enqueue("b", "", &["relift".into()], &[]);
        let row = describe(q.job(id).unwrap(), Instant::now());
        assert_eq!(row.headline, "Waiting for its turn");
        assert_eq!((row.fraction, row.eta, row.note), (None, None, None));
    }

    #[test]
    fn stage_counts_become_a_named_percentage_and_a_stage_estimate() {
        let mut q = BuildQueue::new();
        let id = active(&mut q);
        let now = Instant::now();
        let p = &mut q.job_mut(id).unwrap().progress;
        p.started = ago(now, 40);
        assert!(p.event(r#"{"row":"rom","stage":"compile","done":25,"total":100}"#));
        p.stage_started = ago(now, 30);
        let row = describe(q.job(id).unwrap(), now);
        assert_eq!(row.headline, "Compiling files · 25%");
        assert_eq!(row.fraction, Some(0.25));
        // 30 s for a quarter of the step: 90 s left in this step, said in plain words.
        assert_eq!(row.eta.as_deref(), Some("About 2 min left in this step"));
        assert_eq!(row.note.as_deref(), Some("40 sec elapsed"));
    }

    #[test]
    fn unknown_totals_and_young_stages_show_no_percentage_and_no_estimate() {
        let mut q = BuildQueue::new();
        let id = active(&mut q);
        let now = Instant::now();
        let p = &mut q.job_mut(id).unwrap().progress;
        p.started = ago(now, 40);
        assert!(p.event(r#"{"row":"rom","stage":"lift","done":7,"total":null}"#));
        let row = describe(q.job(id).unwrap(), now);
        assert_eq!(
            (row.headline.as_str(), row.fraction),
            ("Translating code", None)
        );
        assert_eq!(row.eta, None);
        let p = &mut q.job_mut(id).unwrap().progress;
        assert!(p.event(r#"{"row":"rom","stage":"compile","done":4,"total":100}"#));
        p.stage_started = ago(now, 1);
        let row = describe(q.job(id).unwrap(), now);
        assert_eq!(row.headline, "Compiling files · 4%");
        assert_eq!(row.eta, None, "one second of data is not a rate");
    }

    #[test]
    fn finished_builds_report_their_outcome() {
        let mut q = BuildQueue::new();
        let a = active(&mut q);
        let now = Instant::now();
        let p = &mut q.job_mut(a).unwrap().progress;
        p.started = ago(now, 35);
        p.finished = Some(now);
        q.complete(a).unwrap();
        let row = describe(q.job(a).unwrap(), now);
        assert_eq!(row.headline, "Build complete");
        assert_eq!(row.note.as_deref(), Some("35 sec elapsed"));
        let b = active(&mut q);
        q.fail(b, "exit status 3: no clang").unwrap();
        let row = describe(q.job(b).unwrap(), now);
        assert_eq!(row.note.as_deref(), Some("exit status 3: no clang"));
        let c = active(&mut q);
        q.request_cancel(c).unwrap();
        assert_eq!(describe(q.job(c).unwrap(), now).headline, "Stopping build");
        q.acknowledge_cancel(c).unwrap();
        assert_eq!(describe(q.job(c).unwrap(), now).headline, "Cancelled");
    }

    struct Sink(BuildQueue);
    impl QueueSink for Sink {
        fn send(&mut self, _: QueueEvent) {}
        fn jobs(&self) -> Vec<Job> {
            self.0.jobs().to_vec()
        }
        fn cancel_job(&mut self, id: JobId) {
            let _ = self.0.request_cancel(id);
        }
    }

    #[test]
    fn running_builds_lead_then_waiting_then_finished_newest_first() {
        let mut q = BuildQueue::with_limit(2);
        let ids: Vec<_> = ["a", "b", "c", "d"]
            .iter()
            .map(|g| q.enqueue(g, "", &["relift".into()], &[]))
            .collect();
        q.start_next();
        q.start_next();
        q.complete(ids[0]).unwrap();
        q.start_next();
        let jobs = q.jobs().to_vec();
        let (live, over) = ordered(&jobs);
        let live: Vec<_> = live.iter().map(|j| j.id()).collect();
        assert_eq!(live, vec![ids[1], ids[2], ids[3]]);
        assert_eq!(
            over.iter().map(|j| j.id()).collect::<Vec<_>>(),
            vec![ids[0]]
        );
        q.fail(ids[1], "boom").unwrap();
        let jobs = q.jobs().to_vec();
        let (_, over) = ordered(&jobs);
        assert_eq!(
            over.iter().map(|j| j.id()).collect::<Vec<_>>(),
            vec![ids[1], ids[0]]
        );
    }

    #[test]
    fn the_queue_cancel_dialog_stops_one_build_and_the_next_one_starts() {
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let mut q = BuildQueue::with_limit(1);
        let a = q.enqueue("a", "", &["relift".into()], &[]);
        let b = q.enqueue("b", "", &["relift".into()], &[]);
        q.start_next();
        let mut sink = Sink(q);
        let mut view = QueueView {
            confirm: Some(a),
            ..Default::default()
        };
        let rect = egui::Rect::from_min_size(egui::pos2(0., 0.), vec2(800., 600.));
        let frame = |view: &mut QueueView, sink: &mut Sink, ev: Vec<egui::Event>| {
            ctx.run_ui(
                egui::RawInput {
                    screen_rect: Some(rect),
                    events: ev,
                    ..Default::default()
                },
                |ui| {
                    view.show(ui, rect, sink);
                },
            )
        };
        for _ in 0..3 {
            frame(&mut view, &mut sink, vec![]);
        }
        // The dialog opens on "Keep building": Enter keeps it running.
        let enter = |pressed| egui::Event::Key {
            key: egui::Key::Enter,
            physical_key: None,
            pressed,
            repeat: false,
            modifiers: Default::default(),
        };
        frame(&mut view, &mut sink, vec![enter(true), enter(false)]);
        frame(&mut view, &mut sink, vec![]);
        assert_eq!(sink.0.job(a).unwrap().state(), &JobState::Active);
        assert!(!view.confirming());
        // Confirm through the same path the dialog button uses, then the runner acknowledges.
        sink.cancel_job(a);
        assert_eq!(
            sink.0.start_next(),
            None,
            "b waits until the stop is confirmed"
        );
        sink.0.acknowledge_cancel(a).unwrap();
        assert_eq!(sink.0.start_next(), Some(b));
    }
}
