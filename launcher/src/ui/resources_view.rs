//! Resource choices for a build. All probing happens on entry, never during painting.

use super::{bold, settings_view::SettingsView, tone_accent, tone_ink, tone_mut, tone_soft};
use crate::ui::{Navigate, Register, Role};
use egui::{pos2, vec2, Align2, Color32, FontId, Key, RichText, Stroke, Ui};
use std::collections::BTreeMap;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};

const GIB: u64 = 1 << 30;
const MIB: u64 = 1 << 20;

fn memory_amount(bytes: u64) -> String {
    if bytes < GIB {
        format!("{} MiB", bytes.div_ceil(MIB))
    } else {
        format!("{} GiB", bytes / GIB)
    }
}

#[derive(serde::Deserialize)]
struct Probe {
    appimage_supported: Option<bool>,
    available_bytes: Option<u64>,
    cpus: u32,
    jobs: u32,
    job_bytes: u64,
    cache_namespace: Option<PathBuf>,
    logs: Vec<PathBuf>,
    tools: BTreeMap<String, bool>,
    work: Option<(String, u64)>,
}

impl Probe {
    fn appimage(&self, settings: &SettingsView) -> bool {
        // Only an explicit denial can waive the older CLI's offline checks.
        settings.appimage() && self.appimage_supported != Some(false)
    }
}

struct Work {
    parallel: u64,
    longest: u64,
    serial: u64,
}

impl Work {
    /// Ninja appends an entry when an output is rebuilt. Retain one cost
    /// per output, not one per invocation, for a full rebuild estimate.
    fn history(log: impl BufRead) -> Option<Self> {
        let mut lines = log.lines();
        if !lines.next()?.ok()?.starts_with("# ninja log v") {
            return None;
        }
        let mut latest = BTreeMap::new();
        for line in lines {
            let line = line.ok()?;
            let mut cols = line.split('\t');
            let start = cols.next()?.parse::<u64>().ok()?;
            let end = cols.next()?.parse::<u64>().ok()?;
            let file = cols.nth(1)?;
            latest.insert(file.to_owned(), end.checked_sub(start)?);
        }
        let mut work = Self {
            parallel: 0,
            longest: 0,
            serial: 0,
        };
        for (name, ms) in latest {
            if name.ends_with(".o") || name.ends_with(".obj") {
                work.parallel = work.parallel.checked_add(ms)?;
                work.longest = work.longest.max(ms);
            } else {
                work.serial = work.serial.checked_add(ms)?;
            }
        }
        (work.parallel > 0 && work.serial > 0).then_some(work)
    }

    /// Reference CPU work, in ms. The 256-bank measurements on eight jobs
    /// are documented in relift/src/gb.rs. Use this as a rough cartridge
    /// baseline until this project has compiler timings. For ExeFS, a full
    /// Switch 2 build measured 70,697,179 object-ms for 38,330,923 bytes
    /// of modules (585 64 KiB units) and 18,170 ms to link. On de77a72bc
    /// with the launcher CLI changes, a 256-bank Game Boy Color source took
    /// 42.4 s to analyze before compilation (Linux x86-64, dev CLI).
    fn reference(kind: &str, bytes: u64, dev: bool) -> Option<Self> {
        if bytes == 0 {
            return None;
        }
        let (units, parallel, serial) = if kind == "exefs" {
            let units = bytes.div_ceil(65536);
            (units, units.saturating_mul(70_697_179) / 585, 18_170)
        } else {
            let units = bytes.div_ceil(16384);
            (
                units,
                units.saturating_mul(if dev { 1700 * 8 } else { 6800 * 8 }) / 256,
                if kind == "gb" {
                    units.saturating_mul(42_400) / 256
                } else {
                    0
                },
            )
        };
        Some(Self {
            parallel,
            longest: parallel.div_ceil(units),
            serial,
        })
    }

    fn estimate(&self, jobs: u32) -> u64 {
        self.parallel
            .div_ceil(u64::from(jobs))
            .max(self.longest)
            .saturating_add(self.serial)
    }
}

pub(super) struct Resources {
    /// What the platform can say about memory; drives the copy and the budget range.
    profile: crate::platform::profile::Profile,
    probe: Probe,
    budget_bytes: u64,
    limit: u32,
    history: bool,
    work: Option<Vec<Work>>,
    focus: bool,
}

