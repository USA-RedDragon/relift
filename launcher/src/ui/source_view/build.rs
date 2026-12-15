//! Build status comes only from the queue and relift's progress events.
use super::*;
use crate::{Job, JobId, JobState};
use resources_view::estimate;
use review::Review;

pub(super) struct Build {
    id: JobId,
    registered: bool,
    pub(super) confirm: bool,
    pub(super) navigate: Option<bool>,
    launch: Option<(String, Option<String>)>,
}

impl Build {
    pub(super) fn new(id: JobId) -> Self {
        Self {
            id,
            registered: false,
            confirm: false,
            navigate: None,
            launch: None,
        }
    }
    pub(super) fn snapshot(&mut self, queue: &mut dyn QueueSink) -> Option<Job> {
        let job = queue.job(self.id)?;
        if *job.state() == JobState::Done && !self.registered {
            self.registered = true;
            self.launch = job
                .progress
                .executable
                .as_deref()
                .and_then(|p| queue.register_output(p));
        }
        Some(job)
    }
    pub(super) fn footer(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        y: f32,
        job: &Job,
        queue: &mut dyn QueueSink,
    ) -> bool {
        if matches!(job.state(), JobState::Active | JobState::Waiting) {
            let rect = Rect::from_center_size(pos2(body.right() - 80., y), vec2(128., 44.));
            let clicked = button(ui, rect, "Cancel build");
            ui.painter()
                .rect_stroke(rect, 8, Stroke::new(1., LINE), egui::StrokeKind::Inside);
            ui.painter().text(
                rect.center(),
                Align2::CENTER_CENTER,
                "Cancel build",
                bold(14.),
                INK,
            );
            self.confirm |= clicked;
            if self.confirm {
                let frame = egui::Frame::popup(&ui.ctx().global_style())
                    .inner_margin(20)
                    .corner_radius(12);
                let modal = egui::Modal::new(egui::Id::new(("cancel", self.id.0)))
                    .frame(frame)
                    .show(ui.ctx(), |ui| {
                        ui.set_width((body.width() - 72.).clamp(260., 380.));
                        ui.heading("Cancel this build?");
                        ui.label("Other queued builds will continue.");
                        ui.add_space(12.);
                        ui.horizontal(|ui| {
                            let w = ((ui.available_width() - 12.) / 2.).min(136.);
                            ui.spacing_mut().item_spacing.x = 12.;
                            ui.add_space((ui.available_width() - w * 2. - 12.).max(0.));
                            let keep = ui.add_sized([w, 44.], egui::Button::new("Keep building"));
                            if clicked || ui.memory(|m| m.focused().is_none()) {
                                keep.request_focus();
                            }
                            if keep.clicked() {
                                self.confirm = false;
                            }
                            if ui
                                .add_sized(
                                    [w, 44.],
                                    egui::Button::new(RichText::new("Cancel build").color(PAPER))
                                        .fill(ERROR),
                                )
                                .clicked()
                            {
                                queue.cancel_job(self.id);
                                self.confirm = false;
                            }
                        });
                    });
                if modal.should_close() {
                    self.confirm = false;
                }
            }
            return false;
        }
        self.confirm = false;
        let rect = Rect::from_center_size(pos2(body.left() + 68., y), vec2(108., 44.));
        let label = match job.state() {
            JobState::Failed(_) | JobState::Cancelled => "Back",
            JobState::Done => "New build",
            _ => return false,
        };
        let back = button(ui, rect, label);
        ui.painter()
            .rect_stroke(rect, 8, Stroke::new(1., LINE), egui::StrokeKind::Inside);
        ui.painter()
            .text(rect.center(), Align2::CENTER_CENTER, label, bold(14.), INK);
        if let Some((id, _)) = &self.launch {
            let launch = Rect::from_center_size(pos2(body.right() - 72., y), vec2(116., 44.));
            if button(ui, launch, "Launch") {
                queue.send(QueueEvent::Launch(id.clone()));
            }
            ui.painter().rect_filled(launch, 8, ACCENT);
            ui.painter().text(
                launch.center(),
                Align2::CENTER_CENTER,
                "Launch",
                bold(14.),
                PAPER,
            );
        }
        back
    }
}

pub(super) fn download(ui: &mut Ui, phone: bool, review: &Review) {
    ui.label(RichText::new("Download build tools").font(bold(if phone { 24. } else { 28. })));
    ui.label("Install the missing tools, then choose Check again.");
    if let Some(error) = &review.error {
        ui.colored_label(ERROR, error);
    }
    for name in &review.missing {
        ui.separator();
        ui.label(RichText::new(name).font(bold(15.)));
        let url = match name.as_str() {
            "AppImage tool" => "https://github.com/AppImage/appimagetool/releases",
            "Ninja" => "https://ninja-build.org/",
            "C compiler" => "https://releases.llvm.org/",
            "Android SDK" => "https://developer.android.com/studio",
            n if n.starts_with("Android NDK") => "https://developer.android.com/ndk/downloads",
            n if n.starts_with("Xcode") => "https://developer.apple.com/xcode/",
            _ => {
                ui.label("Check your relift installation and tool paths.");
                continue;
            }
        };
        ui.label(RichText::new(url).color(MUT));
        ui.add_sized(
            [200., 44.],
            egui::Hyperlink::from_label_and_url("Open download page", url),
        );
    }
}

