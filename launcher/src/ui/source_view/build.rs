//! Build status comes only from the queue and relift's progress events.
use super::*;
use crate::{Job, JobId, JobState};
use resources_view::estimate;
use review::Review;

pub(super) struct Build {
    pub(super) id: JobId,
    registered: bool,
    pub(super) rebuild: bool,
    files: bool,
    pub(super) open_addons: bool,
    pub(super) confirm: bool,
    pub(super) navigate: Option<bool>,
    launch: Option<(String, Option<String>)>,
}

impl Build {
    /// The bottom-left button once a build is over. The mock calls it Back on every end state;
    /// starting another build is the body's own button.
    pub(super) fn footer_label(state: &JobState) -> Option<&'static str> {
        match state {
            JobState::Failed(_) | JobState::Cancelled | JobState::Done => Some("Back"),
            _ => None,
        }
    }

    pub(super) fn new(id: JobId) -> Self {
        Self {
            id,
            registered: false,
            rebuild: false,
            files: false,
            open_addons: false,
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
            let clicked = button(ui, rect, "Cancel build", Role::Footer(0));
            ui.painter().rect_stroke(
                rect,
                8,
                Stroke::new(1., tone_line()),
                egui::StrokeKind::Inside,
            );
            ui.painter().text(
                rect.center(),
                Align2::CENTER_CENTER,
                "Cancel build",
                bold(14.),
                tone_ink(),
            );
            self.confirm |= clicked;
            if self.confirm {
                let width = (body.width() - 72.).clamp(260., 380.);
                if !crate::ui::queue_view::cancel_modal(ui, self.id, width, clicked, queue) {
                    self.confirm = false;
                }
            }
            return false;
        }
        self.confirm = false;
        let rect = Rect::from_center_size(pos2(body.left() + 68., y), vec2(108., 44.));
        let Some(label) = Self::footer_label(job.state()) else {
            return false;
        };
        let back = button(ui, rect, label, Role::Footer(0));
        ui.painter().rect_stroke(
            rect,
            8,
            Stroke::new(1., tone_line()),
            egui::StrokeKind::Inside,
        );
        ui.painter().text(
            rect.center(),
            Align2::CENTER_CENTER,
            label,
            bold(14.),
            tone_ink(),
        );
        if let Some((id, _)) = &self.launch {
            let launch = Rect::from_center_size(pos2(body.right() - 72., y), vec2(116., 44.));
            if button(ui, launch, "Launch", Role::Footer(0)) {
                queue.send(QueueEvent::Launch(id.clone()));
            }
            ui.painter().rect_filled(launch, 8, tone_accent());
            ui.painter().text(
                launch.center(),
                Align2::CENTER_CENTER,
                "Launch",
                bold(14.),
                tone_paper(),
            );
        }
        back
    }
}

pub(super) fn download(ui: &mut Ui, phone: bool, review: &Review) {
    ui.label(RichText::new("Download build tools").font(bold(if phone { 24. } else { 28. })));
    ui.label("Install the missing tools, then choose Check again.");
    if let Some(error) = &review.error {
        ui.colored_label(tone_error(), error);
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
            n if n.starts_with("Xcode") => {
                if cfg!(target_os = "macos") {
                    ui.label("For iOS, install Xcode and open it once to finish setup.");
                    ui.add_sized(
                        [220., 44.],
                        egui::Hyperlink::from_label_and_url(
                            "Open Xcode in App Store…",
                            "https://apps.apple.com/app/id497799835",
                        ),
                    )
                    .nav();
                } else {
                    ui.label("Requires a Mac with Apple developer tools.");
                }
                continue;
            }
            _ => {
                ui.label("Check your relift installation and tool paths.");
                continue;
            }
        };
        ui.label(RichText::new(url).color(tone_mut()));
        ui.add_sized(
            [200., 44.],
            egui::Hyperlink::from_label_and_url("Open download page", url),
        )
        .nav();
    }
}

pub(in crate::ui) fn percent(fraction: f64) -> u8 {
    (fraction * 100.).floor() as u8
}

pub(in crate::ui) fn stage_eta(whole_ms: u64, stage_ms: u64, f: f64) -> Option<u64> {
    if stage_ms < 2000 || stage_ms > whole_ms || !(0. < f && f < 1.) {
        return None;
    }
    Some((stage_ms as f64 * (1. - f) / f).round() as u64)
}