impl Resources {
    pub(super) fn open(cli: &Path, source: &Path, settings: &SettingsView) -> Result<Self, String> {
        let cli = if cli.is_relative() && cli.components().count() > 1 {
            std::path::absolute(cli).map_err(|e| e.to_string())?
        } else {
            cli.to_owned()
        };
        let call = Self::request(source, settings)?;
        let mut command = relift_proc::command(cli);
        if let Some(dir) = &call.cwd {
            command.current_dir(dir);
        }
        let out = command
            .args(&call.args)
            .output()
            .map_err(|e| e.to_string())?;
        Self::from_output(
            &crate::platform::CliOutput {
                code: out.status.code(),
                stdout: out.stdout,
                stderr: out.stderr,
                spawn_error: None,
            },
            settings,
        )
    }

    /// The CLI question that measures what a build of `settings` needs.
    pub(super) fn request(
        source: &Path,
        settings: &SettingsView,
    ) -> Result<crate::platform::CliCall, String> {
        let project = settings
            .project
            .as_deref()
            .ok_or("Choose a project folder.")?;
        let targets = settings.target_ids().collect::<Vec<_>>().join(",");
        let source = std::path::absolute(source).unwrap_or_else(|_| source.to_path_buf());
        let host = settings.target_ids().any(|id| id == "host");
        let mut args = vec![
            "settings".into(),
            "--resources".into(),
            targets,
            "--source".into(),
            source.to_string_lossy().into_owned(),
        ];
        if cfg!(target_os = "linux") && host {
            args.extend([
                "--package.appimage".into(),
                if settings.appimage() {
                    "always"
                } else {
                    "never"
                }
                .into(),
            ]);
        }
        Ok(crate::platform::CliCall {
            args,
            cwd: Some(project.to_path_buf()),
        })
    }

    /// The step, from the answer to [`Self::request`].
    pub(super) fn from_output(
        out: &crate::platform::CliOutput,
        settings: &SettingsView,
    ) -> Result<Self, String> {
        if let Some(e) = &out.spawn_error {
            return Err(e.clone());
        }
        if out.code != Some(0) {
            return Err(String::from_utf8_lossy(&out.stderr).trim().to_owned());
        }
        let mut probe: Probe = serde_json::from_slice(&out.stdout).map_err(|e| e.to_string())?;
        if !probe.appimage(settings) {
            probe.tools.remove("AppImage tool");
            probe.tools.remove("AppImage runtime");
        } else if cfg!(target_os = "linux") && settings.target_ids().any(|id| id == "host") {
            // An older CLI cannot prove offline readiness or enforce cache-only packaging.
            probe
                .tools
                .entry("AppImage runtime".into())
                .or_insert(false);
        }
        if settings.game_boy {
            if let Some((kind, _)) = &mut probe.work {
                *kind = "gb".into();
            }
        }
        let mut resources = Self::new(probe, settings.development());
        resources.apply_defaults(settings);
        Ok(resources)
    }

    /// The saved native budget and CPU limit; a page that cannot measure memory keeps its own start.
    fn apply_defaults(&mut self, settings: &SettingsView) {
        if self.profile.memory.is_some() {
            self.budget_bytes = self.recommended_bytes();
            return;
        }
        if let Some(saved) = settings.saved_resources {
            self.restore_choices(saved);
        } else if let Some((ram, cpu)) = settings.resource_defaults {
            self.restore_choices(crate::rebuild::ResourceChoices {
                budget_bytes: ram.saturating_mul(GIB),
                cpu_limit: cpu,
            });
        }
    }

    fn restore_choices(&mut self, choices: crate::rebuild::ResourceChoices) {
        self.budget_bytes = choices.budget_bytes.min(self.maximum_bytes());
        self.limit = choices.cpu_limit.min(self.probe.cpus);
    }

    pub(super) fn choices(&self) -> crate::rebuild::ResourceChoices {
        crate::rebuild::ResourceChoices {
            budget_bytes: self.budget_bytes,
            cpu_limit: self.limit,
        }
    }