fn percent(fraction: f64) -> u8 {
    (fraction * 100.).floor() as u8
}

fn stage_eta(whole_ms: u64, stage_ms: u64, f: f64) -> Option<u64> {
    if stage_ms < 2000 || stage_ms > whole_ms || !(0. < f && f < 1.) {
        return None;
    }
    Some((stage_ms as f64 * (1. - f) / f).round() as u64)
}

fn remaining(ms: u64) -> String {
    if ms < 5_000 {
        "Est. under 5 sec left".into()
    } else if ms < 57_500 {
        format!("About {} sec left", (ms + 2500) / 5000 * 5)
    } else {
        format!(
            "{} left",
            estimate(ms.max(60000)).replace("about ", "About ")
        )
    }
}

fn status(line: &str) -> Option<&'static str> {
    line.split_whitespace()
        .take(2)
        .find_map(|stage| match stage {
            "analyze" | "discover" => Some("Reading the program"),
            "lift" => Some("Translating code"),
            "emit" => Some("Writing source files"),
            "tools" => Some("Preparing tools"),
            "compile" => Some("Compiling files"),
            "package" => Some("Packaging the program"),
            "cold" => Some("Preparing code"),
            "extract" => Some("Extracting source"),
            _ => None,
        })
}

pub(super) fn show(ui: &mut Ui, phone: bool, job: &Job, review: &Review, build: &mut Build) {
    let progress = &job.progress;
    let current = progress
        .stage
        .as_ref()
        .and_then(crate::jobs::Stage::fraction);
    ui.visuals_mut().widgets.noninteractive.bg_stroke.color = SOFT;
    let done = *job.state() == JobState::Done;
    let heading = match job.state() {
        JobState::Waiting => "Waiting in queue".into(),
        JobState::Failed(_) => "Build failed".into(),
        JobState::Cancelled => "Build cancelled".into(),
        JobState::Cancelling => "Stopping build".into(),
        JobState::Done => "Build complete".into(),
        JobState::Active => format!("Building {}", job.game()),
    };
    ui.label(RichText::new(heading).font(bold(if phone { 21. } else { 26. })));
    let title = build
        .launch
        .as_ref()
        .and_then(|(_, title)| title.as_deref())
        .unwrap_or(job.game());
    ui.label(RichText::new(if done { title } else { &review.targets }).color(MUT));
    ui.add_space(18.);
    if let JobState::Failed(message) = job.state() {
        ui.colored_label(ERROR, message);
    }
    if done {
        if build.launch.is_some() {
            ui.label("Ready to launch on this device.");
        }
        let good = Color32::from_rgb(0, 119, 108);
        egui::Frame::new()
            .inner_margin(16)
            .corner_radius(9)
            .fill(BG)
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.scope(|ui| {
                    ui.spacing_mut().interact_size.y = 22.;
                    ui.horizontal(|ui| {
                        ui.spacing_mut().item_spacing.x = 4.;
                        let (mark, _) = ui.allocate_exact_size(vec2(12., 14.), Sense::hover());
                        let c = mark.center();
                        let stroke = Stroke::new(1.8, good);
                        ui.painter()
                            .line_segment([c + vec2(-4.5, 0.5), c + vec2(-1.5, 3.5)], stroke);
                        ui.painter()
                            .line_segment([c + vec2(-1.5, 3.5), c + vec2(5., -4.)], stroke);
                        ui.label(RichText::new("Program built").font(bold(15.)).color(good));
                    });
                });
            });
        ui.add_space(8.);
        ui.label(RichText::new("OUTPUTS").font(bold(11.)).color(MUT));
        ui.horizontal_wrapped(|ui| {
            ui.label(&review.targets);
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.colored_label(good, "Ready");
            });
        });
        ui.separator();
        for dir in review.rows_output() {
            review::wrapped_value(ui, dir);
        }
    } else if *job.state() == JobState::Active {
        let commands = &review.request.commands;
        let args = &commands[progress.command];
        ui.label(RichText::new("CPU · PROGRAM").font(bold(11.)).color(MUT));
        let stage = if args[0] == "import" {
            "Importing source"
        } else {
            progress
                .stage
                .as_ref()
                .and_then(|s| status(&s.stage))
                .unwrap_or("Building program")
        };

        ui.horizontal(|ui| {
            ui.label(RichText::new(stage).font(bold(16.)));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(n) = current.map(percent) {
                    ui.label(RichText::new(format!("{n}%")).font(bold(16.)));
                } else {
                    ui.label(format!(
                        "Step {} of {}",
                        progress.command + 1,
                        commands.len()
                    ));
                }
            });
        });
        ui.add_space(4.);
        let (rail, _) = ui.allocate_exact_size(vec2(ui.available_width(), 12.), Sense::hover());
        ui.painter().rect_filled(rail, 5, SOFT);
        let mut bar = rail;
        if let Some(n) = current {
            bar.set_width(rail.width() * n as f32);
        } else {
            let t = ui.input(|i| i.time) as f32;
            bar.set_width(rail.width() * 0.18);
            bar = bar.translate(vec2(
                (rail.width() - bar.width()) * (0.5 + 0.5 * (t * 3.).sin()),
                0.,
            ));
        }
        ui.painter().rect_filled(bar, 5, ACCENT);
    }
    if let Some(start) = progress.started {
        let now = progress.finished.unwrap_or_else(std::time::Instant::now);
        let elapsed = now.duration_since(start);
        let seconds = elapsed.as_secs();
        ui.horizontal_wrapped(|ui| {
            ui.label(
                RichText::new(format!("{seconds} sec elapsed"))
                    .size(13.)
                    .color(MUT),
            );
            let predicted = current.and_then(|f| {
                let stage = now.duration_since(progress.stage_started?);
                stage_eta(elapsed.as_millis() as u64, stage.as_millis() as u64, f)
            });
            if let Some(ms) = predicted.filter(|ms| *ms > 0 && *job.state() == JobState::Active) {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(
                        RichText::new(format!("{} in this step", remaining(ms)))
                            .size(13.)
                            .color(MUT),
                    );
                });
            }
        });
    }
    if matches!(
        job.state(),
        JobState::Active | JobState::Waiting | JobState::Done
    ) {
        if !done {
            ui.separator();
        }
        ui.horizontal(|ui| {
            for (label, new) in [("Library", false), ("New project", true)] {
                if ui
                    .add_sized(
                        [if new { 112. } else { 78. }, 44.],
                        egui::Button::new(label),
                    )
                    .clicked()
                {
                    build.navigate = Some(new);
                }
            }
        });
    }
    if !progress.lines.is_empty() {
        ui.visuals_mut().widgets.inactive.fg_stroke.color = ACCENT;
        ui.spacing_mut().icon_width = 18.;
        ui.collapsing(
            RichText::new("Build log").font(bold(15.)).color(ACCENT),
            |ui| {
                for line in &progress.lines {
                    ui.monospace(line);
                }
            },
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn waiting_build_offers_cancel() {
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue("test", "", &[], &[]);
        let mut build = Build::new(id);
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let out = ctx.run_ui(Default::default(), |ui| {
            build.footer(
                ui,
                ui.max_rect(),
                50.,
                q.job(id).unwrap(),
                &mut crate::queue::Recorder::default(),
            );
        });
        assert!(out.shapes.iter().any(
            |s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text() == "Cancel build")
        ));
    }
    #[test]
    fn bootstrap_does_not_turn_four_percent_into_five_seconds_left() {
        assert_eq!(stage_eta(23_000, 210, 0.04), None);
        assert_eq!(stage_eta(23_000, 23_000, 0.04), Some(552_000));
        assert_eq!(status("tools"), Some("Preparing tools"));
    }
    #[test]
    fn technical_output_stays_in_the_log() {
        assert_eq!(status("warning cpu: clang 512-bit vector code"), None);
        assert_eq!(
            status("rom analyze  1,324 functions, 112 unresolved  42.4 s"),
            Some("Reading the program")
        );
        assert_eq!(
            status("rom lift  4 nop sleds  0.0 s"),
            Some("Translating code")
        );
        assert_eq!(
            status("compile  1,200/2,400 files (50%)  10 s"),
            Some("Compiling files")
        );
    }
    #[test]
    fn machine_counts_drive_progress_before_any_human_percentage() {
        let mut progress = crate::jobs::Progress::default();
        assert!(progress.event(r#"{"row":"rom","stage":"compile","done":1,"total":50}"#));
        assert!(!progress.event("warning: processing files"));
        assert_eq!(
            progress
                .stage
                .as_ref()
                .and_then(crate::jobs::Stage::fraction)
                .map(percent),
            Some(2)
        );
        assert!(progress.event(r#"{"row":"rom","stage":"compile","done":12,"total":null}"#));
        assert_eq!(
            progress
                .stage
                .as_ref()
                .and_then(crate::jobs::Stage::fraction),
            None
        );
        assert!(progress.event(r#"{"row":"rom","stage":"compile","done":null,"total":null}"#));
        assert!(progress.stage.is_none());
    }
    #[test]
    fn only_reported_stage_percentages_drive_the_bar() {
        let mut p = crate::jobs::Progress::default();
        assert!(!p.event("compile  1,200/2,400 files (50%)  10 s"));
        assert!(!p.event("(101%)"));
        assert!(p.stage.is_none());
    }
}
