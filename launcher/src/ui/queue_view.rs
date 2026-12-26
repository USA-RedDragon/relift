//! The Queue screen: every build this session knows, with the progress the CLI reported.
//! Only measured values are shown: stage counts from the CLI's JSON progress stream, elapsed
//! time, and an estimate including subsequent weighted stages once the stage's rate is known.
use super::components_view::{self as cv, Confirm, Tab};
use super::source_view::build::{percent, status, time_left};
use super::source_view::tone_error;
use super::*;
use crate::jobs::BuildPause;
use crate::manager::Manager;
use crate::{Job, JobId, JobState};
use egui::{vec2, Sense, Stroke};
use web_time::Instant;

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
        JobState::Waiting => plain("Queued", None),
        JobState::Cancelling => plain("Stopping build", None),
        JobState::Cancelled => plain("Cancelled", None),
        JobState::Failed(message) => plain("Build failed", Some(message.clone())),
        JobState::Done => plain("Complete", elapsed(p.finished.unwrap_or(now))),
        JobState::Active => {
            let importing = job
                .request
                .as_ref()
                .and_then(|r| r.commands.get(p.command))
                .is_some_and(|c| c.first().is_some_and(|a| a == "import"));
            let name = if p.pause == BuildPause::Held {
                "Paused"
            } else if importing {
                "Importing source"
            } else {
                p.stage
                    .as_ref()
                    .and_then(|s| status(&s.stage))
                    .unwrap_or("Building")
            };
            let fraction = p.stage.as_ref().and_then(crate::jobs::Stage::fraction);
            let eta = (p.pause == BuildPause::Running)
                .then(|| time_left(job, now))
                .flatten();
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

fn row_button(ui: &mut egui::Ui, id: &str, label: &str, width: f32, phone: bool) -> egui::Response {
    ui.push_id(id, |ui| {
        ui.add_sized([width, 44.], secondary_button(label, phone))
            .nav()
    })
    .inner
}

/// What the Queue screen asks the launcher to do.
#[derive(Debug, PartialEq)]
pub(super) enum Outcome {
    Details(JobId),
    Forget(JobId),
    NewBuild,
    Leave,
}

#[derive(Default)]
pub(super) struct QueueView {
    confirm: Option<JobId>,
    ask: Option<Confirm>,
    tab: Tab,
    focused: bool,
    move_focus: Option<JobId>,
}

/// The answer to a confirmation dialog.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(in crate::ui) enum Choice {
    Open,
    Keep,
    Stop,
}

/// The one confirmation dialog: Keep is the default and takes focus first; the red button does
/// the destructive thing. Builds, downloads and removals all ask through it.
pub(in crate::ui) fn confirm_modal(
    ui: &mut egui::Ui,
    key: egui::Id,
    width: f32,
    grab_focus: bool,
    title: &str,
    body: &str,
    [keep_label, stop_label]: [&str; 2],
) -> Choice {
    let mut choice = Choice::Open;
    let frame = egui::Frame::popup(&ui.ctx().global_style())
        .inner_margin(20)
        .corner_radius(12);
    let modal = egui::Modal::new(key).frame(frame).show(ui.ctx(), |ui| {
        ui.set_width(width);
        ui.heading(title);
        ui.label(body);
        ui.add_space(12.);
        ui.horizontal(|ui| {
            let w = ((ui.available_width() - 12.) / 2.).min(136.);
            ui.spacing_mut().item_spacing.x = 12.;
            ui.add_space((ui.available_width() - w * 2. - 12.).max(0.));
            let keep = ui.add_sized([w, 44.], egui::Button::new(keep_label));
            if grab_focus || ui.memory(|m| m.focused().is_none()) {
                keep.request_focus();
            }
            if keep.nav().clicked() {
                choice = Choice::Keep;
            }
            if ui
                .add_sized(
                    [w, 44.],
                    egui::Button::new(RichText::new(stop_label).color(tone_paper()))
                        .fill(tone_error()),
                )
                .nav()
                .clicked()
            {
                choice = Choice::Stop;
            }
        });
    });
    if choice == Choice::Open && modal.should_close() {
        choice = Choice::Keep;
    }
    choice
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
    match confirm_modal(
        ui,
        egui::Id::unique(("cancel", id.0)),
        width,
        grab_focus,
        "Cancel this build?",
        "Other queued builds will continue.",
        ["Keep building", "Cancel build"],
    ) {
        Choice::Open => true,
        Choice::Keep => false,
        Choice::Stop => {
            queue.cancel_job(id);
            false
        }
    }
}

/// Does what the user confirmed.
fn apply(question: Confirm, mgr: &mut Manager) {
    match question {
        Confirm::Download(id) => mgr.queue().cancel(id),
        Confirm::Remove { id, version } => mgr.remove(&id, &version),
    }
}