    pub(super) fn refresh(
        &mut self,
        cli: &Path,
        path: &Path,
        settings: &SettingsView,
    ) -> Result<(), String> {
        let mut updated = Self::open(cli, path, settings)?;
        updated.restore_choices(self.choices());
        *self = updated;
        Ok(())
    }
    fn new(probe: Probe, dev: bool) -> Self {
        let mut history = true;
        let work = probe
            .logs
            .iter()
            .map(|path| {
                let measured = path
                    .metadata()
                    .ok()
                    .filter(|m| m.is_file() && m.len() < 32 << 20)
                    .and_then(|_| std::fs::File::open(path).ok())
                    .and_then(|f| Work::history(BufReader::new(f)));
                measured.or_else(|| {
                    history = false;
                    let (kind, bytes) = probe.work.as_ref()?;
                    Work::reference(kind, *bytes, dev)
                })
            })
            .collect();
        let mut view = Self {
            profile: crate::platform::profile::CURRENT,
            limit: probe.jobs,
            probe,
            budget_bytes: 0,
            focus: true,
            history,
            work,
        };
        view.budget_bytes = view.recommended_bytes();
        view
    }

    #[cfg(test)]
    pub(super) fn for_test(budget: u64) -> Self {
        let mut view = Self::new(
            Probe {
                appimage_supported: None,
                available_bytes: None,
                cpus: 4,
                jobs: 0,
                job_bytes: GIB,
                cache_namespace: None,
                work: None,
                logs: vec![],
                tools: Default::default(),
            },
            false,
        );
        view.budget_bytes = budget.saturating_mul(GIB);
        view
    }

    fn ceiling(&self) -> u32 {
        if self.limit == 0 {
            self.probe.cpus
        } else {
            self.limit
        }
        .max(1)
    }

    fn maximum_bytes(&self) -> u64 {
        if let Some(memory) = self.profile.memory {
            return memory.max_gib.saturating_mul(GIB);
        }
        self.probe.available_bytes.unwrap_or_else(|| {
            u64::from(self.probe.cpus.max(self.probe.jobs))
                .saturating_mul(self.probe.job_bytes)
                .div_ceil(GIB)
                .saturating_mul(GIB)
        })
    }

    fn recommended_bytes(&self) -> u64 {
        if self.profile.memory.is_some() {
            return GIB;
        }
        let all = (u64::from(self.ceiling()).saturating_mul(self.probe.job_bytes)).div_ceil(GIB);
        let safe = self
            .probe
            .available_bytes
            .map_or(all, |n| (n / 5 * 3 / GIB).max(1));
        all.min(safe)
            .max(2)
            .saturating_mul(GIB)
            .min(self.maximum_bytes())
    }

    pub(super) fn appimage(&self, settings: &SettingsView) -> bool {
        self.probe.appimage(settings)
    }

    pub(super) fn packaging(&self) -> Option<&'static str> {
        self.probe.tools.get("AppImage tool").map(|found| {
            if *found {
                "appimagetool · Installed"
            } else {
                "appimagetool · Missing"
            }
        })
    }
    pub(super) fn needs_download(&self) -> bool {
        self.probe.tools.values().any(|ready| !ready)
    }

    pub(super) fn missing(&self) -> Vec<String> {
        self.probe
            .tools
            .iter()
            .filter(|(_, ready)| !**ready)
            .map(|(name, _)| name.clone())
            .collect()
    }
    pub(super) fn missing_for(&self, components: &crate::Manager) -> Vec<String> {
        let mut missing = self.missing();
        missing.retain(|name| {
            crate::components::Tool::for_row(name)
                .and_then(|tool| components.verified_tool(tool))
                .is_none()
        });
        missing
    }

    pub(super) fn cache_namespace(&self) -> Option<&Path> {
        self.probe
            .cache_namespace
            .as_deref()
            .filter(|key| key.is_absolute())
    }

    pub(super) fn outputs(&self) -> impl Iterator<Item = &Path> {
        self.probe.logs.iter().filter_map(|p| p.parent())
    }
    pub(super) fn budget_gib(&self) -> u64 {
        self.budget_bytes / GIB
    }

    pub(super) fn budget_amount(&self) -> String {
        memory_amount(self.budget_bytes)
    }

    fn job_bytes(&self) -> u64 {
        self.probe.job_bytes.max(1)
    }

    pub(super) fn below_job_budget(&self) -> bool {
        self.budget_bytes < self.job_bytes()
    }

    pub(super) fn jobs(&self) -> u32 {
        (self.budget_bytes / self.job_bytes()).clamp(1, u64::from(self.ceiling())) as u32
    }

    pub(super) fn target_ms(&self) -> Vec<u64> {
        let jobs = self.jobs();
        self.work
            .iter()
            .flatten()
            .filter(|_| !self.below_job_budget())
            .map(|work| work.estimate(jobs))
            .collect()
    }

    pub(super) fn measured_time_ms(&self) -> Option<u64> {
        if self.history {
            self.time_ms()
        } else {
            None
        }
    }

    /// No estimate where the platform has measured nothing (web-1: ETA only after sampling real jobs).
    pub(super) fn time_ms(&self) -> Option<u64> {
        if self.profile.memory.is_some() || self.below_job_budget() {
            return None;
        }
        let jobs = self.jobs();
        let work = self.work.as_ref().filter(|work| !work.is_empty())?;
        Some(
            work.iter()
                .map(|w| w.estimate(jobs))
                .fold(0, u64::saturating_add),
        )
    }
}

