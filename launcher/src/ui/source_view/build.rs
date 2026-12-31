//! Build status comes only from the queue and relift's progress events.
use super::*;
use crate::{Job, JobId, JobState};
use resources_view::estimate;
use review::Review;

pub(super) struct Build {
    pub(super) id: JobId,
    replacement: Option<String>,
    registered: bool,
    pub(super) library_action: Option<LibraryAction>,
    files: bool,
    pub(super) open_addons: bool,
    pub(super) confirm: bool,
    pub(super) navigate: Option<bool>,
    launch: Option<(String, Option<String>)>,
    focused_recovery: bool,
    pub(super) recovery_error: Option<String>,
    /// What the user chose on the browser's Result screen this frame.
    pub(super) web_action: Option<WebAction>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum LibraryAction {
    Rebuild,
    Mods,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum WebAction {
    Run,
    Save,
    Manage,
    ExportProject,
}

pub(super) fn memory_failure(job: &Job) -> bool {
    job.progress.out_of_memory && matches!(job.state(), JobState::Failed(_))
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
            replacement: None,
            registered: false,
            library_action: None,
            files: false,
            open_addons: false,
            confirm: false,
            navigate: None,
            launch: None,
            focused_recovery: false,
            recovery_error: None,
            web_action: None,
        }
    }
    pub(super) fn submit(
        queue: &mut dyn QueueSink,
        request: &crate::BuildRequest,
        replacement: Option<&str>,
    ) -> Result<Self, String> {
        let id = match replacement {
            Some(id) => queue.submit_replacement(id, request)?,
            None => queue.submit(request)?,
        };
        Ok(Self {
            replacement: replacement.map(str::to_owned),
            ..Self::new(id)
        })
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
        self.footer_for(&crate::platform::profile::CURRENT, ui, body, y, job, queue)
    }