/// The Activity tab row: text tabs over a rule, the current one blue with an underline.
fn tab_bar(ui: &mut egui::Ui, tab: &mut Tab, labels: &[String; 3], shift: f32) {
    let (row, _) = ui.allocate_exact_size(vec2(ui.available_width(), 41.), Sense::hover());
    ui.painter().hline(
        row.x_range(),
        row.bottom() - 1.,
        Stroke::new(1., tone_line()),
    );
    let phone = row.width() < 400.;
    let (pad, size) = if phone { (6.5, 12.) } else { (10., 14.) };
    let mut x = row.left() + shift + if phone { 0. } else { 12. };
    for (which, label) in [Tab::Queue, Tab::Get, Tab::Installed]
        .into_iter()
        .zip(labels)
    {
        let galley = ui.painter().layout_no_wrap(
            label.clone(),
            egui::FontId::proportional(size),
            if *tab == which {
                tone_accent()
            } else {
                tone_ink()
            },
        );
        let hit = egui::Rect::from_min_size(
            egui::pos2(x, row.top()),
            vec2(galley.size().x + 2. * pad, row.height()),
        );
        let response = ui
            .interact(
                hit,
                ui.make_persistent_id(("activity-tab", which)),
                Sense::click(),
            )
            .on_hover_cursor(egui::CursorIcon::PointingHand);
        response.register(Role::Tab(which == *tab));
        if response.clicked() {
            *tab = which;
        }
        let selected = *tab == which;
        ui.painter().galley(
            hit.center() - galley.size() / 2.,
            galley,
            if selected { tone_accent() } else { tone_ink() },
        );
        if selected {
            ui.painter()
                .hline(hit.x_range(), row.bottom(), Stroke::new(2., tone_accent()));
        }
        x = hit.right();
    }
}

impl QueueView {
    pub(super) fn switch(&mut self, next: bool) {
        self.tab = match (self.tab, next) {
            (Tab::Queue, true) | (Tab::Installed, false) => Tab::Get,
            (Tab::Get, true) | (Tab::Queue, false) => Tab::Installed,
            _ => Tab::Queue,
        };
        self.focused = true;
    }
    pub(super) fn getting_components(&self) -> bool {
        self.tab == Tab::Get
    }

    pub(super) fn confirming(&self) -> bool {
        self.confirm.is_some() || self.ask.is_some()
    }

    /// Opens the tab the Launcher asks for (the header's Queue button always opens Queue).
    pub(super) fn open_tab(&mut self, tab: Tab) {
        self.tab = tab;
    }

