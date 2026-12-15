//! Build status comes only from the queue and relift's plain progress lines.
use super::*;
use crate::{Job, JobId, JobState};
use resources_view::estimate;
use review::Review;

pub(super) struct Build {
    id: JobId,
    registered: bool,
    launch: Option<(String, Option<String>)>,
}

impl Build {
    pub(super) fn new(id: JobId) -> Self {
        Self {
            id,
            registered: false,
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
        &self,
        ui: &mut Ui,
        body: Rect,
        y: f32,
        job: &Job,
        queue: &mut dyn QueueSink,
    ) -> bool {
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

fn percent(line: &str) -> Option<u8> {
    line.split_whitespace().find_map(|part| {
        part.strip_prefix('(')?
            .strip_suffix("%)")?
            .parse::<u8>()
            .ok()
            .filter(|n| *n <= 100)
    })
}

fn status(line: &str) -> Option<&'static str> {
    line.split_whitespace()
        .take(2)
        .find_map(|stage| match stage {
            "analyze" | "discover" => Some("Reading the program"),
            "lift" => Some("Translating code"),
            "emit" => Some("Writing source files"),
            "compile" => Some("Compiling files"),
            _ => None,
        })
}

pub(super) fn show(ui: &mut Ui, phone: bool, job: &Job, review: &Review, build: &Build) {
    let progress = &job.progress;
    let done = *job.state() == JobState::Done;
    let heading = match job.state() {
        JobState::Waiting => "Waiting in queue".into(),
        JobState::Failed(_) => "Build failed".into(),
        JobState::Cancelled => "Build cancelled".into(),
        JobState::Cancelling => "Stopping build".into(),
        JobState::Done => "Build complete".into(),
        JobState::Active => format!("Building {}", job.game()),
    };
    ui.label(RichText::new(heading).font(bold(if phone { 24. } else { 28. })));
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
                ui.label(RichText::new("Program built").font(bold(15.)).color(good));
            });
        ui.add_space(8.);
        ui.label(RichText::new("OUTPUTS").font(bold(11.)).color(MUT));
        ui.horizontal_wrapped(|ui| {
            ui.label(&review.targets);
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.colored_label(good, "Ready");
            });
        });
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
                .lines
                .back()
                .and_then(|s| status(s))
                .unwrap_or("Building program")
        };
        let current = progress.lines.back().and_then(|s| percent(s));
        ui.horizontal(|ui| {
            ui.label(RichText::new(stage).font(bold(16.)));
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if let Some(n) = current {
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
            bar.set_width(rail.width() * f32::from(n) / 100.);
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
        let seconds = progress
            .finished
            .unwrap_or_else(std::time::Instant::now)
            .duration_since(start)
            .as_secs();
        ui.horizontal_wrapped(|ui| {
            ui.label(
                RichText::new(format!("{}:{:02} elapsed", seconds / 60, seconds % 60))
                    .size(13.)
                    .color(MUT),
            );
            if let Some(ms) = review.eta.filter(|_| *job.state() == JobState::Active) {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    ui.label(
                        RichText::new(format!("Estimate: {}", estimate(ms)))
                            .size(13.)
                            .color(MUT),
                    );
                });
            }
        });
    }
    if !progress.lines.is_empty() {
        ui.separator();
        ui.collapsing(RichText::new("Build log").color(ACCENT), |ui| {
            for line in &progress.lines {
                ui.monospace(line);
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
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
    fn only_reported_stage_percentages_drive_the_bar() {
        assert_eq!(percent("compile  1,200/2,400 files (50%)  10 s"), Some(50));
        assert_eq!(
            percent("built 10 functions, 0 instructions not lifted"),
            None
        );
        assert_eq!(percent("(101%)"), None);
    }
}