pub(super) fn estimate(ms: u64) -> String {
    if ms < 60_000 {
        return "under a minute".into();
    }
    let unit = if ms < 600_000 { 1 } else { 5 };
    let minutes = (ms.saturating_add(unit * 30_000) / (unit * 60_000)) * unit;
    match (minutes / 60, minutes % 60) {
        (0, m) => format!("about {m} min"),
        (h, 0) => format!("about {h} h"),
        (h, m) => format!("about {h} h {m} min"),
    }
}

fn line(ui: &mut Ui, label: &str, value: &str, color: Color32) {
    let (r, _) = ui.allocate_exact_size(vec2(ui.available_width(), 46.), egui::Sense::hover());
    ui.painter().text(
        r.left_center(),
        Align2::LEFT_CENTER,
        label,
        FontId::proportional(15.),
        tone_ink(),
    );
    ui.painter().text(
        r.right_center(),
        Align2::RIGHT_CENTER,
        value,
        bold(15.),
        color,
    );
    ui.painter()
        .hline(r.x_range(), r.bottom() + 3., Stroke::new(1., tone_soft()));
}

impl Resources {
    fn select_budget_gib(&mut self, gib: u64) {
        if gib != self.budget_gib() {
            self.budget_bytes = gib.saturating_mul(GIB);
        }
    }