/// The rate is local to this batch: initial tool setup is not compiler work.
/// Older CLIs and commands without a plan can only predict the current step.
pub(in crate::ui) fn time_left(job: &Job, now: std::time::Instant) -> Option<String> {
    if job.state() != &JobState::Active {
        return None;
    }
    let p = &job.progress;
    let stage = p.stage.as_ref()?;
    let fraction = stage.fraction()?;
    let elapsed = now.saturating_duration_since(p.started?).as_millis() as u64;
    let sample = now.saturating_duration_since(p.stage_started?).as_millis() as u64;
    let step = stage_eta(elapsed, sample, fraction)?;
    let later = job.request.as_ref().map_or(Some(0), |request| {
        let pending = request.commands.len().saturating_sub(p.command + 1);
        let start = request.target_ms.len().checked_sub(pending)?;
        Some(
            request.target_ms[start..]
                .iter()
                .copied()
                .fold(0u64, u64::saturating_add),
        )
    });
    if let (Some(weights), Some(extra)) = (stage.weights.as_ref().filter(|w| w.current > 0), later)
    {
        let rate = weights.current as f64 * fraction / sample as f64;
        let left = step
            .saturating_add((weights.later as f64 / rate).round() as u64)
            .saturating_add(extra);
        return (left > 0).then(|| remaining(left));
    }
    (step > 0).then(|| format!("{} in this step", remaining(step)))
}