    pub(super) fn show(
        &mut self,
        ui: &mut egui::Ui,
        rect: egui::Rect,
        queue: &mut dyn QueueSink,
        mgr: &mut Manager,
        games: &[String],
    ) -> Option<Outcome> {
        let phone = rect.width() <= 730.;
        let jobs = queue.jobs();
        let (live, over) = ordered(&jobs);
        let now = Instant::now();
        let mut outcome = None;
        let mut asked = None;
        let mut goto = None;
        let had_question = self.ask.is_some();
        let inset = 15.;
        // The mock's phone Queue pane sits 4 px in from its Activity heading; the other panes
        // start at the same edge as it.
        let on_queue = self.tab == Tab::Queue;
        let inset = if phone && !on_queue { 11. } else { inset };
        let area = rect.shrink2(vec2(inset, 0.));
        let waiting = live.len() + mgr.queue().unfinished();
        let body_top = ui
            .scope_builder(egui::UiBuilder::new().max_rect(area), |ui| {
                ui.spacing_mut().item_spacing.y = 0.;
                ui.add_space(10.);
                ui.label(RichText::new("Activity").font(bold(15.)));
                ui.add_space(11.);
                let labels = [
                    if waiting > 0 {
                        format!("Queue ({waiting})")
                    } else {
                        "Queue".to_string()
                    },
                    "Get components".to_string(),
                    "Installed".to_string(),
                ];
                tab_bar(
                    ui,
                    &mut self.tab,
                    &labels,
                    if on_queue && phone { 4. } else { 0. },
                );
                ui.cursor().top()
            })
            .inner;
        let pad = if phone && !on_queue { 4. } else { 0. };
        let body = egui::Rect::from_min_max(
            egui::pos2(area.left() + pad, body_top),
            egui::pos2(area.max.x - pad, area.max.y),
        );
        match self.tab {
            Tab::Queue => {
                navigation::rows(ui.ctx());
                ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
                    ui.style_mut().spacing.scroll = egui::style::ScrollStyle::solid();
                    egui::ScrollArea::vertical()
                        .id_salt("queue-tab")
                        .auto_shrink([false, false])
                        .show(ui, |ui| {
                            ui.spacing_mut().item_spacing.y = 8.;
                            ui.spacing_mut().button_padding.x = if phone { 6. } else { 10. };
                            ui.add_space(15.);
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(if live.is_empty() {
                                        "Builds".to_string()
                                    } else {
                                        format!("Builds · {}", live.len())
                                    })
                                    .font(bold(17.)),
                                );
                                ui.with_layout(
                                    egui::Layout::right_to_left(egui::Align::Center),
                                    |ui| {
                                        let new = ui.add_sized(
                                            [if phone { 91. } else { 112. }, 44.],
                                            secondary_button("+ New build", phone),
                                        );
                                        if !std::mem::replace(&mut self.focused, true) {
                                            new.request_focus();
                                        }
                                        if new.nav().clicked() {
                                            outcome = Some(Outcome::NewBuild);
                                        }
                                    },
                                );
                            });
                            if jobs.is_empty() {
                                ui.add_space(12.);
                                ui.label(RichText::new("No builds queued.").color(tone_mut()));
                                ui.add_space(7.);
                            }
                            if !jobs.is_empty() {
                                ui.add_space(5.);
                            }
                            let mut previous_waiting = false;
                            let restore = self.move_focus.take();
                            for job in live.iter().chain(over.iter()) {
                                ui.separator();
                                let waiting = *job.state() == JobState::Waiting;
                                let move_up = waiting && previous_waiting;
                                let moved = ui
                                    .push_id(job.id(), |ui| {
                                        Self::row(
                                            ui,
                                            phone,
                                            (job, move_up, restore == Some(job.id())),
                                            now,
                                            queue,
                                            &mut outcome,
                                            &mut asked,
                                        )
                                    })
                                    .inner;
                                if moved && navigation::active(ui.ctx()) {
                                    self.move_focus = Some(job.id());
                                }
                                previous_waiting = waiting;
                            }
                            ui.separator();
                            ui.add_space(9.);
                            if cv::downloads(ui, phone, mgr, &mut self.ask, &mut goto) {
                                outcome = Some(Outcome::Leave);
                            }
                            ui.add_space(18.);
                        });
                });
            }
            Tab::Get => cv::get(ui, body, phone, mgr, &mut goto),
            Tab::Installed => {
                ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
                    ui.style_mut().spacing.scroll = egui::style::ScrollStyle::solid();
                    egui::ScrollArea::vertical()
                        .id_salt("installed-tab")
                        .auto_shrink([false, false])
                        .show(ui, |ui| {
                            ui.spacing_mut().item_spacing.y = 8.;
                            cv::installed(ui, phone, mgr, games, &mut self.ask, &mut goto);
                        });
                });
            }
        }
        if let Some(tab) = goto {
            self.tab = tab;
        }
        if let Some(id) = asked {
            self.confirm = Some(id);
        }
        let width = (rect.width() - 72.).clamp(260., 380.);
        if let Some(id) = self.confirm {
            if !cancel_modal(ui, id, width, asked.is_some(), queue) {
                self.confirm = None;
            }
        }
        if let Some(question) = self.ask.clone() {
            let fresh = !had_question;
            let (key, title, body, keep, stop) = match &question {
                Confirm::Download(id) => (
                    egui::Id::unique(("cancel-download", id.0)),
                    "Cancel this download?".to_string(),
                    "What it has downloaded so far is deleted. Other downloads continue."
                        .to_string(),
                    "Keep downloading",
                    "Cancel download",
                ),
                Confirm::Remove { id, version } => (
                    egui::Id::unique(("remove", id, version)),
                    format!("Remove version {version}?"),
                    "Its files are deleted from this device. Games pinned to it go back to the newest installed version."
                        .to_string(),
                    "Keep it",
                    "Remove",
                ),
            };
            match confirm_modal(ui, key, width, fresh, &title, &body, [keep, stop]) {
                Choice::Open => {}
                Choice::Keep => self.ask = None,
                Choice::Stop => {
                    apply(question, mgr);
                    self.ask = None;
                }
            }
        }
        outcome
    }

    fn row(
        ui: &mut egui::Ui,
        phone: bool,
        (job, move_up, restore): (&Job, bool, bool),
        now: Instant,
        queue: &mut dyn QueueSink,
        outcome: &mut Option<Outcome>,
        asked: &mut Option<JobId>,
    ) -> bool {
        let row = describe(job, now);
        let title = job.request.as_ref().map_or(job.game(), |r| {
            r.commands
                .first()
                .filter(|c| c.first().is_some_and(|s| s == "import"))
                .and_then(|c| c.get(1))
                .and_then(|path| std::path::Path::new(path).file_stem())
                .and_then(|s| s.to_str())
                .filter(|s| {
                    !r.title.chars().any(char::is_lowercase) && s.eq_ignore_ascii_case(&r.title)
                })
                .unwrap_or(&r.title)
        });
        let targets = job.request.as_ref().map_or("", |r| r.targets.as_str());
        let name = |ui: &mut egui::Ui| {
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = if phone { 6. } else { 4. };
                ui.label(RichText::new(title).font(bold(15.)));
                if !targets.is_empty() {
                    ui.label(RichText::new(targets).size(12.).color(tone_mut()));
                }
            });
        };
        let status = |ui: &mut egui::Ui| {
            ui.vertical(|ui| {
                ui.spacing_mut().item_spacing.y = if phone { 8. } else { 6. };
                let color = if matches!(job.state(), JobState::Failed(_)) {
                    tone_error()
                } else {
                    tone_ink()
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
                    ui.painter().rect_filled(rail, 5, tone_soft());
                    let mut bar = rail;
                    if let Some(f) = row.fraction {
                        bar.set_width(rail.width() * f as f32);
                        ui.painter()
                            .with_clip_rect(bar)
                            .rect_filled(rail, 5, tone_accent());
                    } else {
                        let active = job.progress.pause != BuildPause::Held;
                        let t = if active {
                            ui.input(|i| i.time) as f32
                        } else {
                            0.
                        };
                        bar.set_width(rail.width() * 0.18);
                        bar = bar.translate(vec2(
                            (rail.width() - bar.width()) * (0.5 + 0.5 * (t * 3.).sin()),
                            0.,
                        ));
                        if active {
                            ui.ctx().request_repaint();
                        }
                        ui.painter().rect_filled(bar, 5, tone_accent());
                    }
                }
                let line = [row.note.as_deref(), row.eta.as_deref()]
                    .into_iter()
                    .flatten()
                    .collect::<Vec<_>>()
                    .join(" · ");
                if !line.is_empty() {
                    ui.label(RichText::new(line).size(12.).color(tone_mut()));
                }
            });
        };
        let mut moved = false;
        let mut buttons = |ui: &mut egui::Ui| {
            ui.spacing_mut().item_spacing.x = 10.;
            let first = match job.state() {
                JobState::Active if queue.can_pause_job(job.id()) => {
                    let paused = job.progress.pause != BuildPause::Running;
                    Some((
                        "pause",
                        if paused { "Resume" } else { "Pause" },
                        if paused { 66. } else { 52. },
                    ))
                }
                JobState::Waiting if move_up => Some(("move-up", "Move up", 70.)),
                JobState::Done => Some(("details", "View result", 83.)),
                _ => None,
            };
            if let Some((action, label, width)) = first {
                let button = row_button(ui, action, label, if phone { width } else { 96. }, phone);
                if restore {
                    button.request_focus();
                }
                if button.clicked() {
                    match job.state() {
                        JobState::Active => {
                            queue.pause_job(job.id(), job.progress.pause == BuildPause::Running)
                        }
                        JobState::Waiting => moved = queue.move_job_up(job.id()),
                        _ => *outcome = Some(Outcome::Details(job.id())),
                    }
                }
            } else if !phone {
                ui.add_space(106.);
            }
            let (label, width) = match job.state() {
                JobState::Active => ("Cancel build", 94.),
                JobState::Waiting => ("Remove", 66.),
                JobState::Done => ("Dismiss", 63.),
                JobState::Failed(_) | JobState::Cancelled => ("Details", 66.),
                JobState::Cancelling => return,
            };
            let button = row_button(ui, label, label, if phone { width } else { 120. }, phone);
            if restore && first.is_none() {
                button.request_focus();
            }
            if button.clicked() {
                match job.state() {
                    JobState::Active => *asked = Some(job.id()),
                    JobState::Waiting => {
                        if queue.remove_job(job.id()) {
                            *outcome = Some(Outcome::Forget(job.id()));
                        }
                    }
                    JobState::Done => {
                        if queue.dismiss_job(job.id()) {
                            *outcome = Some(Outcome::Forget(job.id()));
                        }
                    }
                    _ => *outcome = Some(Outcome::Details(job.id())),
                }
            }
        };
        if phone {
            ui.add_space(8.);
            name(ui);
            ui.add_space(6.);
            status(ui);
            ui.add_space(5.);
            ui.horizontal(|ui| buttons(ui));
            ui.add_space(8.);
        } else {
            ui.allocate_ui_with_layout(
                vec2(ui.available_width(), 64.),
                egui::Layout::left_to_right(egui::Align::Center),
                |ui| {
                    ui.spacing_mut().item_spacing.x = 24.;
                    let space = (ui.available_width() - 274.).max(280.);
                    let column = space * (5. / 9.);
                    ui.allocate_ui(vec2(column, 44.), |ui| {
                        ui.set_width(column);
                        name(ui);
                    });
                    ui.allocate_ui(vec2(space - column, 44.), |ui| {
                        ui.set_width(space - column);
                        status(ui);
                    });
                    buttons(ui);
                },
            );
        }
        moved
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
        assert_eq!(row.headline, "Queued");
        assert_eq!((row.fraction, row.eta, row.note), (None, None, None));
    }

    #[test]
    fn build_estimate_includes_the_weight_of_later_work() {
        let mut q = BuildQueue::new();
        let id = active(&mut q);
        let now = Instant::now();
        let p = &mut q.job_mut(id).unwrap().progress;
        p.started = ago(now, 40);
        assert!(p.event(r#"{"row":"","stage":"compile","done":50,"total":100,"weights":{"current":60,"later":90,"source":"history"}}"#));
        p.stage_started = ago(now, 30);
        let row = describe(q.job(id).unwrap(), now);
        assert_eq!(row.eta.as_deref(), Some("About 2 min left"));
        assert_eq!(row.headline, "Compiling files · 50%");
    }

    #[test]
    fn a_later_target_is_not_free() {
        let mut q = BuildQueue::new();
        let id = active(&mut q);
        let now = Instant::now();
        let job = q.job_mut(id).unwrap();
        job.request = Some(crate::BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: None,
            title: "test".into(),
            project: "project".into(),
            host_dir: None,
            targets: String::new(),
            runtime: String::new(),
            commands: vec![vec!["build".into()], vec!["build".into()]],
            target_ms: vec![60_000, 90_000],
        });
        job.progress.started = ago(now, 40);
        job.progress.event(r#"{"row":"","stage":"compile","done":50,"total":100,"weights":{"current":60,"later":0}}"#);
        job.progress.stage_started = ago(now, 30);
        assert_eq!(describe(job, now).eta.as_deref(), Some("About 2 min left"));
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
        assert_eq!(row.headline, "Complete");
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
        fn move_job_up(&mut self, id: JobId) -> bool {
            self.0.move_up(id).unwrap()
        }
        fn remove_job(&mut self, id: JobId) -> bool {
            self.0.remove(id).is_ok()
        }
        fn dismiss_job(&mut self, id: JobId) -> bool {
            self.0.dismiss(id).is_ok()
        }
        fn can_pause_job(&self, id: JobId) -> bool {
            self.0.job(id).is_some_and(Job::can_pause)
        }
        fn pause_job(&mut self, id: JobId, on: bool) {
            self.0.job_mut(id).unwrap().progress.pause = if on {
                BuildPause::Held
            } else {
                BuildPause::Running
            };
        }
        fn cancel_job(&mut self, id: JobId) {
            let _ = self.0.request_cancel(id);
        }
    }

    fn drive_rows(
        sink: &mut Sink,
        width: f32,
        drive: impl FnOnce(&mut dyn FnMut(&[egui::Event]) -> egui::FullOutput),
    ) {
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let mut view = QueueView::default();
        let mut mgr = Manager::default();
        let rect = egui::Rect::from_min_size(egui::Pos2::ZERO, vec2(width, 900.));
        drive(&mut |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(rect),
                    events: events.to_vec(),
                    ..Default::default()
                },
                |ui| {
                    view.show(ui, rect, sink, &mut mgr, &[]);
                },
            )
        });
    }

    fn matching_buttons(out: &egui::FullOutput, label: &str) -> Vec<egui::Pos2> {
        out.shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(text) if text.galley.text() == label => {
                    Some(text.pos + text.galley.size() / 2.)
                }
                _ => None,
            })
            .collect()
    }

    fn click(frame: &mut dyn FnMut(&[egui::Event]) -> egui::FullOutput, at: egui::Pos2) {
        for pressed in [true, false] {
            frame(&[
                egui::Event::PointerMoved(at),
                egui::Event::PointerButton {
                    pos: at,
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                },
            ]);
        }
    }

    #[test]
    fn queue_header_buttons_match_row_button_font() {
        for width in [1280., 390.] {
            let mut sink = Sink(BuildQueue::new());
            active(&mut sink.0);
            drive_rows(&mut sink, width, |frame| {
                frame(&[]);
                let out = frame(&[]);
                for label in ["+ New build", "+ Add", "Cancel build"] {
                    let font = out.shapes.iter().find_map(|shape| match &shape.shape {
                        egui::Shape::Text(text) if text.galley.text() == label => {
                            Some(text.galley.job.sections[0].format.font_id.clone())
                        }
                        _ => None,
                    });
                    assert_eq!(
                        font,
                        Some(control(if width == 390. { 13. } else { 15. })),
                        "{label} at {width}"
                    );
                }
            });
        }
    }

    #[test]
    fn move_up_swaps_only_adjacent_waiting_jobs() {
        for width in [1280., 390.] {
            let mut sink = Sink(BuildQueue::new());
            let live = active(&mut sink.0);
            let first = sink.0.enqueue("First queued", "", &[], &[]);
            let second = sink.0.enqueue("Second queued", "", &[], &[]);
            drive_rows(&mut sink, width, |frame| {
                frame(&[]);
                let moves = matching_buttons(&frame(&[]), "Move up");
                assert_eq!(moves.len(), 1, "one movable row at {width}");
                click(frame, moves[0]);
            });
            assert_eq!(sink.0.active().unwrap().id(), live);
            assert_eq!(
                sink.0.waiting().map(Job::id).collect::<Vec<_>>(),
                [second, first]
            );
        }
    }

    #[test]
    fn remove_waiting_build_does_not_open_a_cancel_dialog() {
        let mut sink = Sink(BuildQueue::new());
        let live = active(&mut sink.0);
        let waiting = sink.0.enqueue("Waiting build", "", &[], &[]);
        drive_rows(&mut sink, 390., |frame| {
            frame(&[]);
            let remove = matching_buttons(&frame(&[]), "Remove");
            assert_eq!(remove.len(), 1);
            click(frame, remove[0]);
            assert!(!text_of(&frame(&[])).contains("Cancel this build?"));
        });
        assert!(sink.0.job(waiting).is_none());
        assert_eq!(sink.0.active().unwrap().id(), live);
    }

    #[test]
    fn dismiss_removes_the_completed_row_without_changing_other_jobs_or_outputs() {
        for width in [1280., 390.] {
            let output = tempfile::NamedTempFile::new().unwrap();
            let mut sink = Sink(BuildQueue::new());
            let done = active(&mut sink.0);
            sink.0.job_mut(done).unwrap().progress.executable = Some(output.path().into());
            sink.0.complete(done).unwrap();
            let live = active(&mut sink.0);
            drive_rows(&mut sink, width, |frame| {
                frame(&[]);
                let dismiss = matching_buttons(&frame(&[]), "Dismiss");
                assert_eq!(
                    dismiss.len(),
                    1,
                    "only the finished row may be dismissed at {width}"
                );
                click(frame, dismiss[0]);
                assert!(matching_buttons(&frame(&[]), "Dismiss").is_empty());
            });
            assert!(sink.0.job(done).is_none());
            assert_eq!(sink.0.active().unwrap().id(), live);
            assert!(output.path().exists());
        }
    }

    #[test]
    fn pause_and_resume_controls_follow_the_live_job_at_both_widths() {
        for width in [1280., 390.] {
            let mut sink = Sink(BuildQueue::new());
            active(&mut sink.0);
            sink.0.enqueue("Waiting build", "", &[], &[]);
            drive_rows(&mut sink, width, |frame| {
                frame(&[]);
                let pause = matching_buttons(&frame(&[]), "Pause");
                assert_eq!(pause.len(), 1, "only the live build shows Pause at {width}");
                click(frame, pause[0]);
                let resume = matching_buttons(&frame(&[]), "Resume");
                assert_eq!(resume.len(), 1);
                click(frame, resume[0]);
                assert_eq!(matching_buttons(&frame(&[]), "Pause").len(), 1);
            });
        }
    }

    #[test]
    fn a_matching_import_preserves_the_users_capitalization_in_queue() {
        let mut q = BuildQueue::new();
        let id = active(&mut q);
        q.job_mut(id).unwrap().request = Some(crate::BuildRequest {
            cache_namespace: None,
            source: None,
            originals: Default::default(),
            kind: crate::platform::BuildKind::Game,
            web_jobs: 0,
            library: None,
            inputs: None,
            title: "LANE CHECK".into(),
            project: "LANE_CHECK".into(),
            host_dir: None,
            targets: String::new(),
            runtime: String::new(),
            target_ms: vec![],
            commands: vec![vec!["import".into(), "Lane check.gb".into()]],
        });
        let ctx = egui::Context::default();
        let mut view = QueueView::default();
        let mut mgr = Manager::default();
        let mut sink = Sink(q);
        install_fonts(&ctx);
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            view.show(ui, ui.max_rect(), &mut sink, &mut mgr, &[]);
        });
        let text = text_of(&out);
        assert!(text.contains("Lane check"), "{text}");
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
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(rect),
                    events: ev,
                    ..Default::default()
                },
                |ui| {
                    view.show(ui, rect, sink, &mut Manager::default(), &[]);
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

    fn text_of(out: &egui::FullOutput) -> String {
        out.shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_string()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    fn frames(view: &mut QueueView, mgr: &mut Manager, tab: Tab, n: usize) -> String {
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let rect = egui::Rect::from_min_size(egui::pos2(0., 0.), vec2(1000., 700.));
        view.open_tab(tab);
        let mut text = String::new();
        for _ in 0..n {
            let out = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(rect),
                    ..Default::default()
                },
                |ui| {
                    view.show(ui, rect, &mut crate::queue::Recorder::default(), mgr, &[]);
                },
            );
            if tab == Tab::Get {
                let y = |label| {
                    out.shapes.iter().find_map(|shape| match &shape.shape {
                        egui::Shape::Text(t) if t.galley.text() == label => Some(t.pos.y),
                        _ => None,
                    })
                };
                if let Some(files) = y("Files to download") {
                    assert!(y("Download").unwrap() < files, "summary precedes file list");
                }
            }
            text = text_of(&out);
        }
        text
    }

    #[test]
    fn the_tabs_say_what_is_waiting_and_the_queue_lists_no_downloads_by_default() {
        let mut view = QueueView::default();
        let mut mgr = Manager::default();
        let text = frames(&mut view, &mut mgr, Tab::Queue, 3);
        for word in [
            "Activity",
            "Queue",
            "Get components",
            "Installed",
            "No downloads queued.",
            "Get relift and runtimes",
            "Simultaneous downloads",
            "+ Add",
        ] {
            assert!(text.contains(word), "missing {word:?} in {text}");
        }
        assert!(!text.contains("Pause"), "nothing to pause yet");
    }

    #[test]
    fn completed_manual_downloads_offer_continue_only_after_success() {
        use crate::downloads::{FileTransport, Item, State};
        let dir = tempfile::tempdir().unwrap();
        let asset = dir.path().join("asset");
        crate::fixture_file(&asset, b"real local transfer").unwrap();
        let mut mgr = Manager::new(
            Some(dir.path().join("components")),
            None,
            std::sync::Arc::new(FileTransport),
        );
        let mut view = QueueView::default();
        let draw = |view: &mut QueueView, mgr: &mut Manager| frames(view, mgr, Tab::Queue, 2);
        assert!(!draw(&mut view, &mut mgr).contains("Continue"));
        let item = |url: &std::path::Path, name: &str| Item {
            name: name.into(),
            url: url.display().to_string(),
            size: None,
            sha256: None,
            mirrors: vec![],
            dest: dir.path().join(name),
        };
        mgr.queue().add(item(&asset, "component"));
        let until_idle = |view: &mut QueueView, mgr: &mut Manager| {
            let end = std::time::Instant::now() + std::time::Duration::from_secs(3);
            while mgr.queue().unfinished() != 0 {
                assert!(std::time::Instant::now() < end);
                mgr.tick();
                std::thread::yield_now();
            }
            draw(view, mgr)
        };
        let completed = until_idle(&mut view, &mut mgr);
        assert_eq!(mgr.views()[0].state, State::Done);
        assert!(
            completed.contains("Downloads complete") && completed.contains("Continue"),
            "{completed}"
        );
        mgr.queue().add(item(&dir.path().join("missing"), "broken"));
        let failed = until_idle(&mut view, &mut mgr);
        assert!(
            failed.contains("1 download failed") && !failed.contains("Continue"),
            "{failed}"
        );
    }

    #[test]
    fn get_components_without_a_published_release_says_so_and_offers_no_download() {
        let mut view = QueueView::default();
        let mut mgr = Manager::default();
        let text = frames(&mut view, &mut mgr, Tab::Get, 3);
        assert!(text.contains(crate::manager::NO_INDEX), "{text}");
        assert!(!text.contains("Download"), "{text}");
    }

    #[test]
    fn installed_with_nothing_on_disk_says_so() {
        let mut view = QueueView::default();
        let mut mgr = Manager::default();
        let text = frames(&mut view, &mut mgr, Tab::Installed, 3);
        assert!(text.contains("No components installed yet."), "{text}");
    }

    #[test]
    fn confirming_a_download_cancel_asks_first_and_removes_only_that_file() {
        use crate::downloads::{FileTransport, State};
        let dir =
            std::env::temp_dir().join(format!("relift-launcher-ui-dl-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        crate::fixture_file(dir.join("a.bin"), vec![1u8; 10]).unwrap();
        let mut mgr = Manager::new(
            Some(dir.join("root")),
            None,
            std::sync::Arc::new(FileTransport),
        );
        let item = |n: &str| crate::downloads::Item {
            name: n.into(),
            url: dir.join("a.bin").display().to_string(),
            size: Some(10),
            sha256: None,
            mirrors: vec![],
            dest: dir.join(format!("out-{n}")),
        };
        mgr.queue().set_limit(1);
        let first = mgr.queue().add(item("one"));
        let second = mgr.queue().add(item("two"));
        // Pausing the second keeps it out of the way, then cancelling it through the dialog's
        // answer leaves the first alone.
        mgr.queue().pause(second);
        let mut view = QueueView {
            ask: Some(Confirm::Download(second)),
            ..Default::default()
        };
        assert!(view.confirming(), "the question is open until answered");
        apply(view.ask.take().unwrap(), &mut mgr);
        let states: Vec<_> = mgr.views().into_iter().map(|v| (v.id, v.state)).collect();
        assert_eq!(states[1], (second, State::Cancelled));
        assert_ne!(states[0].1, State::Cancelled);
        let _ = first;
    }

    #[test]
    fn components_put_the_two_cli_actions_together_without_preselecting_downloads() {
        let (dir, index) = crate::manager::tests::release("cli-actions-layout");
        let mut mgr = Manager::new(
            Some(dir.join("root")),
            Some(&index),
            std::sync::Arc::new(crate::FileTransport),
        );
        mgr.set_host("linux-x64");
        for size in [vec2(1280., 800.), vec2(390., 844.)] {
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            let rect = egui::Rect::from_min_size(egui::Pos2::ZERO, size);
            let mut view = QueueView::default();
            view.open_tab(Tab::Get);
            let mut output = egui::FullOutput::default();
            for _ in 0..3 {
                output = crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        screen_rect: Some(rect),
                        ..Default::default()
                    },
                    |ui| {
                        view.show(
                            ui,
                            rect,
                            &mut crate::queue::Recorder::default(),
                            &mut mgr,
                            &[],
                        );
                    },
                );
            }
            let text_position = |label| {
                output
                    .shapes
                    .iter()
                    .find_map(|s| match &s.shape {
                        egui::Shape::Text(t) if t.galley.text() == label => {
                            Some(t.visual_bounding_rect().center())
                        }
                        _ => None,
                    })
                    .unwrap_or_else(|| panic!("{label}: {}", text_of(&output)))
            };
            let install = text_position("Install relift CLI only");
            let releases = text_position("Get launcher releases…");
            if size.x < 600. {
                assert!(
                    releases.y - install.y >= 44. && (install.x - releases.x).abs() < 4.,
                    "narrow actions must stack: {install:?} {releases:?}"
                );
            } else {
                assert!(
                    (install.y - releases.y).abs() < 4. && install.x < releases.x,
                    "wide actions must share a row: {install:?} {releases:?}"
                );
            }
            text_position(
                "Choose what you want to build and where it will run. Shared tools download once.",
            );
        }
        assert!(!mgr.selection.cli && mgr.views().is_empty());
    }

    #[test]
    fn published_cli_card_and_apple_requirements_follow_the_catalog() {
        let (dir, index) = crate::manager::tests::release("ui-apple");
        let path = dir.join("runtime-gb-v1.0.0").join("manifest.json");
        let data = std::fs::read_to_string(&path)
            .unwrap()
            .replace("linux-x64", "ios-arm64");
        crate::fixture_file(path, data).unwrap();
        let mut mgr = Manager::new(
            Some(dir.join("root")),
            Some(&index),
            std::sync::Arc::new(crate::FileTransport),
        );
        mgr.set_host("linux-x64");
        let text = frames(&mut QueueView::default(), &mut mgr, Tab::Get, 3);
        for label in [
            "relift CLI · Stable",
            "Get launcher",
            "Apple SDKs and signing tools require a Mac and are not included.",
        ] {
            assert!(text.contains(label), "{label} missing: {text}");
        }
    }

    #[test]
    fn cli_prerelease_card_is_labeled_preview() {
        let (dir, index) = crate::manager::tests::release("ui-cli-preview");
        let tag = "cli-v2.0.0-beta.1";
        let files = [("relift-linux-x64", 4, "a".repeat(64))];
        let files: Vec<_> = files.iter().map(|(n, s, h)| (*n, *s, h.as_str())).collect();
        let manifest = crate::releases::testing::manifest(tag, (20, 20, 20), &[], &files);
        std::fs::create_dir_all(dir.join(tag)).unwrap();
        crate::fixture_file(dir.join(tag).join("manifest.json"), &manifest).unwrap();
        let entry = crate::releases::testing::entry(tag, &format!("{tag}/"), &files, &manifest);
        crate::fixture_file(&index, serde_json::to_vec(&[entry]).unwrap()).unwrap();
        let mut mgr = Manager::desktop(Some(dir.join("root")), Some(&index), true);
        mgr.set_host("linux-x64");
        let text = frames(&mut QueueView::default(), &mut mgr, Tab::Get, 3);
        assert!(text.contains("relift CLI · Preview"), "{text}");
        assert!(!text.contains("relift CLI · Stable"), "{text}");
    }

    #[test]
    fn get_components_lists_only_what_the_index_offers_and_asks_for_a_pick() {
        let dir =
            std::env::temp_dir().join(format!("relift-launcher-ui-idx-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let index = dir.join("releases.json");
        let files = [("runtime-gb.tar.zst", 5_000_000, "a".repeat(64))];
        let files: Vec<_> = files.iter().map(|(n, s, h)| (*n, *s, h.as_str())).collect();
        let text = crate::releases::testing::manifest(
            "runtime-gb-v1.0.0",
            (20, 20, 20),
            &["linux-x64"],
            &files,
        );
        std::fs::create_dir_all(dir.join("runtime-gb-v1.0.0")).unwrap();
        crate::fixture_file(dir.join("runtime-gb-v1.0.0/manifest.json"), &text).unwrap();
        let release = crate::releases::testing::entry(
            "runtime-gb-v1.0.0",
            "runtime-gb-v1.0.0/",
            &files,
            &text,
        );
        crate::fixture_file(&index, serde_json::to_vec(&[release]).unwrap()).unwrap();
        let mut mgr = Manager::new(
            Some(dir.join("root")),
            index.to_str(),
            std::sync::Arc::new(crate::FileTransport),
        );
        let mut view = QueueView::default();
        let text = frames(&mut view, &mut mgr, Tab::Get, 3);
        for word in [
            "Source platforms",
            "Build targets",
            "Game Boy",
            "Linux",
            "Select a source and target",
            "0 sources · 0 targets",
        ] {
            assert!(text.contains(word), "missing {word:?} in {text}");
        }
        assert!(!text.contains("Nintendo"), "only what the release lists");
        // Ticking a source and a target is what makes a file appear in the plan, and only that.
        mgr.selection.guests.insert("gb".into());
        let partial = frames(&mut view, &mut mgr, Tab::Get, 3);
        assert!(partial.contains("Select a source and target"), "{partial}");
        mgr.selection.hosts.insert("linux-x64".into());
        let text = frames(&mut view, &mut mgr, Tab::Get, 3);
        assert!(text.contains("1 file · 5.0 MB"), "{text}");
    }
}