    fn slider(&mut self, ui: &mut Ui, phone: bool) {
        let height = if phone { 167. } else { 185. };
        let (rect, _) =
            ui.allocate_exact_size(vec2(ui.available_width(), height), egui::Sense::hover());
        let r = rect.shrink(16.);
        let track = egui::Rect::from_center_size(
            pos2(r.center().x, r.bottom() - 46.),
            vec2(r.width(), 44.),
        );
        let max_bytes = self.maximum_bytes();
        let min_bytes = if self.profile.memory.is_some() {
            GIB
        } else {
            2 * GIB
        }
        .min(max_bytes);
        self.budget_bytes = self.budget_bytes.clamp(min_bytes, max_bytes);
        let (min, max) = (min_bytes / GIB, max_bytes / GIB);
        let id = ui.make_persistent_id("ram-budget");
        let response = ui.interact(track, id, egui::Sense::click_and_drag());
        response.register(Role::Slider);
        if std::mem::take(&mut self.focus) || response.clicked() || response.drag_started() {
            response.request_focus();
        }
        let range = track.x_range().shrink(8.);
        if let Some(pos) = response.interact_pointer_pos() {
            let t = egui::remap_clamp(pos.x, range, 0.0..=1.0);
            self.select_budget_gib(min + (t * (max - min) as f32).round() as u64);
        }
        if response.has_focus() {
            ui.memory_mut(|m| {
                m.set_focus_lock_filter(
                    id,
                    egui::EventFilter {
                        horizontal_arrows: true,
                        ..Default::default()
                    },
                )
            });
            ui.input(|i| {
                let budget = self
                    .budget_gib()
                    .saturating_sub(i.num_presses(Key::ArrowLeft) as u64)
                    .saturating_add(i.num_presses(Key::ArrowRight) as u64)
                    .clamp(min, max);
                self.select_budget_gib(budget);
            });
        }
        response.widget_info(|| {
            egui::WidgetInfo::slider(
                ui.is_enabled(),
                self.budget_gib() as f64,
                "RAM budget in GiB",
            )
        });
        let p = ui.painter();
        p.rect_filled(rect, 9, super::source_view::tone_bg());
        let eta = self.time_ms().map(estimate).unwrap_or_else(|| {
            if self.profile.memory.is_some() {
                "Not yet known".into()
            } else {
                "Unavailable".into()
            }
        });
        let size = if phone { 18. } else { 30. };
        for (x, align, title, value, end, color) in [
            (
                r.left(),
                Align2::LEFT_TOP,
                "RAM budget",
                self.budget_amount(),
                min_bytes,
                tone_ink(),
            ),
            (
                r.right(),
                Align2::RIGHT_TOP,
                "Estimated build time",
                eta,
                max_bytes,
                tone_accent(),
            ),
        ] {
            p.text(
                pos2(x, r.top() + 2.),
                align,
                title,
                FontId::proportional(13.),
                tone_mut(),
            );
            p.text(pos2(x, r.top() + 24.), align, value, bold(size), color);
            p.text(
                pos2(x, r.bottom() - 17.),
                align,
                memory_amount(end),
                FontId::proportional(13.),
                tone_mut(),
            );
        }
        let t = (self.budget_gib() - min) as f32 / (max - min).max(1) as f32;
        let knob = pos2(egui::lerp(range, t), track.center().y);
        let rail = egui::Rect::from_center_size(track.center(), vec2(track.width(), 8.));
        p.rect_filled(rail, 4, super::tone_line());
        p.rect_filled(rail.with_max_x(knob.x), 4, tone_accent());
        p.circle_filled(knob, 8., tone_accent());
        if response.has_focus() {
            p.circle_stroke(knob, 11., Stroke::new(2., tone_accent()));
        }
    }

    fn cpu(&mut self, ui: &mut Ui, phone: bool) {
        let label = |n| match n {
            0 => "Use available CPUs".to_string(),
            1 => "1 job".into(),
            _ => format!("{n} jobs"),
        };
        let width = ui.available_width();
        let content = |ui: &mut Ui, limit: &mut u32| {
            ui.vertical(|ui| {
                if !phone {
                    ui.set_width(width - 252.);
                }
                ui.spacing_mut().item_spacing.y = 2.;
                ui.label(RichText::new("CPU limit").font(bold(15.)));
                ui.label(
                    RichText::new("Maximum parallel jobs")
                        .size(13.)
                        .color(tone_mut()),
                );
            });
            ui.spacing_mut().interact_size.y = 44.;
            egui::ComboBox::from_id_salt("cpu-limit")
                .width(if phone { width } else { 240. })
                .selected_text(label(*limit))
                .show_ui(ui, |ui| {
                    let mut choices = vec![0, self.probe.cpus, self.probe.jobs];
                    choices.extend(
                        (0..32)
                            .map(|i| 1u32 << i)
                            .take_while(|&i| i < self.probe.cpus),
                    );
                    choices.sort_unstable();
                    choices.dedup();
                    for n in choices {
                        ui.selectable_value(limit, n, label(n)).option(ui);
                    }
                })
                .response
                .nav();
        };
        if phone {
            ui.vertical(|ui| content(ui, &mut self.limit));
        } else {
            ui.horizontal(|ui| content(ui, &mut self.limit));
        }
    }

    fn show(&mut self, ui: &mut Ui, phone: bool, settings: &mut SettingsView) {
        self.show_for(&crate::platform::profile::CURRENT, ui, phone, settings);
    }