    pub(super) fn footer_for(
        &mut self,
        profile: &crate::platform::profile::Profile,
        ui: &mut Ui,
        body: Rect,
        y: f32,
        job: &Job,
        queue: &mut dyn QueueSink,
    ) -> bool {
        if matches!(job.state(), JobState::Active | JobState::Waiting) {
            let rect = Rect::from_center_size(pos2(body.right() - 80., y), vec2(128., 44.));
            let stop = if profile.pausable_build {
                "Stop"
            } else {
                "Cancel build"
            };
            if profile.pausable_build && *job.state() == JobState::Active {
                let paused = job.progress.pause != crate::jobs::BuildPause::Running;
                let label = if paused { "Resume" } else { "Pause" };
                let hold = Rect::from_center_size(pos2(rect.left() - 76., y), vec2(112., 44.));
                if button(ui, hold, label, Role::Footer(0)) {
                    queue.pause_job(self.id, !paused);
                }
                ui.painter().rect_stroke(
                    hold,
                    8,
                    Stroke::new(1., tone_line()),
                    egui::StrokeKind::Inside,
                );
                ui.painter().text(
                    hold.center(),
                    Align2::CENTER_CENTER,
                    label,
                    bold(14.),
                    tone_ink(),
                );
            }
            let clicked = button(ui, rect, stop, Role::Footer(0));
            ui.painter().rect_stroke(
                rect,
                8,
                Stroke::new(1., tone_line()),
                egui::StrokeKind::Inside,
            );
            ui.painter().text(
                rect.center(),
                Align2::CENTER_CENTER,
                stop,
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
        let memory = profile.pausable_build && memory_failure(job);
        let web_result = profile.plain_review && *job.state() == JobState::Done;
        let phone = body.width() <= 730.;
        let margin = if phone { 14. } else { 24. };
        let rect = if web_result || memory {
            Rect::from_min_size(
                pos2(body.left() + margin, y - 22.),
                vec2(
                    match (phone, web_result) {
                        (true, true) => 60.,
                        (true, false) => 64.,
                        (false, _) => 100.,
                    },
                    44.,
                ),
            )
        } else {
            Rect::from_center_size(pos2(body.left() + 68., y), vec2(108., 44.))
        };
        let action_font = if memory { bold(13.5) } else { bold(14.) };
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
            typography::footer_back(),
            tone_ink(),
        );
        if profile.pausable_build && matches!(job.state(), JobState::Failed(_)) {
            if let Some(request) = &job.request {
                let (label, width) = if memory {
                    ("Retry with one job", 154.)
                } else {
                    ("Retry", 116.)
                };
                let retry = Rect::from_center_size(
                    pos2(
                        body.right() - if memory { margin } else { 14. } - width / 2.,
                        y,
                    ),
                    vec2(width, 44.),
                );
                crate::platform::test_run_target(label, retry);
                ui.painter().rect_filled(retry, 8, tone_accent());
                let clicked = if memory {
                    let response = ui
                        .interact(
                            retry,
                            ui.make_persistent_id((Role::Footer(0), label)),
                            egui::Sense::click(),
                        )
                        .on_hover_cursor(egui::CursorIcon::PointingHand);
                    if ui.is_enabled() && !self.focused_recovery {
                        self.focused_recovery = true;
                        response.request_focus();
                    }
                    response.register(Role::Footer(0));
                    if ui.memory(|memory| memory.has_focus(response.id)) {
                        ui.painter().rect_stroke(
                            retry.expand(1.),
                            8,
                            Stroke::new(3., tone_accent()),
                            egui::StrokeKind::Outside,
                        );
                    }
                    response.clicked()
                } else {
                    button(ui, retry, label, Role::Footer(0))
                };
                if clicked {
                    let mut request = request.clone();
                    if memory {
                        request.web_jobs = 1;
                    }
                    match Self::submit(queue, &request, self.replacement.as_deref()) {
                        Ok(build) => *self = build,
                        Err(error) => self.recovery_error = Some(error),
                    }
                }
                ui.painter().text(
                    retry.center(),
                    Align2::CENTER_CENTER,
                    label,
                    action_font,
                    tone_paper(),
                );
            }
        }
        if web_result {
            let width = if phone { 98. } else { 100. };
            let fresh = Rect::from_min_size(
                pos2(body.right() - margin - width, y - 22.),
                vec2(width, 44.),
            );
            if button(ui, fresh, "New build", Role::Footer(0)) {
                self.navigate = Some(true);
            }
            if body.width() > 730. {
                let reset = Rect::from_center_size(pos2(rect.right() + 54., y), vec2(96., 44.));
                ui.painter().text(
                    reset.center(),
                    Align2::CENTER_CENTER,
                    "Start over",
                    bold(14.),
                    tone_accent(),
                );
                if button(ui, reset, "Start over", Role::Footer(0)) {
                    self.navigate = Some(true);
                }
            }
            ui.painter().rect_filled(fresh, 8, tone_accent());
            ui.painter().text(
                fresh.center(),
                Align2::CENTER_CENTER,
                "New build",
                bold(14.),
                tone_paper(),
            );
        }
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

pub(super) fn download(
    ui: &mut Ui,
    phone: bool,
    review: &Review,
    components: &crate::Manager,
    tool_error: Option<&(crate::components::Tool, String)>,
    #[cfg(target_os = "linux")] mut loader: Option<&mut Result<crate::AppImageCheck, String>>,
) -> Option<crate::Component> {
    let mut consent = None;
    ui.label(RichText::new("Download build tools").font(bold(if phone { 24. } else { 28. })));
    ui.label("Install the missing tools, then choose Check again.");
    if let Some(error) = &review.error {
        ui.colored_label(tone_error(), error);
    }
    for name in &review.missing {
        ui.separator();
        ui.label(RichText::new(name).font(bold(15.)));
        if let Some(tool) = crate::components::Tool::for_row(name).filter(|tool| {
            *tool != crate::components::Tool::Nasm || tool.supports_host(components.host())
        }) {
            let error = tool_error
                .filter(|(t, _)| *t == tool)
                .map(|(_, e)| e.as_str());
            consent = tool_download_row(ui, components, tool, error).or(consent);
            continue;
        }
        let url = match name.as_str() {
            "NASM" => "https://www.nasm.us/",
            #[cfg(target_os = "linux")]
            "AppImage runtime" => {
                match loader.as_deref_mut() {
                    Some(Ok(check)) if check.offer().is_some() => {
                        let offer = check.offer().unwrap();
                        ui.label(RichText::new(offer.url()).color(tone_mut()));
                        let (_, go) = ui.allocate_space(vec2(104., 44.));
                        if components_view::download_button(ui, go, true) {
                            check.accept().expect("current offer");
                            ui.ctx().request_repaint();
                        }
                    }
                    Some(Err(e)) => {
                        ui.colored_label(tone_error(), e.as_str());
                    }
                    Some(Ok(check)) if check.resources().is_some() => {
                        ui.label("Installed. Choose Check again.");
                    }
                    Some(Ok(check)) if check.download().is_some() => {
                        ui.label("Downloading AppImage runtime…");
                    }
                    _ => {
                        ui.label("Checking AppImage runtime…");
                    }
                }
                continue;
            }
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
    consent
}

fn tool_download_row(
    ui: &mut Ui,
    components: &crate::Manager,
    tool: crate::components::Tool,
    error: Option<&str>,
) -> Option<crate::Component> {
    use crate::downloads::State;
    let label = tool.label();
    let host = components.host();
    if !tool.supports_host(host) {
        ui.colored_label(
            tone_error(),
            format!(
                "No upstream pin for {label} on {host}. Set {} to an absolute path to use your own.",
                tool.variable()
            ),
        );
        return None;
    }
    if let Some(error) = error {
        ui.colored_label(tone_error(), error);
    } else if !components
        .installed()
        .versions(&tool.id(components.host()))
        .is_empty()
    {
        ui.label("Installed. Choose Check again.");
        return None;
    }
    if let Some((_, state)) = components.tool_state(tool) {
        match state {
            State::Queued | State::Active => {
                ui.label(format!("Downloading {label}…"));
                return None;
            }
            State::Failed(why) => {
                ui.colored_label(tone_error(), why);
            }
            _ => (),
        }
    }
    if let Some(offer) = components.tool_offer(tool) {
        let size = offer.size + offer.notice.as_ref().map_or(0, |notice| notice.size);
        ui.label(format!(
            "{label} {} · {}",
            offer.version,
            crate::downloads::bytes(size)
        ));
        ui.label(RichText::new(&offer.url).color(tone_mut()));
        let (_, go) = ui.allocate_space(vec2(104., 44.));
        if components_view::download_button(ui, go, true) {
            ui.ctx().request_repaint();
            return Some(offer.clone());
        }
    } else if components.checking() {
        ui.label(format!("Checking for {label}…"));
    } else {
        ui.label(format!("No {label} release is available for this host. Set {} to an absolute path to use your own.", tool.variable()));
    }
    None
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
fn measured_time_left(job: &Job, now: web_time::Instant) -> Option<(u64, bool)> {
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
        return (left > 0).then_some((left, true));
    }
    (step > 0).then_some((step, false))
}

pub(in crate::ui) fn time_left(job: &Job, now: web_time::Instant) -> Option<String> {
    measured_time_left(job, now).map(|(ms, whole)| {
        if whole {
            remaining(ms)
        } else {
            format!("{} in this step", remaining(ms))
        }
    })
}

fn build_time_left(job: &Job, now: web_time::Instant) -> Option<String> {
    let (ms, whole) = measured_time_left(job, now)?;
    whole.then(|| {
        if ms < 60_000 {
            format!("About {} sec left", (ms.saturating_add(500) / 1000).max(1))
        } else {
            remaining(ms)
        }
    })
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

/// The wait while relift answers a question: the Build screen's "Preparing tools" label over its
/// sweeping bar, nothing new.
pub(super) fn preparing(ui: &mut Ui) {
    ui.add_space(24.);
    ui.label(RichText::new("Preparing tools").font(bold(16.)));
    ui.add_space(4.);
    let (rail, _) = ui.allocate_exact_size(vec2(ui.available_width(), 12.), Sense::hover());
    ui.painter().rect_filled(rail, 5, tone_soft());
    let t = ui.input(|i| i.time) as f32;
    let mut bar = rail;
    bar.set_width(rail.width() * 0.18);
    bar = bar.translate(vec2(
        (rail.width() - bar.width()) * (0.5 + 0.5 * (t * 3.).sin()),
        0.,
    ));
    ui.painter().rect_filled(bar, 5, tone_accent());
    ui.ctx().request_repaint();
}

pub(super) fn show(ui: &mut Ui, phone: bool, job: &Job, review: &Review, build: &mut Build) {
    show_for(
        &crate::platform::profile::CURRENT,
        ui,
        phone,
        job,
        review,
        build,
    );
}

/// The browser's finished build, as web-1 draws it: the file, Run here or Save a copy, and where it lives.
fn web_result(ui: &mut Ui, phone: bool, review: &Review, build: &mut Build) {
    let out = review.rows_output().next().unwrap_or_default().to_owned();
    let library = review.request.kind == crate::platform::BuildKind::Library;
    let heading = if library {
        "Library built"
    } else {
        "Build complete"
    };
    ui.label(RichText::new(heading).font(bold(if phone { 21. } else { 26. })));
    ui.label(RichText::new(&out).color(tone_mut()));
    ui.add_space(14.);
    ui.horizontal_wrapped(|ui| {
        if !library {
            let run = ui
                .add_sized(
                    [150., 44.],
                    egui::Button::new(RichText::new("Run in browser").color(tone_paper()))
                        .fill(tone_accent()),
                )
                .nav();
            crate::platform::test_run_target("Run in browser", run.interact_rect);
            if run.clicked() {
                build.web_action = Some(WebAction::Run);
            }
        }
        let mut save = egui::Button::new("Save a copy…");
        if library {
            save = egui::Button::new(RichText::new("Save a copy…").color(tone_paper()))
                .fill(tone_accent());
        }
        if ui.add_sized([130., 44.], save).nav().clicked() {
            build.web_action = Some(WebAction::Save);
        }
    });
    ui.add_space(8.);
    ui.separator();
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.set_width((ui.available_width() - 96.).max(60.));
            ui.spacing_mut().item_spacing.y = 4.;
            ui.label(RichText::new("Build files").font(bold(15.)));
            ui.label(
                RichText::new(
                    "Stored in this browser. Clearing site data removes local builds and saves.",
                )
                .size(13.)
                .color(tone_mut()),
            );
        });
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            ui.visuals_mut().hyperlink_color = tone_accent();
            if ui.link("Manage…").nav().clicked() {
                build.web_action = Some(WebAction::Manage);
            }
        });
    });
    ui.separator();
}