pub(in crate::ui) fn remaining(ms: u64) -> String {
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

pub(in crate::ui) fn status(line: &str) -> Option<&'static str> {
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
    ui.visuals_mut().widgets.noninteractive.bg_stroke.color = tone_soft();
    let done = *job.state() == JobState::Done;
    if let Some(project) = review.request.library.as_ref().filter(|_| done) {
        let path = project.output();
        ui.label(RichText::new("Library built").font(bold(23.)));
        ui.label(
            RichText::new(format!("{} · {}", project.namespace, review.targets)).color(tone_mut()),
        );
        ui.add_space(8.);
        let w = ui.available_width();
        ui.horizontal_wrapped(|ui| {
            let label = if build.files {
                "Hide files"
            } else {
                "Show files"
            };
            if ui
                .add_sized(
                    [if phone { w } else { 100. }, 44.],
                    egui::Button::new(RichText::new(label).font(bold(14.)).color(tone_paper()))
                        .fill(tone_accent()),
                )
                .nav()
                .clicked()
            {
                build.files = !build.files;
            }
            let mods = project.guest == "windows";
            let size = [
                if !phone {
                    88.
                } else if mods {
                    (w - ui.spacing().item_spacing.x) / 2.
                } else {
                    w
                },
                44.,
            ];
            if ui
                .add_sized(
                    size,
                    egui::Button::new(RichText::new("Rebuild").font(bold(14.))),
                )
                .nav()
                .clicked()
                || (mods
                    && ui
                        .add_sized(
                            size,
                            egui::Button::new(RichText::new("Mods").font(bold(14.))),
                        )
                        .nav()
                        .clicked())
            {
                build.rebuild = true;
            }
        });
        if build.files {
            if let Ok(entries) = std::fs::read_dir(&path) {
                for file in entries.flatten().filter(|e| e.path().is_file()) {
                    review::wrapped_value(ui, &file.path().display().to_string());
                }
            }
        }
        ui.label(
            RichText::new(format!(
                "Active mods: {}",
                if project.active_mods().next().is_none() {
                    "None".into()
                } else {
                    project
                        .active_mods()
                        .filter_map(|m| m.file_name())
                        .map(|m| m.to_string_lossy())
                        .collect::<Vec<_>>()
                        .join(", ")
                }
            ))
            .color(tone_mut()),
        );
        ui.add_space(14.);
        ui.label(RichText::new("Output folder").font(bold(17.)));
        review::wrapped_value(ui, &review::short_path(&path));
        if ui
            .add_sized(
                [175., 44.],
                egui::Button::new(
                    RichText::new("Extra libraries folder")
                        .font(bold(14.))
                        .color(tone_accent()),
                )
                .frame(false),
            )
            .nav()
            .clicked()
        {
            build.open_addons = true;
        }
        ui.add_space(16.);
        ui.label(RichText::new("Build files").font(bold(17.)));
        for (title, file) in [
            ("Shared library", format!("lib{}.so", project.namespace)),
            ("Static library", format!("lib{}.a", project.namespace)),
            ("C header", format!("{}.h", project.namespace)),
            ("Capability report", "abi.json".into()),
        ] {
            if path.join(&file).is_file() {
                ui.horizontal_wrapped(|ui| {
                    ui.label(RichText::new(title).font(bold(14.)));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        ui.label(RichText::new(file).color(tone_mut()));
                    });
                });
                ui.separator();
            }
        }
        if let Ok(bytes) = std::fs::read(path.join("abi.json")) {
            if let Ok(report) = serde_json::from_slice::<serde_json::Value>(&bytes) {
                if let Some(n) = report["unlifted"].as_array().map(Vec::len) {
                    if n == 0 {
                        ui.colored_label(
                            if ui.visuals().dark_mode {
                                Color32::from_rgb(112, 225, 204)
                            } else {
                                Color32::from_rgb(0, 119, 108)
                            },
                            "All instructions found were translated.",
                        );
                    } else {
                        ui.colored_label(
                            tone_error(),
                            format!("{n} instructions could not be translated."),
                        );
                    }
                }
            }
        }
        ui.separator();
        review.show_interface(ui);
        return;
    }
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
    ui.label(RichText::new(if done { title } else { &review.targets }).color(tone_mut()));
    ui.add_space(18.);
    if let JobState::Failed(message) = job.state() {
        ui.colored_label(tone_error(), message);
    }
    if done {
        if build.launch.is_some() {
            ui.label("Ready to launch on this device.");
        }
        let good = if DARK.get() {
            Color32::from_rgb(94, 234, 212)
        } else {
            Color32::from_rgb(0, 119, 108)
        };
        egui::Frame::new()
            .inner_margin(16)
            .corner_radius(9)
            .fill(tone_bg())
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
        ui.label(RichText::new("OUTPUTS").font(bold(11.)).color(tone_mut()));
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
        ui.add_space(8.);
        ui.label(
            RichText::new("RUNTIME USED")
                .font(bold(11.))
                .color(tone_mut()),
        );
        ui.label(
            RichText::new(&review.request.runtime)
                .size(13.)
                .color(tone_mut()),
        );
    } else if *job.state() == JobState::Active {
        let commands = &review.request.commands;
        let args = &commands[progress.command];
        ui.label(
            RichText::new("CPU · PROGRAM")
                .font(bold(11.))
                .color(tone_mut()),
        );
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
        ui.painter().rect_filled(rail, 5, tone_soft());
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
        ui.painter().rect_filled(bar, 5, tone_accent());
    }
    if let Some(start) = progress.started {
        let now = progress.finished.unwrap_or_else(std::time::Instant::now);
        let elapsed = now.duration_since(start);
        let seconds = elapsed.as_secs();
        ui.horizontal_wrapped(|ui| {
            ui.label(
                RichText::new(format!("{seconds} sec elapsed"))
                    .size(13.)
                    .color(tone_mut()),
            );
            if let Some(label) = time_left(job, now) {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(label).size(13.).color(tone_mut()));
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
                    .nav()
                    .clicked()
                {
                    build.navigate = Some(new);
                }
            }
        });
    }
    if !progress.lines.is_empty() {
        ui.visuals_mut().widgets.inactive.fg_stroke.color = tone_accent();
        ui.spacing_mut().icon_width = 18.;
        ui.collapsing(
            RichText::new("Build log")
                .font(bold(15.))
                .color(tone_accent()),
            |ui| {
                for line in &progress.lines {
                    ui.monospace(line);
                }
            },
        )
        .header_response
        .nav();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn apple_tools_are_not_component_downloads() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let mut review =
            Review::library(crate::addons::Project::open(dir.path()).unwrap()).unwrap();
        review.missing.push("Xcode (iphoneos)".into());
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let out = ctx.run_ui(Default::default(), |ui| download(ui, false, &review));
        let labels = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert!(!labels.contains(&"Open download page"), "{labels:?}");
        assert!(labels.contains(&if cfg!(target_os = "macos") {
            "Open Xcode in App Store…"
        } else {
            "Requires a Mac with Apple developer tools."
        }));
    }

    #[test]
    fn the_bottom_left_button_is_back_once_a_build_is_over() {
        for state in [
            JobState::Done,
            JobState::Cancelled,
            JobState::Failed("x".into()),
        ] {
            assert_eq!(Build::footer_label(&state), Some("Back"));
        }
        assert_eq!(Build::footer_label(&JobState::Active), None);
    }
    #[test]
    fn library_result_reads_capability_arrays_and_offers_rebuild() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let project = crate::addons::Project::open(dir.path()).unwrap();
        std::fs::create_dir_all(project.output()).unwrap();
        crate::fixture_file(project.output().join("abi.json"), br#"{"unlifted":[]}"#).unwrap();
        let review = Review::library(project).unwrap();
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue("adder", "", &[], &[]);
        q.start_next();
        q.complete(id).unwrap();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let out = ctx.run_ui(Default::default(), |ui| {
            show(ui, false, q.job(id).unwrap(), &review, &mut Build::new(id))
        });
        for label in [
            "All instructions found were translated.",
            "Capability report",
            "Show files",
            "Rebuild",
            "Extra libraries folder",
        ] {
            assert!(
                out.shapes
                    .iter()
                    .any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==label)),
                "{label}"
            );
        }
    }
    #[test]
    fn dark_game_result_has_a_bright_success_label() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let mut review =
            Review::library(crate::addons::Project::open(dir.path()).unwrap()).unwrap();
        review.request.library = None;
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue("game", "", &[], &[]);
        q.start_next();
        q.complete(id).unwrap();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let old = DARK.replace(true);
        let out = ctx.run_ui(Default::default(), |ui| {
            show(ui, false, q.job(id).unwrap(), &review, &mut Build::new(id))
        });
        DARK.set(old);
        let color = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Program built" => {
                    Some(t.galley.job.sections[0].format.color)
                }
                _ => None,
            })
            .unwrap();
        assert!(color.g() > 200, "{color:?}");
    }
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