    fn show_for(
        &mut self,
        profile: &crate::platform::profile::Profile,
        ui: &mut Ui,
        phone: bool,
        settings: &mut SettingsView,
    ) {
        let available = self.probe.available_bytes.map_or_else(
            || "Available memory could not be measured.".into(),
            |n| format!("{} available.", memory_amount(n)),
        );
        let intro = match profile.memory {
            Some(memory) => memory.intro.to_owned(),
            None => format!(
                "{available} Builder adjusts how many jobs run at once to fit your RAM budget. Actual memory use can vary."
            ),
        };
        ui.label(RichText::new(intro).color(tone_mut()));
        if self.below_job_budget() {
            ui.colored_label(
                super::source_view::tone_error(),
                "There may not be enough memory to finish building.",
            );
        }
        ui.add_space(12.);
        self.slider(ui, phone);
        ui.add_space(10.);
        if let Some(n) = self.probe.available_bytes {
            line(
                ui,
                "Available for other apps",
                &memory_amount(n.saturating_sub(self.budget_bytes)),
                tone_ink(),
            );
        }
        let jobs = self.jobs();
        line(ui, "Concurrent jobs", &jobs.to_string(), tone_ink());
        settings
            .values
            .insert("jobs".into(), i64::from(jobs).into());
        ui.add_space(5.);
        let hint = if let Some(memory) = profile.memory {
            Some(memory.jobs_help)
        } else if self.below_job_budget() {
            None
        } else if jobs == self.ceiling() {
            Some("All available jobs can run. More RAM won’t shorten the estimate.")
        } else {
            Some("A larger budget lets more compiler jobs run at once.")
        };
        if let Some(hint) = hint {
            ui.label(RichText::new(hint).size(13.).color(tone_mut()));
        }
        if let Some(memory) = profile.memory {
            ui.label(RichText::new(memory.note).size(13.).color(tone_mut()));
        } else if self.time_ms().is_some() {
            let basis = if self.history {
                "Based on your last build."
            } else {
                "Based on reference builds. Preparing the code and packaging take extra time."
            };
            ui.label(RichText::new(basis).size(13.).color(tone_mut()));
        }
        ui.visuals_mut().hyperlink_color = tone_accent();
        if ui
            .add_sized([218., 44.], egui::Link::new("Use recommended RAM budget"))
            .nav()
            .clicked()
        {
            self.budget_bytes = self.recommended_bytes();
        }
        if profile.memory.is_some() {
            return;
        }
        self.cpu(ui, phone);
        ui.separator();
        ui.label(RichText::new("Runtime and toolchain").font(bold(16.)));
        for (name, found) in &self.probe.tools {
            let (status, color) = if *found {
                ("Ready", Color32::from_rgb(18, 111, 79))
            } else {
                ("Not found", Color32::DARK_RED)
            };
            line(ui, name, status, color);
        }
        if self.probe.tools.values().any(|ok| !ok) {
            ui.label("Download and install the missing tools before building.");
        }
    }
}