fn build_requests_appimage(review: &Review) -> bool {
    review.request.commands.iter().any(|args| {
        args.windows(2)
            .any(|arg| arg == ["--package.appimage", "always"])
    })
}

fn game_outputs<'a>(review: &'a Review, job: &Job) -> impl Iterator<Item = String> + 'a {
    let appimage = if *job.state() == JobState::Done {
        job.progress.appimage.is_some()
    } else {
        build_requests_appimage(review)
    };
    review
        .targets
        .split(" · ")
        .filter(|label| !label.is_empty())
        .map(move |label| {
            let suffix = if label.starts_with("Linux ") {
                return format!(
                    "{} {}",
                    label.trim_end_matches(" AppImage"),
                    if appimage { "AppImage" } else { "executable" }
                );
            } else if label.starts_with("Windows ") {
                " .exe"
            } else if label.starts_with("iOS ") {
                " .app"
            } else {
                ""
            };
            format!("{label}{suffix}")
        })
}

fn show_for(
    profile: &crate::platform::profile::Profile,
    ui: &mut Ui,
    phone: bool,
    job: &Job,
    review: &Review,
    build: &mut Build,
) {
    let progress = &job.progress;
    let current = progress
        .stage
        .as_ref()
        .and_then(crate::jobs::Stage::fraction);
    ui.visuals_mut().widgets.noninteractive.bg_stroke.color = tone_soft();
    let done = *job.state() == JobState::Done;
    if profile.plain_review && done {
        web_result(ui, phone, review, build);
        return;
    }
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
                    egui::Button::new(
                        RichText::new("Rebuild").font(typography::library_card_action(phone)),
                    ),
                )
                .nav()
                .clicked()
            {
                build.library_action = Some(LibraryAction::Rebuild);
            }
            if mods
                && ui
                    .add_sized(
                        size,
                        egui::Button::new(
                            RichText::new("Mods").font(typography::library_card_action(phone)),
                        ),
                    )
                    .nav()
                    .clicked()
            {
                build.library_action = Some(LibraryAction::Mods);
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
                        .font(typography::Link::LibraryOutput.font())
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
    let web = profile.pausable_build;
    if web {
        if let JobState::Failed(message) = job.state() {
            let memory = memory_failure(job);
            ui.label(
                RichText::new("Build stopped").font(bold(match (memory, phone) {
                    (true, false) => 28.,
                    (true, true) => 23.,
                    (false, false) => 26.,
                    (false, true) => 21.,
                })),
            );
            if memory {
                ui.label(RichText::new(message).color(tone_mut()));
            } else {
                ui.colored_label(tone_error(), message);
            }
            ui.add_space(if memory { 14. } else { 12. });
            egui::Frame::new()
                .inner_margin(if memory && phone { 12 } else { 16 })
                .corner_radius(9)
                .fill(tone_bg())
                .show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    if memory {
                        ui.label(RichText::new("Completed files are safe.").font(bold(15.)));
                        ui.add(egui::Label::new(RichText::new("Retry with one job and smaller source files. If one step still won’t fit, export your project and build on desktop.").size(14.).color(tone_mut())).wrap());
                    } else {
                        ui.label(RichText::new("Your source and saved files are unchanged.").font(bold(14.)));
                    }
                });
            if memory {
                ui.add_space(10.);
                let export = ui
                    .add_sized(
                        [136., 44.],
                        egui::Button::new(RichText::new("Export project…").font(bold(13.5)))
                            .wrap_mode(egui::TextWrapMode::Extend),
                    )
                    .nav();
                crate::platform::test_run_target("Export project…", export.rect);
                if export.clicked() {
                    build.web_action = Some(WebAction::ExportProject);
                    ui.ctx().request_repaint();
                }
            }
            if let Some(error) = &build.recovery_error {
                ui.colored_label(tone_error(), error);
            }
            return;
        }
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
    let subtitle = if web && !done {
        "Keep this tab open. Your browser may pause background tabs.".into()
    } else if done {
        title.to_owned()
    } else if review.request.library.is_none() {
        game_outputs(review, job).collect::<Vec<_>>().join(" · ")
    } else {
        review.targets.clone()
    };
    ui.label(RichText::new(subtitle).color(tone_mut()));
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
        for target in game_outputs(review, job) {
            ui.horizontal_wrapped(|ui| {
                ui.label(target);
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.colored_label(good, "Ready");
                });
            });
            ui.separator();
        }
        ui.add_space(8.);
    } else if *job.state() == JobState::Active {
        let commands = &review.request.commands;
        let args = commands.get(progress.command);
        ui.label(
            RichText::new("CPU · PROGRAM")
                .font(bold(11.))
                .color(tone_mut()),
        );
        let stage = if web {
            match progress.pause {
                crate::jobs::BuildPause::Running => "Compiling",
                crate::jobs::BuildPause::Requested => "Pausing",
                crate::jobs::BuildPause::Held => "Paused",
            }
        } else if args.is_some_and(|a| a.first().is_some_and(|arg| arg == "import")) {
            "Importing source"
        } else {
            match progress.stage.as_ref().and_then(|s| status(&s.stage)) {
                Some("Reading the program") => "Analyzing source",
                Some("Translating code") => "Lifting code",
                Some("Packaging the program") if build_requests_appimage(review) => {
                    "Creating AppImage"
                }
                Some(label) => label,
                None => "Preparing tools",
            }
        };

        ui.horizontal(|ui| {
            ui.label(RichText::new(stage).font(bold(16.)));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(n) = current.map(percent) {
                    ui.label(RichText::new(format!("{n}%")).font(bold(16.)));
                }
            });
        });
        ui.add_space(4.);
        let (rail, _) = ui.allocate_exact_size(vec2(ui.available_width(), 12.), Sense::hover());
        let rail = if web {
            rail.shrink2(vec2(0., 3.))
        } else {
            rail
        };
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
        if web && progress.resume_saved {
            ui.add_space(6.);
            ui.label(
                RichText::new("Completed files are saved in this browser. If the tab closes, reopen the project to resume.")
                    .size(13.)
                    .color(tone_mut()),
            );
        }
    }
    if let Some(start) = progress.started.filter(|_| !done) {
        let now = progress.finished.unwrap_or_else(web_time::Instant::now);
        let elapsed = now.duration_since(start);
        let seconds = elapsed.as_secs();
        ui.horizontal_wrapped(|ui| {
            ui.label(
                RichText::new(format!("{seconds} sec elapsed"))
                    .size(13.)
                    .color(tone_mut()),
            );
            if let Some(label) = build_time_left(job, now) {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(RichText::new(label).size(13.).color(tone_mut()));
                });
            }
        });
    }
    if matches!(
        job.state(),
        JobState::Active | JobState::Waiting | JobState::Done
    ) && !web
    {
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
    if done || !progress.lines.is_empty() {
        ui.visuals_mut().widgets.inactive.fg_stroke.color = tone_accent();
        ui.spacing_mut().icon_width = 18.;
        ui.collapsing(
            RichText::new("Build log")
                .font(bold(15.))
                .color(tone_accent()),
            |ui| {
                if done {
                    let mut details = progress
                        .appimage
                        .as_ref()
                        .or(progress.executable.as_ref())
                        .and_then(|p| p.file_name())
                        .map(|name| name.to_string_lossy().into_owned())
                        .unwrap_or_else(|| review.rows_output().next().unwrap_or_default().into());
                    if let Some((start, end)) = progress.started.zip(progress.finished) {
                        let seconds = end.saturating_duration_since(start).as_secs();
                        if !details.is_empty() {
                            details.push_str(" · ");
                        }
                        details.push_str(&format!("{seconds} sec elapsed"));
                    }
                    if !details.is_empty() {
                        ui.label(details);
                    }
                    if !review.request.runtime.is_empty() {
                        ui.label(
                            RichText::new("RUNTIME USED")
                                .font(bold(11.))
                                .color(tone_mut()),
                        );
                        ui.label(&review.request.runtime);
                    }
                }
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
    fn managed_rows_offer_each_missing_tool_separately() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let mut review =
            Review::library(crate::addons::Project::open(dir.path()).unwrap()).unwrap();
        review.missing = vec!["C compiler".into(), "Ninja".into(), "AppImage tool".into()];
        let manager = crate::manager::tests::native_tool_fixture(dir.path());
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let frame = |events| {
            let mut picked = None;
            let out = crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| {
                    picked = download(
                        ui,
                        false,
                        &review,
                        &manager,
                        None,
                        #[cfg(target_os = "linux")]
                        None,
                    );
                },
            );
            let buttons = out
                .shapes
                .iter()
                .filter_map(|s| match &s.shape {
                    egui::Shape::Text(t) if t.galley.text() == "Download" => {
                        Some(t.visual_bounding_rect().center())
                    }
                    _ => None,
                })
                .collect::<Vec<_>>();
            (buttons, picked)
        };
        let (buttons, picked) = frame(vec![]);
        assert!(picked.is_none());
        assert_eq!(buttons.len(), 3);
        for (pos, expected) in buttons.into_iter().zip(["zig", "ninja", "appimagetool"]) {
            let button = |pressed| egui::Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed,
                modifiers: egui::Modifiers::NONE,
            };
            frame(vec![egui::Event::PointerMoved(pos), button(true)]);
            let (_, picked) = frame(vec![button(false)]);
            assert_eq!(picked.unwrap().guest.as_deref(), Some(expected));
        }
        assert!(manager.views().is_empty());
    }

    #[test]
    fn unpinned_build_tools_offer_no_download() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='adder'\nguest='linux'\nroot='libadder.so'\nabi='abi.toml'\n",
        )
        .unwrap();
        let mut review =
            Review::library(crate::addons::Project::open(dir.path()).unwrap()).unwrap();
        review.missing = vec!["AppImage tool".into(), "Ninja".into()];
        let mut manager = crate::Manager::default();
        manager.set_host("android-arm64");
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            assert!(download(
                ui,
                false,
                &review,
                &manager,
                None,
                #[cfg(target_os = "linux")]
                None,
            )
            .is_none());
        });
        let text: Vec<_> = out
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect();
        assert!(text.contains(&"No upstream pin for appimagetool on android-arm64. Set RELIFT_APPIMAGETOOL to an absolute path to use your own."), "{text:?}");
        assert!(text.contains(&"No upstream pin for Ninja on android-arm64. Set RELIFT_NINJA to an absolute path to use your own."), "{text:?}");
        assert!(!text.contains(&"Download"));
        assert!(!text.contains(&"Open download page"));
        assert!(manager.views().is_empty());
    }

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
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            let picked = download(
                ui,
                false,
                &review,
                &crate::Manager::default(),
                None,
                #[cfg(target_os = "linux")]
                None,
            );
            assert!(picked.is_none());
        });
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
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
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
    fn native_result_shows_formats_and_actions_without_build_diagnostics() {
        for (appimage, format) in [(false, "executable"), (true, "AppImage")] {
            let (mut q, id, mut review) = done_web_job();
            review.targets = "Linux x86-64 · Windows x86-64".into();
            review.request.runtime = "Runtime diagnostic".into();
            let progress = &mut q.job_mut(id).unwrap().progress;
            progress.lines.push_back("Build complete".into());
            if appimage {
                progress.appimage = Some("build/host/pad.AppImage".into());
            }
            for width in [1280., 390.] {
                let ctx = egui::Context::default();
                install_fonts(&ctx);
                let mut build = Build::new(id);
                build.launch = Some(("pad".into(), None));
                let frame = crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(width, 645.))),
                        ..Default::default()
                    },
                    |ui| {
                        show_for(
                            &crate::platform::profile::Profile::DESKTOP,
                            ui,
                            width == 390.,
                            q.job(id).unwrap(),
                            &review,
                            &mut build,
                        )
                    },
                );
                let labels: Vec<_> = frame
                    .shapes
                    .iter()
                    .filter_map(|s| match &s.shape {
                        egui::Shape::Text(t) => Some((t.galley.text(), t.visual_bounding_rect())),
                        _ => None,
                    })
                    .collect();
                for label in [
                    &format!("Linux x86-64 {format}"),
                    "Windows x86-64 .exe",
                    "Library",
                    "New project",
                    "Build log",
                ] {
                    let (_, rect) = labels
                        .iter()
                        .find(|(t, _)| *t == label)
                        .unwrap_or_else(|| panic!("missing {label}: {labels:?}"));
                    assert!(
                        rect.bottom() < 400. && rect.right() < width,
                        "{label}: {rect:?}"
                    );
                }
                assert_eq!(labels.iter().filter(|(t, _)| *t == "Ready").count(), 2);
                assert!(!labels.iter().any(|(t, _)| t.contains("elapsed")
                    || t.contains("Diagnostic")
                    || *t == "RUNTIME USED"));
            }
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
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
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
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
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
    fn untimed_native_progress_does_not_substitute_a_command_count_for_percentage() {
        let text =
            native_progress_text(r#"{"row":"rom","stage":"lift","done":20,"total":null}"#, 0);
        assert!(text.contains("Lifting code"), "{text}");
        assert!(
            !text.contains("Step 1 of 1") && !text.contains('%') && !text.contains("sec left"),
            "{text}"
        );
    }

    #[test]
    fn native_progress_paints_a_percentage_and_eta_from_measured_weighted_work() {
        let text = native_progress_text(
            r#"{"row":"rom","stage":"compile","done":50,"total":100,"weights":{"current":100,"later":0}}"#,
            4,
        );
        assert!(
            text.contains("Compiling files")
                && text.contains("50%")
                && text.contains("About 4 sec left"),
            "{text}"
        );
    }

    #[test]
    fn native_progress_does_not_present_a_partial_eta_as_a_build_eta() {
        let text = native_progress_text(
            r#"{"row":"rom","stage":"compile","done":50,"total":100}"#,
            4,
        );
        assert!(text.contains("50%"), "{text}");
        assert!(
            !text.contains("sec left") && !text.contains("in this step"),
            "{text}"
        );
    }

    fn native_progress_text(event: &str, seconds: u64) -> String {
        let (_, _, mut review) = done_web_job();
        review.request.commands = vec![vec!["build".into()]];
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue("pad", "", &[], &[]);
        q.start_next();
        let p = &mut q.job_mut(id).unwrap().progress;
        assert!(p.event(event));
        let start = web_time::Instant::now() - std::time::Duration::from_secs(seconds);
        p.started = Some(start);
        p.stage_started = Some(start);
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        texts(crate::test_frame(&ctx, Default::default(), |ui| {
            show_for(
                &crate::platform::profile::Profile::DESKTOP,
                ui,
                false,
                q.job(id).unwrap(),
                &review,
                &mut Build::new(id),
            )
        }))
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

    #[test]
    fn windows_library_result_mods_does_not_open_rebuild_review() {
        let dir = tempfile::tempdir().unwrap();
        crate::fixture_file(
            dir.path().join("relift.toml"),
            b"[library]\nnamespace='scaler'\nguest='windows'\nroot='scaler.dll'\nabi='api.toml'\n",
        )
        .unwrap();
        let review = Review::library(crate::addons::Project::open(dir.path()).unwrap()).unwrap();
        let mut queue = crate::jobs::BuildQueue::new();
        let id = queue.enqueue("scaler", "", &[], &[]);
        queue.start_next();
        queue.complete(id).unwrap();
        let mut build = Build::new(id);
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let mut draw = |events| {
            let input = egui::RawInput {
                events,
                ..Default::default()
            };
            crate::test_frame(&ctx, input, |ui| {
                show(ui, false, queue.job(id).unwrap(), &review, &mut build)
            })
        };
        let mods = draw(vec![])
            .shapes
            .into_iter()
            .find_map(|s| match s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Mods" => {
                    Some(t.pos + t.galley.size() / 2.)
                }
                _ => None,
            })
            .expect("Mods button");
        for pressed in [true, false] {
            draw(vec![
                egui::Event::PointerMoved(mods),
                egui::Event::PointerButton {
                    pos: mods,
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: egui::Modifiers::NONE,
                },
            ]);
        }
        assert_eq!(build.library_action, Some(LibraryAction::Mods));
    }

    fn done_web_job() -> (crate::jobs::BuildQueue, JobId, Review) {
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(&files, std::path::Path::new("library/pad/relift.toml"), b"")
            .unwrap();
        let mut settings = crate::ui::settings_view::SettingsView::new_in(
            &files,
            vec![],
            Some(std::path::Path::new("library/pad")),
        )
        .unwrap();
        settings.set_web_target_for_test();
        let info = crate::SourceInspection::named_for_test("gb", "RELIFTCB");
        let review = Review::web(
            std::path::Path::new("input/pad.gb"),
            &info,
            None,
            &settings,
            &resources_view::Resources::for_test(1),
        );
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue(&review.request.title, "", &[], &[]);
        q.start_next();
        q.complete(id).unwrap();
        (q, id, review)
    }

    #[test]
    fn web_library_result_does_not_offer_run() {
        let (q, id, mut review) = done_web_job();
        review.request.kind = crate::platform::BuildKind::Library;
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
            show_for(
                &crate::platform::profile::Profile::WEB,
                ui,
                false,
                q.job(id).unwrap(),
                &review,
                &mut Build::new(id),
            );
        }));
        assert!(!text.contains("Run in browser"), "{text}");
        for shown in ["Library built", "Save a copy…", "Build files", "Manage…"] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
    }

    #[test]
    fn desktop_result_empty_log_keeps_build_details_open_after_a_click() {
        let (mut q, id, mut review) = done_web_job();
        review.targets = "Linux x86-64".into();
        review.request.runtime = "Test runtime".into();
        let job = q.job_mut(id).unwrap();
        job.progress.lines.clear();
        let start = web_time::Instant::now();
        job.progress.started = Some(start);
        job.progress.finished = Some(start + std::time::Duration::from_secs(37));
        let mut build = Build::new(id);
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        apply_theme(&ctx);
        ctx.global_style_mut(|style| style.animation_time = 0.);
        let mut frame = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| {
                    show_for(
                        &crate::platform::profile::Profile::DESKTOP,
                        ui,
                        false,
                        job,
                        &review,
                        &mut build,
                    );
                },
            )
        };
        let closed = frame(vec![]);
        let pos = closed
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == "Build log" => {
                    Some(t.visual_bounding_rect().center())
                }
                _ => None,
            })
            .expect("a completed build must have a log even without output lines");
        let details = ["pad.wasm · 37 sec elapsed", "RUNTIME USED", "Test runtime"];
        let text = texts(closed);
        for label in details {
            assert!(!text.contains(label), "closed log leaked {label}: {text}");
        }
        for pressed in [true, false] {
            frame(vec![
                egui::Event::PointerMoved(pos),
                egui::Event::PointerButton {
                    pos,
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                },
            ]);
        }
        for _ in 0..2 {
            let text = texts(frame(vec![]));
            for label in details {
                assert!(text.contains(label), "open log missing {label}: {text}");
            }
        }
    }

    #[test]
    fn the_web_result_is_web_1s_with_run_save_and_build_files() {
        let (q, id, review) = done_web_job();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let text = crate::test_frame(&ctx, Default::default(), |ui| {
            show_for(
                &crate::platform::profile::Profile::WEB,
                ui,
                false,
                q.job(id).unwrap(),
                &review,
                &mut Build::new(id),
            )
        })
        .shapes
        .into_iter()
        .filter_map(|s| match s.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect::<Vec<_>>()
        .join("\n");
        for shown in [
            "Build complete",
            "pad.wasm",
            "Run in browser",
            "Save a copy…",
            "Build files",
            "Stored in this browser. Clearing site data removes local builds and saves.",
            "Manage…",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
        for hidden in [
            "RELIFTCB",
            "Program built",
            "RUNTIME USED",
            "built into relift",
        ] {
            assert!(!text.contains(hidden), "unexpected {hidden}: {text}");
        }
    }

    #[test]
    fn only_a_web_build_with_saved_units_offers_resume_after_close() {
        use crate::platform::profile::Profile;
        for (profile, saved, visible) in [
            (Profile::WEB, true, true),
            (Profile::WEB, false, false),
            (Profile::DESKTOP, true, false),
        ] {
            let (mut q, id, review) = active_web_job(crate::jobs::BuildPause::Running);
            q.job_mut(id).unwrap().progress.resume_saved = saved;
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
                show_for(
                    &profile,
                    ui,
                    false,
                    q.job(id).unwrap(),
                    &review,
                    &mut Build::new(id),
                )
            }));
            assert_eq!(
                text.contains("Completed files are saved in this browser. If the tab closes, reopen the project to resume."),
                visible,
                "{text}"
            );
        }
    }

    #[test]
    fn a_web_review_names_the_build_by_the_file_not_the_cartridge_header() {
        let (_, _, review) = done_web_job();
        assert_eq!(review.request.title, "pad");
        assert!(
            review.request.runtime.contains("wasm32"),
            "{}",
            review.request.runtime
        );
    }

    fn active_web_job(pause: crate::jobs::BuildPause) -> (crate::jobs::BuildQueue, JobId, Review) {
        let (_, _, review) = done_web_job();
        let mut q = crate::jobs::BuildQueue::new();
        let id = q.enqueue(&review.request.title, "", &[], &[]);
        q.start_next();
        let progress = &mut q.job_mut(id).unwrap().progress;
        progress.pause = pause;
        progress.started = Some(web_time::Instant::now());
        (q, id, review)
    }

    fn texts(out: egui::FullOutput) -> String {
        out.shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    #[test]
    fn web_build_paints_shared_machine_progress_only_when_measured() {
        use crate::jobs::BuildPause;
        for (pause, word) in [
            (BuildPause::Running, "Compiling"),
            (BuildPause::Requested, "Pausing"),
            (BuildPause::Held, "Paused"),
        ] {
            let (mut q, id, review) = active_web_job(pause);
            let p = &mut q.job_mut(id).unwrap().progress;
            let now = web_time::Instant::now();
            p.started = Some(now - std::time::Duration::from_secs(4));
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            for (event, expected) in [
                (
                    r#"{"row":"rom","stage":"lift","done":0,"total":null}"#,
                    None,
                ),
                (
                    r#"{"row":"rom","stage":"compile","done":3,"total":12}"#,
                    Some("25%"),
                ),
            ] {
                let p = &mut q.job_mut(id).unwrap().progress;
                assert!(p.event(event));
                p.stage_started = Some(now - std::time::Duration::from_secs(4));
                let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
                    show_for(
                        &crate::platform::profile::Profile::WEB,
                        ui,
                        false,
                        q.job(id).unwrap(),
                        &review,
                        &mut Build::new(id),
                    );
                }));
                for shown in [
                    "Building pad",
                    "Keep this tab open. Your browser may pause background tabs.",
                    "CPU · PROGRAM",
                    word,
                ] {
                    assert!(
                        text.lines().any(|line| line == shown),
                        "missing {shown}: {text}"
                    );
                }
                assert_eq!(
                    text.lines().find(|line| line.ends_with('%')),
                    expected,
                    "{text}"
                );
                assert!(
                    !text.contains("Step ")
                        && !text.contains(" left")
                        && !text.contains("New project"),
                    "{text}"
                );
            }
        }
    }

    #[test]
    fn the_web_footer_offers_pause_or_resume_and_stop() {
        use crate::jobs::BuildPause;
        for (pause, label) in [
            (BuildPause::Running, "Pause"),
            (BuildPause::Requested, "Resume"),
            (BuildPause::Held, "Resume"),
        ] {
            let (q, id, _) = active_web_job(pause);
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            let mut build = Build::new(id);
            let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
                build.footer_for(
                    &crate::platform::profile::Profile::WEB,
                    ui,
                    ui.max_rect(),
                    50.,
                    q.job(id).unwrap(),
                    &mut crate::queue::Recorder::default(),
                );
            }));
            assert!(text.contains(label) && text.contains("Stop"), "{text}");
            assert!(!text.contains("Cancel build"), "{text}");
        }
    }

    #[test]
    fn browser_replacement_retry_keeps_the_same_target() {
        #[derive(Default)]
        struct Sink(Vec<(String, u32)>);
        impl QueueSink for Sink {
            fn send(&mut self, _: QueueEvent) {}
            fn submit_replacement(
                &mut self,
                id: &str,
                r: &crate::BuildRequest,
            ) -> Result<JobId, String> {
                self.0.push((id.to_owned(), r.web_jobs));
                Ok(JobId(1))
            }
        }
        let (mut q, id, review) = active_web_job(crate::jobs::BuildPause::Running);
        let mut sink = Sink::default();
        let mut build = Build::submit(&mut sink, &review.request, Some("chosen")).unwrap();
        q.job_mut(id).unwrap().request = Some(review.request);
        q.fail(id, "out of memory").unwrap();
        q.job_mut(id).unwrap().progress.out_of_memory = true;
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(900., 600.));
        let pos = pos2(800., 500.);
        let press = |pressed| egui::Event::PointerButton {
            pos,
            pressed,
            button: egui::PointerButton::Primary,
            modifiers: Default::default(),
        };
        for events in [
            vec![egui::Event::PointerMoved(pos)],
            vec![press(true), press(false)],
        ] {
            let _ = crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    screen_rect: Some(body),
                    ..Default::default()
                },
                |ui| {
                    build.footer_for(
                        &crate::platform::profile::Profile::WEB,
                        ui,
                        body,
                        500.,
                        q.job(id).unwrap(),
                        &mut sink,
                    );
                },
            );
        }
        assert_eq!(sink.0, [("chosen".into(), 0), ("chosen".into(), 1)]);
    }

    #[test]
    fn only_web_memory_failures_show_the_mockup_recovery_actions() {
        for (message, memory) in [
            ("The browser ran out of memory while compiling.", true),
            ("The build stopped making progress.", false),
        ] {
            let (mut q, id, review) = active_web_job(crate::jobs::BuildPause::Running);
            q.job_mut(id).unwrap().request = Some(review.request.clone());
            q.fail(id, message).unwrap();
            q.job_mut(id).unwrap().progress.out_of_memory = memory;
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            let mut build = Build::new(id);
            let profile = &crate::platform::profile::Profile::WEB;
            let job = q.job(id).unwrap();
            let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
                show_for(profile, ui, false, job, &review, &mut build);
                build.footer_for(
                    profile,
                    ui,
                    ui.max_rect(),
                    450.,
                    job,
                    &mut crate::queue::Recorder::default(),
                );
            }));
            assert!(text.lines().any(|s| s == "Back"), "{text}");
            assert_eq!(text.contains("Completed files are safe."), memory, "{text}");
            assert_eq!(text.contains("Export project…"), memory, "{text}");
            assert_eq!(
                text.lines().any(|s| s == "Retry with one job"),
                memory,
                "{text}"
            );
            assert_eq!(text.lines().any(|s| s == "Retry"), !memory, "{text}");
        }
    }

    #[test]
    fn memory_recovery_wraps_reassurance_and_outlines_the_focused_retry() {
        let (mut q, id, review) = active_web_job(crate::jobs::BuildPause::Running);
        q.job_mut(id).unwrap().request = Some(review.request.clone());
        q.fail(id, "The browser ran out of memory while compiling.")
            .unwrap();
        q.job_mut(id).unwrap().progress.out_of_memory = true;
        let profile = &crate::platform::profile::Profile::WEB;
        let job = q.job(id).unwrap();
        for (width, column, lines) in [(1006., 676., 2), (374., 346., 3)] {
            let ctx = egui::Context::default();
            install_fonts(&ctx);
            let mut build = Build::new(id);
            let body = Rect::from_min_size(pos2(0., 0.), vec2(width, 530.));
            let content = Rect::from_center_size(pos2(width / 2., 230.), vec2(column, 240.));
            let frame = crate::test_frame(
                &ctx,
                egui::RawInput {
                    screen_rect: Some(body),
                    ..Default::default()
                },
                |ui| {
                    ui.scope_builder(egui::UiBuilder::new().max_rect(content), |ui| {
                        show_for(profile, ui, width < 520., job, &review, &mut build);
                    });
                    build.footer_for(
                        profile,
                        ui,
                        body,
                        490.,
                        job,
                        &mut crate::queue::Recorder::default(),
                    );
                },
            );
            let text_rows = |prefix: &str| {
                frame.shapes.iter().find_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) if text.galley.text().starts_with(prefix) => {
                        Some(text.galley.rows.len())
                    }
                    _ => None,
                })
            };
            assert_eq!(text_rows("Retry with one job and"), Some(lines));
            assert_eq!(text_rows("Export project"), Some(1));
            assert!(frame.shapes.iter().any(|s| matches!(&s.shape,
                egui::Shape::Rect(r) if r.stroke.width == 3. && r.stroke.color == tone_accent()
                    && r.rect.center().y == 490. && r.rect.width() == 156.)));
        }
    }

    #[test]
    fn waiting_for_relift_reuses_the_build_screens_preparing_tools_label() {
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let text = texts(crate::test_frame(&ctx, Default::default(), preparing));
        assert!(text.contains("Preparing tools"), "{text}");
    }

    #[test]
    fn the_web_result_footer_offers_new_build_beside_back() {
        let (q, id, _) = done_web_job();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let mut build = Build::new(id);
        let text = texts(crate::test_frame(&ctx, Default::default(), |ui| {
            build.footer_for(
                &crate::platform::profile::Profile::WEB,
                ui,
                ui.max_rect(),
                50.,
                q.job(id).unwrap(),
                &mut crate::queue::Recorder::default(),
            );
        }));
        assert!(
            text.contains("Back") && text.contains("New build"),
            "{text}"
        );
    }

    fn result_footer_text(width: f32) -> String {
        let (q, id, _) = done_web_job();
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let mut build = Build::new(id);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(width, 800.));
        texts(crate::test_frame(&ctx, Default::default(), |ui| {
            build.footer_for(
                &crate::platform::profile::Profile::WEB,
                ui,
                body,
                50.,
                q.job(id).unwrap(),
                &mut crate::queue::Recorder::default(),
            );
        }))
    }

    #[test]
    fn a_wide_web_result_footer_offers_start_over_and_a_phone_hides_it() {
        assert!(result_footer_text(1000.).contains("Start over"));
        assert!(!result_footer_text(390.).contains("Start over"));
    }
}