pub(super) fn show(
    ui: &mut Ui,
    phone: bool,
    state: &mut Result<Resources, String>,
    settings: &mut SettingsView,
) {
    ui.label(RichText::new("Build resources").font(bold(if phone { 24. } else { 28. })));
    match state {
        Ok(view) => view.show(ui, phone, settings),
        Err(error) => {
            ui.colored_label(Color32::DARK_RED, error.as_str());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn check_again_removes_only_the_verified_tool_from_missing_rows() {
        use crate::components::Tool;
        let temp = tempfile::tempdir().unwrap();
        let mut manager = crate::manager::tests::native_tool_fixture(temp.path());
        let mut view = Resources::for_test(1);
        view.probe.tools = [("C compiler".into(), false), ("Ninja".into(), false)].into();
        let missing = view.missing_for(&manager);
        assert_eq!(missing, ["C compiler", "Ninja"]);
        let offer = manager.tool_offer(Tool::Ninja).unwrap().clone();
        manager.download_tool(&missing, &offer).unwrap();
        crate::manager::tests::settle(&mut manager);
        assert_eq!(view.missing_for(&manager), ["C compiler"]);
        let ninja = manager.verified_tool(Tool::Ninja).unwrap();
        std::fs::remove_file(ninja).unwrap();
        assert_eq!(view.missing_for(&manager), missing);
    }

    #[test]
    fn resource_budget_displays_measured_units() {
        for (bytes, expected) in [
            (350 * (1 << 20), "350 MiB"),
            (0, "0 MiB"),
            (GIB, "1 GiB"),
            (24 * GIB, "24 GiB"),
        ] {
            let mut view = Resources::for_test(1);
            view.profile = crate::platform::profile::Profile::DESKTOP;
            view.probe.available_bytes = Some(bytes);
            view.budget_bytes = bytes;
            let ctx = egui::Context::default();
            crate::ui::install_fonts(&ctx);
            let frame = crate::test_frame(&ctx, Default::default(), |ui| view.slider(ui, false));
            let texts = frame
                .shapes
                .iter()
                .filter_map(|shape| match &shape.shape {
                    egui::Shape::Text(text) => Some(text.galley.text()),
                    _ => None,
                })
                .collect::<Vec<_>>();
            assert_eq!(texts.get(1), Some(&expected), "{bytes}: {texts:?}");
        }
    }

    #[test]
    fn estimates_are_rounded_not_stopwatch_times() {
        assert_eq!(estimate(1_703_000), "about 30 min");
        assert_eq!(estimate(3_840_000), "about 1 h 5 min");
        assert_eq!(estimate(3_590_000), "about 1 h");
        assert_eq!(estimate(43_000), "under a minute");
    }

    #[test]
    fn compiler_jobs_never_drop_below_one_at_the_byte_boundary() {
        let job_bytes = 603_979_776;
        for (available_bytes, expected) in [
            (0, 1),
            (job_bytes - 1, 1),
            (job_bytes, 1),
            (2 * job_bytes, 2),
        ] {
            let mut view = Resources::new(
                Probe {
                    appimage_supported: None,
                    available_bytes: Some(available_bytes),
                    cpus: 2,
                    jobs: 0,
                    job_bytes,
                    cache_namespace: None,
                    work: None,
                    logs: vec![],
                    tools: Default::default(),
                },
                false,
            );
            view.profile = crate::platform::profile::Profile::DESKTOP;
            view.budget_bytes = view.recommended_bytes();
            assert_eq!(view.budget_gib(), available_bytes / GIB);
            assert_eq!(view.jobs(), expected, "{available_bytes} bytes available");
            let ctx = egui::Context::default();
            crate::ui::install_fonts(&ctx);
            let _ = crate::test_frame(&ctx, Default::default(), |ui| view.slider(ui, false));
            assert_eq!(
                view.jobs(),
                expected,
                "{available_bytes} bytes after painting"
            );
        }
    }

    #[test]
    fn dark_panel_contrast() {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut view = Resources::new(
            Probe {
                appimage_supported: None,
                available_bytes: Some(20 * GIB),
                cpus: 8,
                jobs: 0,
                job_bytes: GIB,
                cache_namespace: None,
                work: None,
                logs: vec![],
                tools: Default::default(),
            },
            false,
        );
        let old = crate::ui::DARK.replace(true);
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            view.slider(ui, false);
        });
        crate::ui::DARK.set(old);
        assert!(out.shapes.iter().any(
            |s| matches!(&s.shape,egui::Shape::Rect(r) if r.fill==Color32::from_rgb(14,15,18))
        ));
    }
    #[test]
    fn first_build_uses_the_shipped_bank_measurement_and_the_selected_budget() {
        let probe = Probe {
            appimage_supported: None,
            available_bytes: Some(20 * GIB),
            cpus: 8,
            jobs: 0,
            job_bytes: GIB,
            cache_namespace: None,
            work: Some(("image".into(), 256 * 16384)),
            logs: vec!["missing".into()],
            tools: Default::default(),
        };
        let mut view = Resources::new(probe, false);
        assert_eq!(view.budget_gib(), 8);
        assert_eq!(view.jobs(), 8);
        assert_eq!(view.time_ms(), Some(6800));
        view.budget_bytes = 2 * GIB;
        assert_eq!(view.jobs(), 2);
        assert_eq!(view.time_ms(), Some(27200));
        view.limit = 1;
        assert_eq!(view.jobs(), 1);
        assert_eq!(view.time_ms(), Some(54400));
    }

    #[test]
    fn game_boy_includes_analysis_before_the_parallel_compile() {
        let work = Work::reference("gb", 256 * 16384, false).unwrap();
        assert_eq!(work.estimate(8), 42_400 + 6800);
        assert_eq!(work.estimate(1), 42_400 + 54_400);
    }

    #[test]
    fn switch_uses_the_effective_modules_and_not_the_romfs() {
        let work = Work::reference("exefs", 38_330_923, false).unwrap();
        assert_eq!(work.estimate(1), 70_697_179 + 18_170);
        assert!(work.estimate(16) < work.estimate(8));
    }

    #[test]
    fn an_unmeasurable_host_still_has_a_bounded_budget_after_a_cpu_change() {
        let mut view = Resources::new(
            Probe {
                appimage_supported: None,
                available_bytes: None,
                cpus: 8,
                jobs: 0,
                job_bytes: GIB,
                cache_namespace: None,
                work: Some(("gb".into(), 32768)),
                logs: vec!["missing".into()],
                tools: Default::default(),
            },
            false,
        );
        view.limit = 1;
        assert!(view.budget_bytes <= view.maximum_bytes());
        assert_eq!(view.jobs(), 1);
    }

    #[test]
    fn log_keeps_the_latest_cost_for_each_object_and_adds_link_once() {
        let history = b"# ninja log v7\n1\t9001\t0\ta.o\t123\n1\t501\t0\tb.o\t234\n0\t500\t0\ta.o\t456\n500\t700\t0\tgame\t789\n";
        let work = Work::history(history.as_slice()).unwrap();
        assert_eq!(work.estimate(2), 700);
        assert_eq!(work.estimate(1), 1200);
        assert!(Work::history(b"not a log".as_slice()).is_none());
    }

    fn drawn(profile: &crate::platform::profile::Profile) -> String {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut settings = SettingsView::default();
        let mut view = Resources::new(
            Probe {
                appimage_supported: None,
                available_bytes: None,
                cpus: 4,
                jobs: 0,
                job_bytes: GIB,
                cache_namespace: None,
                work: None,
                logs: vec![],
                tools: [("C compiler".to_string(), false)].into(),
            },
            false,
        );
        view.profile = *profile;
        view.budget_bytes = view.recommended_bytes();
        crate::test_frame(&ctx, Default::default(), |ui| {
            view.show_for(profile, ui, false, &mut settings);
        })
        .shapes
        .into_iter()
        .filter_map(|s| match s.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect::<Vec<_>>()
        .join("\n")
    }

    #[test]
    fn the_web_profile_draws_resources_as_web_1_does() {
        let text = drawn(&crate::platform::profile::Profile::WEB);
        for shown in [
            "Your browser doesn’t report how much is free.",
            "RAM budget",
            "Not yet known",
            "4 GiB",
            "Concurrent jobs",
            "Fewer jobs use less memory.",
            "The budget guides scheduling, not a hard limit.",
            "Use recommended RAM budget",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
        for hidden in [
            "CPU limit",
            "Runtime and toolchain",
            "C compiler",
            "Available memory",
            "Unavailable",
            "Builder adjusts",
        ] {
            assert!(!text.contains(hidden), "unexpected {hidden}: {text}");
        }
        assert!(
            text.contains("1 GiB\nCompleted") || text.contains("RAM budget\n1 GiB"),
            "{text}"
        );
        let desktop = drawn(&crate::platform::profile::Profile::DESKTOP);
        assert!(desktop.contains("CPU limit") && desktop.contains("Runtime and toolchain"));
    }

    #[test]
    fn the_web_budget_starts_at_one_gib_whatever_the_saved_native_default() {
        let mut settings = SettingsView::default();
        settings.resource_defaults = Some((8, 4));
        let out = crate::platform::CliOutput {
            code: Some(0),
            stdout: br#"{"available_bytes":null,"cpus":4,"jobs":0,"job_bytes":1073741824,"logs":[],"tools":{},"work":null}"#.to_vec(),
            ..Default::default()
        };
        let mut view = Resources::from_output(&out, &settings).unwrap();
        view.profile = crate::platform::profile::Profile::WEB;
        view.apply_defaults(&settings);
        assert_eq!(view.budget_gib(), 1);
        view.profile = crate::platform::profile::Profile::DESKTOP;
        view.apply_defaults(&settings);
        assert_eq!(view.budget_gib(), 4.min(view.maximum_bytes() / GIB));
    }
}
