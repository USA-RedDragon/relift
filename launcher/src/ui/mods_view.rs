//! The same load-order editor serves the build wizard and a library project.
use super::*;
use crate::mods::{Mods, Row};
use crate::ui::source_view::tone_error;
use egui::{pos2, vec2, Align2, Rect, Stroke, Ui};
use std::path::{Path, PathBuf};

pub(super) struct ModsView {
    pub model: Mods,
    pub live: Vec<Row>,
    has_build: bool,
    pub bundled: bool,
    title: String,
    focus: Option<usize>,
    /// The bundled row whose ••• menu is open.
    bundled_focus: Option<usize>,
    /// The Options button that opened the options screen, so going back lands on it again.
    from: Option<egui::Id>,
    restore: Option<egui::Id>,
    pub(super) catalog: Vec<crate::options::Bundled>,
    switches: std::sync::Arc<[crate::options::Switch]>,
    values: Option<crate::options::Values>,
    /// The bundled mod whose options are open.
    pub(super) options: Option<usize>,
    /// Why the last build is out of date (the receipt's reasons), beside the rows' own changes.
    pub(super) reasons: Vec<String>,
    /// Opening order while saved moves differ from it, independent of refreshed receipt reasons.
    prior_order: Option<PriorOrder>,
    browser: Option<BrowserEdit>,
    picker: Option<Picker>,
    note: String,
}

struct PriorOrder {
    names: Vec<String>,
    sidecar: Option<Vec<u8>>,
}

struct BrowserEdit {
    id: String,
    original: Vec<u8>,
    built_order: Vec<String>,
    files: std::sync::Arc<dyn crate::platform::Files>,
    pending: Option<std::sync::mpsc::Receiver<std::io::Result<PathBuf>>>,
}

struct Picker {
    folder: bool,
    replace: Option<usize>,
    paths: Vec<PathBuf>,
}

fn import_action(ui: &mut Ui, label: &str) -> bool {
    ui.add(outlined_button(label, typography::mod_import()).min_size(vec2(0., 44.)))
        .nav()
        .clicked()
}

/// A small action button for a row's menu.
fn small(ui: &mut Ui, label: &str, color: Color32) -> bool {
    ui.add(
        egui::Button::new(
            RichText::new(label)
                .font(typography::compact_action())
                .color(color),
        )
        .min_size(vec2(0., 36.)),
    )
    .nav()
    .clicked()
}

pub(super) fn has_bundled(files: &dyn crate::platform::Files, project: &Path) -> bool {
    let project = crate::inspect::project_dir(files, project);
    files
        .read(&project.join("relift.toml"))
        .ok()
        .and_then(|bytes| toml::from_slice::<toml::Table>(&bytes).ok())
        .is_some_and(|doc| {
            doc.get("mods")
                .and_then(|mods| mods.get("bundled"))
                .and_then(toml::Value::as_array)
                .is_some_and(|rows| !rows.is_empty())
        })
}

#[test]
fn nds_hidden_switch_survives_parent_reset() {
    use crate::platform::{Files, MemFiles};
    let files = std::sync::Arc::new(MemFiles::default());
    let root = Path::new("project");
    files
        .write(
            &root.join("relift.toml"),
            b"[[mods.bundled]]\nname='base'\n[[mods.bundled]]\nname='probe'\nhidden=true",
        )
        .unwrap();
    let path = root.join(".relift-mods/options.json");
    files
        .write(&path, br#"{"mod.probe":true,"mod.display":true}"#)
        .unwrap();
    let settings: Vec<relift_info::Setting> = serde_json::from_str(
        r#"[
            {"key":"mod.base","type":"bool","default":true},
            {"key":"mod.probe","mod":"base","type":"bool","default":false},
            {"key":"mod.display","mod":"base","type":"bool","default":false}
        ]"#,
    )
    .unwrap();
    let mut view = ModsView::from_ds_build(
        files.clone(),
        root,
        "Game".into(),
        &["mod.base".into(), "mod.probe".into()],
        &settings,
    )
    .unwrap();
    assert_eq!(view.catalog.len(), 1);
    let parent = &view.catalog[0];
    let values = view.values.as_mut().unwrap();
    values.reset(parent).unwrap();
    let saved: serde_json::Value = serde_json::from_slice(&files.read(&path).unwrap()).unwrap();
    assert_eq!(saved, serde_json::json!({"mod.probe": true}));
    assert_eq!(parent.options.len(), 1);
    assert_eq!(parent.options[0].key, "mod.display");
}

#[test]
fn ds_build_preserves_hidden_requirements() {
    use crate::platform::{Files, MemFiles};
    let files = std::sync::Arc::new(MemFiles::default());
    let root = Path::new("project");
    files
        .write(
            &root.join("relift.toml"),
            br#"
        [[mods.bundled]]
        name = "base"
        hidden = true
        [[mods.bundled]]
        name = "addon"
        requires = ["base"]
    "#,
        )
        .unwrap();
    let settings: Vec<relift_info::Setting> = serde_json::from_str(
        r#"[
        {"key":"mod.base","type":"bool","default":false},
        {"key":"mod.addon","type":"bool","default":false}
    ]"#,
    )
    .unwrap();
    let keys = ["mod.base".into(), "mod.addon".into()];
    let mut view =
        ModsView::from_ds_build(files.clone(), root, "Game".into(), &keys, &settings).unwrap();
    assert_eq!(view.catalog.len(), 1);
    view.values
        .as_mut()
        .unwrap()
        .toggle(&view.catalog[0])
        .unwrap();
    let saved = files.read(&root.join(".relift-mods/options.json")).unwrap();
    assert_eq!(
        serde_json::from_slice::<serde_json::Value>(&saved).unwrap(),
        serde_json::json!({"mod.addon":true,"mod.base":true})
    );
}

#[test]
fn nds_manifest_step_requires_entries() {
    use crate::platform::{Files, MemFiles};
    let files = MemFiles::default();
    let root = Path::new("project");
    for (body, expected) in [
        ("# bundled mods", false),
        ("[mods]\nbundled=[]", false),
        ("[[mods.bundled]]\nname='base'", true),
    ] {
        files
            .write(&root.join("relift.toml"), body.as_bytes())
            .unwrap();
        assert_eq!(has_bundled(&files, root), expected, "{body}");
    }
}

#[test]
fn nds_boolean_options_use_a_single_toggle() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = test_view(dir.path());
    view.model.guest = "nds".into();
    view.catalog[0].options = vec![crate::options::Opt {
        key: "display".into(),
        switch: None,
        label: "Show personal best".into(),
        text: String::new(),
        live: false,
        default: false.into(),
        kind: crate::options::Kind::Bool,
    }];
    view.options = Some(0);
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    let out = crate::test_frame(&ctx, Default::default(), |ui| {
        ui.set_max_width(330.);
        view.show(ui, true, &[]);
    });
    for want in [
        "Default: Off · Next launch",
        "Changes apply the next time you launch. No rebuild needed.",
    ] {
        assert!(
            out.shapes
                .iter()
                .any(|s| matches!(&s.shape, egui::Shape::Text(t) if t.galley.text()==want)),
            "{want}"
        );
    }
}

#[test]
fn nds_bundled_only() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = test_view(dir.path());
    view.model.guest = "nds".into();
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    for phone in [false, true] {
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            ui.set_max_width(if phone { 330. } else { 720. });
            view.show(ui, phone, &[dir.path().join("external.ips")]);
        });
        assert!(
            view.note.is_empty(),
            "DS must ignore file drops: {}",
            view.note
        );
        let labels = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text()),
                _ => None,
            })
            .collect::<Vec<_>>();
        for want in [
            "Game · Nintendo DS",
            "Bundled mods",
            "2 enabled",
            "Shadows",
            "Grass",
            "Applies next launch",
            "Only mods bundled with this project are available. You can change these settings without rebuilding.",
        ] {
            assert!(labels.contains(&want), "{want}: {labels:?}");
        }
        for unwanted in [
            "+ Import file",
            "+ Import folder",
            "Load order",
            "Discard changes",
            "IPS, UPS or BPS",
        ] {
            assert!(!labels.contains(&unwanted), "{unwanted}");
        }
    }
}

#[test]
fn switch_mod_rows_explain_when_changes_take_effect() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = test_view(dir.path());
    view.catalog.clear();
    for code in [false, true] {
        view.model.rows.push(Row {
            name: format!("Mod {code}"),
            enabled: false,
            code,
            data: !code,
            revision: 1,
            source: PathBuf::new(),
            digest: String::new(),
            file: PathBuf::new(),
        });
    }
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    for phone in [false, true] {
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            ui.set_max_width(if phone { 360. } else { 720. });
            view.show(ui, phone, &[]);
        });
        for label in ["+ Import file", "+ Import folder"] {
            let font = out.shapes.iter().find_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text() == label => {
                    Some(text.galley.job.sections[0].format.font_id.clone())
                }
                _ => None,
            });
            assert_eq!(font, Some(control(13.)), "{label}");
        }
        let boxes = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Rect(r) if r.rect.size() == Vec2::splat(22.) => Some(r.rect.top()),
                _ => None,
            })
            .collect::<Vec<_>>();
        assert_eq!(boxes.len(), 2);
        assert_eq!(boxes[1] - boxes[0], if phone { 60. } else { 55. });
        for want in [
            "+ Import folder",
            "IPS or PCHTXT files · Atmosphère or Ryujinx folders",
            "Code patch, applied when the game is built",
            "Files loaded when the game starts",
        ] {
            assert!(out.shapes.iter().any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==want && t.galley.size().x <= s.clip_rect.width())),"{want}");
        }
    }
}

#[test]
fn applying_files_to_an_existing_project_without_a_receipt() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let file = PathBuf::from("stage/Textures");
    std::fs::create_dir_all(root.join(".relift-mods").join(&file).join("romfs")).unwrap();
    let mut view = test_view(root);
    view.model.rows.push(Row {
        name: "Textures".into(),
        enabled: true,
        code: false,
        data: true,
        revision: 1,
        source: root.join("Textures"),
        digest: "files".into(),
        file,
    });
    assert_eq!(view.finish_label(), "Apply at launch");
    view.apply().unwrap();
    assert_eq!(crate::mods::launch_args(root).len(), 2);
    assert!(crate::rebuild::load(root).unwrap().is_none());
    view.model.rows[0].enabled = false;
    view.apply().unwrap();
    assert!(crate::mods::launch_args(root).is_empty());
}

#[cfg(test)]
fn first_build_mods_fixture(project: &Path, path: &Path) -> ModsView {
    crate::fixture_file(project.join("relift.toml"), b"[game]\nguest = 'gb'\n").unwrap();
    let info = crate::SourceInspection::named_for_test("gb", "Test game");
    ModsView::open(&project.join("relift.toml"), project, "gb", path, &info).unwrap()
}

#[cfg(test)]
fn first_build_mods_add_patch(view: &mut ModsView) {
    view.model.rows.push(Row {
        name: "test.ips".into(),
        enabled: true,
        code: true,
        data: false,
        revision: 1,
        source: view.model.project.join("test.ips"),
        digest: "patch".into(),
        file: "stage/test.ips".into(),
    });
}

#[cfg(test)]
fn first_build_mods_labels(view: &mut ModsView) -> Vec<String> {
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);
    let out = crate::test_frame(&ctx, Default::default(), |ui| {
        ui.set_max_width(720.);
        view.show(ui, false, &[]);
    });
    out.shapes
        .into_iter()
        .filter_map(|shape| match shape.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect()
}

#[test]
fn first_build_mods_empty_does_not_claim_a_build() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = first_build_mods_fixture(dir.path(), &dir.path().join("test.gb"));
    let labels = first_build_mods_labels(&mut view);
    assert!(
        !labels.iter().any(|s| s.contains("last build")),
        "{labels:?}"
    );
    assert!(labels
        .iter()
        .any(|s| s == "Enabled mods are applied when you first build the game."));
}

#[test]
fn first_build_mods_changed_does_not_claim_a_replacement() {
    let dir = tempfile::tempdir().unwrap();
    let mut view = first_build_mods_fixture(dir.path(), &dir.path().join("test.gb"));
    first_build_mods_add_patch(&mut view);
    let labels = first_build_mods_labels(&mut view);
    assert!(
        !labels.iter().any(|s| s == "Rebuild required"),
        "{labels:?}"
    );
    assert!(
        !labels.iter().any(|s| s.contains("Keep the working build")),
        "{labels:?}"
    );
    assert!(labels
        .iter()
        .any(|s| s == "Enabled mods are applied when you first build the game."));
    assert!(view.finish());
    assert!(crate::rebuild::load(dir.path()).unwrap().is_none());
}

#[test]
fn first_build_mods_matching_receipt_names_the_last_build() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let source = root.join("test.gb");
    let _ = first_build_mods_fixture(root, &source);
    let inputs = crate::rebuild::Inputs::new(root, "gb", None, None, vec![]).unwrap();
    crate::rebuild::Receipt::capture(&root.join("relift.toml"), root, inputs)
        .unwrap()
        .publish(root)
        .unwrap();
    let mut view = first_build_mods_fixture(root, &source);
    assert!(first_build_mods_labels(&mut view)
        .iter()
        .any(|s| s == "Enabled mods match the last build."));
}

#[test]
fn first_build_mods_changed_receipt_keeps_the_working_build() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let source = root.join("test.gb");
    let _ = first_build_mods_fixture(root, &source);
    let inputs = crate::rebuild::Inputs::new(root, "gb", None, None, vec![]).unwrap();
    crate::rebuild::Receipt::capture(&root.join("relift.toml"), root, inputs)
        .unwrap()
        .publish(root)
        .unwrap();
    let mut view = first_build_mods_fixture(root, &source);
    first_build_mods_add_patch(&mut view);
    let labels = first_build_mods_labels(&mut view);
    assert!(labels.iter().any(|s| s == "Rebuild required"), "{labels:?}");
    assert!(
        labels
            .iter()
            .any(|s| s.contains("Keep the working build until the replacement succeeds.")),
        "{labels:?}"
    );
}

#[test]
fn first_build_mods_header_abbreviates_home_but_not_external_paths() {
    let dir = tempfile::tempdir().unwrap();
    let home = std::env::home_dir().expect("home directory");
    let path = home
        .with_file_name("relift-unrelated-home")
        .join("roms/test.gb");
    for (path, expected) in [
        (home.join("roms/test.gb"), "~/roms/test.gb".into()),
        (path.clone(), path.display().to_string()),
    ] {
        let mut view = first_build_mods_fixture(dir.path(), &path);
        let labels = first_build_mods_labels(&mut view);
        assert!(labels.contains(&expected), "{labels:?}");
    }
}

#[test]
fn dark_panel_contrast() {
    let ctx = egui::Context::default();
    crate::ui::install_fonts(&ctx);

    let old = crate::ui::DARK.replace(true);
    let out = crate::test_frame(&ctx, Default::default(), |ui| {
        well(ui, |ui| {
            ui.label("No pending changes");
        });
    });
    crate::ui::DARK.set(old);
    assert!(out
        .shapes
        .iter()
        .any(|s| matches!(&s.shape,egui::Shape::Rect(r) if r.fill==Color32::from_rgb(14,15,18))));
}
fn well(ui: &mut Ui, body: impl FnOnce(&mut Ui)) {
    ui.add_space(10.);
    egui::Frame::new()
        .fill(super::source_view::tone_bg())
        .inner_margin(16)
        .corner_radius(9)
        .show(ui, |ui| {
            ui.set_min_width(ui.available_width());
            body(ui);
        });
}

fn link(ui: &mut Ui, label: &str, role: typography::Link) -> bool {
    ui.add(
        egui::Button::new(RichText::new(label).color(tone_accent()).font(role.font())).frame(false),
    )
    .nav()
    .clicked()
}

/// Width of a row's reorder and menu buttons.
const fn arrow_w(phone: bool) -> f32 {
    if phone {
        38.
    } else {
        40.
    }
}

/// The room every row keeps for its Options button, so the arrows line up whether a mod has options or not.
const fn slot(phone: bool) -> f32 {
    if phone {
        46.
    } else {
        102.
    }
}

/// Width right of a row's text: the Options slot, the arrows (not on phones) and •••.
fn trailing(phone: bool) -> f32 {
    slot(phone) + arrow_w(phone) * if phone { 1. } else { 3. }
}

fn order_arrow(ui: &Ui, c: egui::Pos2, up: bool, enabled: bool) {
    let sign = if up { -1. } else { 1. };
    let tip = c + vec2(0., 4. * sign);
    let stroke = Stroke::new(1., if enabled { tone_ink() } else { tone_line() });
    for d in [
        vec2(0., -8. * sign),
        vec2(-2., -2. * sign),
        vec2(2., -2. * sign),
    ] {
        ui.painter().line_segment([tip, tip + d], stroke);
    }
}

fn order_action(ui: &mut Ui, label: &str, up: bool) -> bool {
    let id = egui::IdSalt::new(label);
    let icon = egui::Atom::custom(id, Vec2::splat(10.));
    let text = RichText::new(label)
        .font(typography::compact_action())
        .color(tone_ink());
    let button = egui::Button::new((icon, text))
        .min_size(vec2(0., 40.))
        .atom_ui(ui);
    if let Some(rect) = button.rect(id) {
        order_arrow(ui, rect.center(), up, ui.is_enabled());
    }
    button.response.nav().clicked()
}

/// Draw a row's up, down and ••• buttons at its right edge; the one clicked: 1 earlier, 2 later, 3 menu.
fn controls(ui: &mut Ui, r: Rect, phone: bool, (up, down): (bool, bool)) -> Option<u8> {
    let w = arrow_w(phone);
    let left = r.right() - w * if phone { 1. } else { 3. };
    let mut event = None;
    for (k, name, enabled) in [
        (1, "Move earlier", up),
        (2, "Move later", down),
        (3, "Manage", true),
    ] {
        if phone && k != 3 {
            continue;
        }
        let rect = Rect::from_min_size(
            pos2(
                if phone {
                    left
                } else {
                    left + f32::from(k - 1) * w
                },
                r.top(),
            ),
            vec2(w, r.height()),
        );
        let c = rect.center();
        if k == 3 {
            for dx in [-6., 0., 6.] {
                ui.painter()
                    .circle_filled(c + vec2(dx, 0.), 1.7, tone_ink());
            }
        } else {
            order_arrow(ui, c, k == 1, enabled);
        }
        if enabled && button(ui, rect, name, Role::Button) {
            event = Some(k);
        }
    }
    event
}

mod options_ui;
use crate::mods::signature;
#[cfg(test)]
pub(super) use options_ui::tests::view as test_view;

impl ModsView {
    pub(super) fn enabled_bundled(&self) -> usize {
        self.enabled_bundled_names().count()
    }

    pub(super) fn enabled_bundled_names(&self) -> impl Iterator<Item = &str> {
        self.catalog
            .iter()
            .filter(|m| self.on(m))
            .map(|m| m.label.as_str())
    }

    pub(super) fn bundled_only(&self) -> bool {
        self.model.inventory_only || crate::mods::bundled_only(&self.model.guest)
    }

    fn browser_order(&self) -> bool {
        self.browser.is_some() && self.catalog.len() > 1
    }

    pub(super) fn browser_id(&self) -> Option<&str> {
        self.browser.as_ref().map(|edit| edit.id.as_str())
    }

    fn bundled_list(&mut self, ui: &mut Ui, phone: bool) {
        ui.label(
            RichText::new(format!(
                "{} · {}",
                self.title,
                source_view::guest_name(&self.model.guest)
            ))
            .color(tone_mut()),
        );
        ui.add_space(16.);
        let (heading, count) = if self.browser_order() {
            (
                "Load order",
                format!("{} enabled · First to last", self.enabled_bundled()),
            )
        } else {
            (
                "Bundled mods",
                format!("{} enabled", self.enabled_bundled()),
            )
        };
        let line = ui.label(RichText::new(heading).font(bold(15.))).rect;
        ui.painter().text(
            pos2(ui.max_rect().right(), line.center().y),
            Align2::RIGHT_CENTER,
            count,
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        ui.scope(|ui| {
            ui.spacing_mut().item_spacing.y = 0.;
            self.bundled_rows(ui, phone);
        });
        if !self.note.is_empty() {
            ui.label(RichText::new(&self.note).small().color(tone_error()));
        }
        if self.browser_order() {
            well(ui, |ui| {
                let (heading, detail) = self.summary();
                ui.label(RichText::new(heading).font(bold(15.)));
                ui.label(RichText::new(detail).small().color(tone_mut()));
            });
            ui.add_space(10.);
            if link(ui, "Discard changes", typography::Link::Mods) {
                if let Some(edit) = &self.browser {
                    match Self::from_browser(edit.files.clone(), &edit.id, self.title.clone()) {
                        Ok(Some(view)) => *self = view,
                        Ok(None) => self.note = "No saved bundled mods for this game.".into(),
                        Err(error) => self.note = error.to_string(),
                    }
                }
            }
            return;
        }
        well(ui, |ui| {
            ui.label(RichText::new("Applies next launch").font(bold(15.)));
            ui.label(RichText::new("Only mods bundled with this project are available. You can change these settings without rebuilding.").size(13.).color(tone_mut()));
        });
    }

    /// Use the launched binary's inventory even if the CLI or original is absent.
    /// The recipe supplies visibility and relationships, not labels or switch defaults.
    pub(super) fn from_ds_build(
        files: std::sync::Arc<dyn crate::platform::Files>,
        project: &Path,
        title: String,
        keys: &[String],
        settings: &[relift_info::Setting],
    ) -> Result<Self, String> {
        let bytes = files
            .read(&project.join("relift.toml"))
            .map_err(|e| e.to_string())?;
        let inventory = crate::options::build_inventory(&bytes, keys, settings)?;
        let view = Self::ds_catalog(files, project.to_owned(), title, &inventory)?;
        if view.catalog.is_empty() {
            return Err("No bundled mods are available for this build.".into());
        }
        Ok(view)
    }

    pub(super) fn browser_options(
        &self,
        files: &dyn crate::platform::Files,
    ) -> std::io::Result<Option<Vec<u8>>> {
        let options = match files.read(&self.model.project.join(".relift-mods/options.json")) {
            Ok(bytes) => Some(bytes),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
            Err(e) => return Err(e),
        };
        crate::options::validate_options(&self.switches, options.as_deref())?;
        Ok(options)
    }

    pub(super) fn from_ds_inventory(
        files: std::sync::Arc<dyn crate::platform::Files>,
        project: PathBuf,
        title: String,
        out: crate::platform::CliOutput,
    ) -> Result<Self, String> {
        if let Some(error) = out.spawn_error {
            return Err(error);
        }
        if out.code != Some(0) {
            return Err(String::from_utf8_lossy(&out.stderr).trim().to_owned());
        }
        Self::ds_catalog(files, project, title, &out.stdout)
    }

    fn ds_catalog(
        files: std::sync::Arc<dyn crate::platform::Files>,
        project: PathBuf,
        title: String,
        inventory: &[u8],
    ) -> Result<Self, String> {
        let (catalog, switches) =
            crate::options::inventory(inventory).map_err(|e| e.to_string())?;
        let values = crate::options::Values::open_in(files, &project).map_err(|e| e.to_string())?;
        Ok(Self::bundled_catalog(
            project, title, catalog, switches, values,
        ))
    }

    pub(super) fn from_browser(
        files: std::sync::Arc<dyn crate::platform::Files>,
        id: &str,
        title: String,
    ) -> std::io::Result<Option<Self>> {
        let Some(snapshot) = crate::backend::BrowserMods::open(files.as_ref(), id)? else {
            return Ok(None);
        };
        let mut saved = snapshot.saved;
        // This editor can publish bundled switches, not unrelated tuning settings.
        for row in &mut saved.catalog {
            row.options.retain(|option| option.switch.is_some());
        }
        let original = snapshot.values.switch_overrides(&saved.switches)?;
        let mut view = Self::bundled_catalog(
            Path::new("library").join(id),
            title,
            saved.catalog,
            saved.switches,
            snapshot.values,
        );
        view.model.guest = saved.guest;
        view.has_build = true;
        view.browser = Some(BrowserEdit {
            id: id.into(),
            original,
            built_order: saved.built_order,
            files,
            pending: None,
        });
        Ok(Some(view))
    }

    fn bundled_catalog(
        project: PathBuf,
        title: String,
        catalog: Vec<crate::options::Bundled>,
        switches: std::sync::Arc<[crate::options::Switch]>,
        values: crate::options::Values,
    ) -> Self {
        Self {
            catalog,
            switches,
            values: Some(values),
            reasons: vec![],
            prior_order: None,
            options: None,
            model: Mods::ds_bundled(project),
            has_build: false,
            title,
            live: vec![],
            bundled: true,
            focus: None,
            bundled_focus: None,
            from: None,
            restore: None,
            browser: None,
            picker: None,
            note: String::new(),
        }
    }

    pub(super) fn library(
        project: &crate::addons::Project,
        title: String,
        cli: Option<&Path>,
    ) -> Self {
        let model = Mods::library(project, cli);
        let live = model.rows.clone();
        let has_build = project.built().is_ok_and(|built| built.is_some());
        Self::with_model(model, title, live, has_build)
    }

    pub(super) fn acknowledge_library_build(&mut self) {
        self.has_build = true;
        self.live.clone_from(&self.model.rows);
    }

    pub fn open(
        cli: &Path,
        project: &Path,
        guest: &str,
        path: &Path,
        info: &crate::SourceInspection,
    ) -> Result<Self, String> {
        let mut model = Mods::open(cli, project, guest, (!info.is_project).then_some(path))
            .map_err(|e| e.to_string())?;
        let (live, has_build) =
            crate::mods::applied_with_receipt(project).map_err(|e| e.to_string())?;
        let bundled = !crate::rebuild::inventory(cli, project)
            .map_err(|e| e.to_string())?
            .is_empty();
        if let Err(e) = model.refresh() {
            model.conflict = Some(e.to_string());
        }
        let title = if guest == "switch" || crate::mods::bundled_only(guest) {
            info.title()
        } else {
            None
        }
        .unwrap_or_else(|| source_view::review::short_path(path));
        let mut catalog = if bundled {
            crate::options::load(cli, project).map_err(|e| e.to_string())?
        } else {
            vec![]
        };
        if !crate::mods::bundled_only(guest) {
            crate::options::apply_order(&mut catalog, &crate::options::load_order(project));
        }
        let values = crate::options::Values::open(project).ok();
        let mut view = Self::with_model(model, title, live, has_build);
        view.catalog = catalog;
        view.values = values;
        view.bundled = bundled;
        Ok(view)
    }

    fn with_model(model: Mods, title: String, live: Vec<Row>, has_build: bool) -> Self {
        Self {
            has_build,
            catalog: vec![],
            switches: Default::default(),
            values: None,
            reasons: vec![],
            prior_order: None,
            options: None,
            model,
            title,
            live,
            bundled: false,
            focus: None,
            bundled_focus: None,
            from: None,
            restore: None,
            browser: None,
            picker: None,
            note: String::new(),
        }
    }

    /// One step up: the options screen goes back to the list. False when already at the list.
    pub fn back(&mut self) -> bool {
        self.close_options()
    }

    fn close_options(&mut self) -> bool {
        self.restore = self.from.take();
        self.options.take().is_some()
    }

    #[cfg(test)]
    pub fn game_title(&self) -> &str {
        &self.title
    }

    /// The game's display title, never a path or the project's folder name.
    pub fn set_title(&mut self, title: &str) {
        self.title = title.to_owned();
    }

    /// A rebuild is pending: a code patch changed, or the last build is stale for a reason the rows do
    /// not show (the rows' own changes are `changed`).
    pub fn rebuild_pending(&self) -> bool {
        if !self.has_build {
            return false;
        }
        if let Some(edit) = &self.browser {
            return self.browser_order()
                && self.catalog.iter().map(|m| &m.name).ne(&edit.built_order);
        }
        self.changed(true)
            || self.prior_order.is_some()
            || self
                .reasons
                .iter()
                .any(|r| !r.starts_with("Updated:") && r != "Code patches changed")
    }

    /// The primary button: Done unless something is pending.
    pub fn finish_label(&self) -> &'static str {
        if self.rebuild_pending() {
            "Review rebuild"
        } else if self.changed(false) {
            "Apply at launch"
        } else {
            "Done"
        }
    }

    /// The box under the list: what is pending and what that means.
    fn summary(&self) -> (&'static str, String) {
        if let Some(e) = &self.model.conflict {
            ("Conflicting code patches", e.clone())
        } else if !self.has_build {
            (
                "First build",
                "Enabled mods are applied when you first build the game.".into(),
            )
        } else if self.rebuild_pending() {
            if self.browser_order() {
                return ("Rebuild required", "Pick the project again to apply the preferred load order. Keep the working build until the replacement succeeds.".into());
            }
            let mut why = self
                .reasons
                .iter()
                .filter(|r| !r.starts_with("Updated:") && *r != "Code patches changed")
                .cloned()
                .collect::<Vec<_>>();
            if self.prior_order.is_some() && !why.iter().any(|r| r == "Bundled mods changed") {
                why.push("Bundled mods changed".into());
            }
            let mut detail = String::new();
            if !why.is_empty() {
                detail = format!("{}. ", why.join(" · "));
            }
            detail.push_str("Recompile affected code and relink. Keep the working build until the replacement succeeds.");
            ("Rebuild required", detail)
        } else if self.changed(false) {
            ("Applies next launch", "No rebuild required.".into())
        } else {
            (
                "No pending changes",
                "Enabled mods match the last build.".into(),
            )
        }
    }

    fn on(&self, m: &crate::options::Bundled) -> bool {
        self.values.as_ref().map_or(m.on, |v| v.is_on(m))
    }

    fn set(&mut self, o: &crate::options::Opt, v: serde_json::Value) {
        if let Some(values) = &mut self.values {
            if let Err(e) = values.set(o, v) {
                self.note = e.to_string();
            }
        }
    }

    pub(super) fn saving(&self) -> bool {
        self.browser
            .as_ref()
            .is_some_and(|edit| edit.pending.is_some())
    }

    /// Done may close the editor only once the receipt has been published.
    pub(super) fn finish(&mut self) -> bool {
        let Some(edit) = &mut self.browser else {
            if !self.has_build && self.changed(true) {
                return true;
            }
            if let Err(error) = self.apply() {
                self.model.conflict = Some(error);
                return false;
            }
            return true;
        };
        if edit.pending.is_none() {
            self.note.clear();
            let values = self.values.as_ref().expect("browser snapshot");
            let bytes = match values.switch_overrides(&self.switches) {
                Ok(bytes) => bytes,
                Err(error) => {
                    self.note = error.to_string();
                    return false;
                }
            };
            let files = edit.files.as_ref();
            let save = if self.prior_order.is_some() {
                let order = self
                    .catalog
                    .iter()
                    .map(|m| m.name.clone())
                    .collect::<Vec<_>>();
                if bytes == edit.original {
                    crate::web_library::save_order(files, &edit.id, &order)
                } else {
                    crate::web_library::save_mods_with_order(files, &edit.id, &bytes, &order)
                }
            } else if bytes != edit.original {
                crate::web_library::save_mods(files, &edit.id, &bytes)
            } else {
                return true;
            };
            match save {
                Ok(receiver) => edit.pending = Some(receiver),
                Err(error) => self.note = error.to_string(),
            }
        }
        false
    }

    pub(super) fn poll_save(&mut self, ctx: &egui::Context) -> bool {
        use std::sync::mpsc::TryRecvError;
        let Some(edit) = &mut self.browser else {
            return false;
        };
        let Some(receiver) = &edit.pending else {
            return false;
        };
        match receiver.try_recv() {
            Ok(Ok(_)) => return true,
            Err(TryRecvError::Empty) => {
                ctx.request_repaint();
                return false;
            }
            Ok(Err(error)) => self.note = error.to_string(),
            Err(error) => self.note = error.to_string(),
        }
        edit.pending = None;
        false
    }

    pub fn apply(&self) -> Result<(), String> {
        self.model.apply().map_err(|e| e.to_string())
    }

    pub fn changed(&self, code: bool) -> bool {
        if !code && self.browser_order() {
            if let (Some(edit), Some(values)) = (&self.browser, &self.values) {
                return values
                    .switch_overrides(&self.switches)
                    .is_ok_and(|bytes| bytes != edit.original);
            }
        }
        signature(&self.model.rows, code) != signature(&self.live, code)
    }

    pub fn changes(&self) -> String {
        let mut changes = Vec::new();
        for row in self.model.rows.iter().filter(|r| r.enabled) {
            let previous = self.live.iter().find(|r| r.name == row.name && r.enabled);
            let change = match previous {
                None => "Enabled",
                Some(old) if old.digest != row.digest => "Updated",
                _ => continue,
            };
            changes.push(format!("{change}: {}", row.name));
        }
        for old in self.live.iter().filter(|r| r.enabled) {
            let change = match self.model.rows.iter().find(|r| r.name == old.name) {
                None => "Removed",
                Some(r) if !r.enabled => "Disabled",
                _ => continue,
            };
            changes.push(format!("{change}: {}", old.name));
        }
        if changes.is_empty() && (self.changed(true) || self.changed(false)) {
            return "Load order changed".into();
        }
        changes.join(" · ")
    }

    #[cfg(test)]
    pub(super) fn open_test_picker(&mut self) {
        self.choose(false, None);
        assert!(self.picker.is_some());
    }

    fn choose(&mut self, folder: bool, replace: Option<usize>) {
        let mut paths = std::env::var_os(if cfg!(windows) { "USERPROFILE" } else { "HOME" })
            .map(PathBuf::from)
            .and_then(|home| home.join("Downloads").read_dir().ok())
            .into_iter()
            .flatten()
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                if folder {
                    return p.is_dir() && !p.is_symlink();
                }
                let ext = p
                    .extension()
                    .unwrap_or_default()
                    .to_string_lossy()
                    .to_ascii_lowercase();
                p.is_file()
                    && !p.is_symlink()
                    && match self.model.guest.as_str() {
                        "linux" | "windows" if self.model.library => {
                            p.extension().is_some_and(|ext| ext == "c" || ext == "toml")
                        }
                        "switch" => matches!(ext.as_str(), "ips" | "pchtxt" | "zip"),
                        _ => matches!(ext.as_str(), "ips" | "ups" | "bps" | "zip"),
                    }
            })
            .collect::<Vec<_>>();
        paths.sort();
        self.picker = Some(Picker {
            folder,
            replace,
            paths,
        });
        self.focus = None;
        self.note.clear();
    }

    fn import(&mut self, path: &Path) {
        let replace = self.picker.take().and_then(|p| p.replace);
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        let update = replace.is_some()
            || self
                .model
                .rows
                .iter()
                .skip(self.model.fixed)
                .any(|r| r.name == name);
        self.note = match self.model.import(path, replace) {
            Ok(()) if update => format!("Updated {name} in place."),
            Ok(()) => format!("Imported {name}."),
            Err(e) => e.to_string(),
        };
        self.focus = None;
    }

    fn pick(&mut self, ui: &mut Ui) {
        let Some(picker) = &self.picker else {
            return;
        };
        let mut choice = None;
        let mut cancel = false;
        well(ui, |ui| {
            let kind = if picker.folder { "folder" } else { "file" };
            ui.label(RichText::new(format!("Downloads / Choose a {kind}")).font(bold(15.)));
            for path in &picker.paths {
                let name = path.file_name().unwrap_or_default().to_string_lossy();
                let tag = if self.model.rows.iter().any(|r| r.name == name) {
                    "Update existing"
                } else if path.join("romfs").is_dir() {
                    "RomFS"
                } else if path
                    .extension()
                    .is_some_and(|s| s.eq_ignore_ascii_case("zip"))
                {
                    "ZIP"
                } else {
                    "Code patch"
                };
                let button = ui
                    .add_sized([ui.available_width(), 44.], egui::Button::new(""))
                    .nav();
                let r = button.rect;
                let text = ui.painter().layout_no_wrap(
                    name.into_owned(),
                    typography::picker_row(),
                    tone_ink(),
                );
                ui.painter()
                    .with_clip_rect(r.shrink2(vec2(12., 0.)).with_max_x(r.right() - 106.))
                    .galley(
                        pos2(r.left() + 12., r.center().y - text.size().y / 2.),
                        text,
                        tone_ink(),
                    );
                ui.painter().text(
                    r.right_center() - vec2(12., 0.),
                    Align2::RIGHT_CENTER,
                    tag,
                    egui::FontId::proportional(12.),
                    tone_mut(),
                );
                if button.clicked() {
                    choice = Some(path.clone());
                }
            }
            cancel = link(ui, "Cancel", typography::Link::Mods);
        });
        if cancel {
            self.picker = None;
        }
        if let Some(path) = choice {
            self.import(&path);
        }
    }

    fn row(&mut self, ui: &mut Ui, i: usize, phone: bool) -> std::io::Result<()> {
        let row = &self.model.rows[i];
        let (r, _) = ui.allocate_exact_size(
            vec2(ui.available_width(), if phone { 60. } else { 55. }),
            egui::Sense::hover(),
        );
        let p = ui.painter();
        p.hline(r.x_range(), r.top(), Stroke::new(1., tone_line()));
        let label = r.with_max_x(r.right() - (trailing(phone) - slot(phone)));
        let check = Rect::from_center_size(r.left_center() + vec2(15., 0.), Vec2::splat(22.));
        if row.enabled {
            p.rect_filled(check, 2, tone_accent());
            p.line_segment(
                [
                    check.center() + vec2(-6., 0.),
                    check.center() + vec2(-2., 4.),
                ],
                Stroke::new(2.8, tone_paper()),
            );
            p.line_segment(
                [
                    check.center() + vec2(-2., 4.),
                    check.center() + vec2(6., -5.),
                ],
                Stroke::new(2.8, tone_paper()),
            );
        } else {
            if DARK.get() {
                p.rect_filled(check, 2, Color32::from_gray(59));
            }
            p.rect_stroke(
                check,
                2,
                Stroke::new(1., tone_mut()),
                egui::StrokeKind::Inside,
            );
        }
        let mut note = if self.model.library {
            "Applied when the library is built"
        } else if row.code {
            "Code patch, applied when the game is built"
        } else {
            "Files loaded when the game starts"
        }
        .to_owned();
        if !self.model.library && row.revision > 1 {
            note.push_str(&format!(" · Revision {}", row.revision));
        }
        let clipped = p.with_clip_rect(label.intersect(ui.clip_rect()));
        clipped.text(
            label.left_center() + vec2(36., -9.),
            Align2::LEFT_CENTER,
            &row.name,
            egui::FontId::proportional(13.),
            tone_ink(),
        );
        clipped.text(
            label.left_center() + vec2(36., 10.),
            Align2::LEFT_CENTER,
            note,
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        let first = self.model.fixed;
        if i < first {
            return Ok(());
        }
        let mut event = button(ui, label, &row.name, Role::Toggle).then_some(0);
        let last = self.model.rows.len();
        if let Some(k) = controls(ui, r, phone, (i != first, i + 1 != last)) {
            event = Some(k);
        }
        if let Some(k) = event {
            self.note.clear();
            self.bundled_focus = None;
            self.focus = if k == 3 && self.focus != Some(i) {
                Some(i)
            } else {
                None
            };
            match k {
                0 => self.model.toggle(i)?,
                1 => self.model.move_to(i, i - 1)?,
                2 => self.model.move_to(i, i + 1)?,
                _ => {}
            }
        }
        if self.focus == Some(i) {
            let (mut remove, mut earlier, mut later) = (false, false, false);
            let last = self.model.rows.len();
            ui.horizontal_wrapped(|ui| {
                ui.add_space(33.);
                ui.spacing_mut().button_padding = vec2(10., 4.);
                ui.spacing_mut().item_spacing = vec2(6., 6.);
                if phone {
                    ui.add_enabled_ui(i != first, |ui| {
                        earlier = order_action(ui, "Move earlier", true);
                    });
                    ui.add_enabled_ui(i + 1 != last, |ui| {
                        later = order_action(ui, "Move later", false);
                    });
                }
                if small(ui, "Import newer copy", tone_ink()) {
                    self.choose(self.model.rows[i].source.is_dir(), Some(i));
                }
                remove = small(ui, "Remove from project", tone_error());
            });
            ui.add_space(8.);
            if earlier {
                self.model.move_to(i, i - 1)?;
                self.focus = (!self.model.library).then_some(i - 1);
            } else if later {
                self.model.move_to(i, i + 1)?;
                self.focus = (!self.model.library).then_some(i + 1);
            }
            if remove {
                self.model.remove(i)?;
                self.focus = None;
                self.picker = None;
                self.note = "Removed from this project. Original files kept.".into();
            }
        }
        Ok(())
    }

    pub fn show(&mut self, ui: &mut Ui, phone: bool, dropped: &[PathBuf]) {
        if let Some(id) = self.restore.take() {
            super::navigation::restore(ui.ctx(), id);
        }
        if self.options.is_some() {
            return self.options_screen(ui, phone);
        }
        ui.spacing_mut().button_padding = vec2(10., 6.);
        ui.spacing_mut().item_spacing = vec2(6., 8.);
        ui.label(RichText::new("Mods").font(bold(options_ui::title_size(phone))));
        if self.bundled_only() {
            return self.bundled_list(ui, phone);
        }
        ui.label(RichText::new(&self.title).color(tone_mut()));
        ui.add_space(16.);
        let switch = self.model.guest == "switch";
        ui.horizontal_wrapped(|ui| {
            if import_action(ui, "+ Import file") {
                self.choose(false, None);
            }
            if (switch || self.model.library) && import_action(ui, "+ Import folder") {
                self.choose(true, None);
            }
        });
        ui.label(
            RichText::new(if self.model.library {
                "C source files or mod folders"
            } else if switch {
                "IPS or PCHTXT files · Atmosphère or Ryujinx folders"
            } else {
                "IPS, UPS or BPS"
            })
            .small()
            .color(tone_mut()),
        );
        if let [path] = dropped {
            self.import(path);
        }
        self.pick(ui);
        if !self.note.is_empty() {
            ui.label(RichText::new(&self.note).small().color(tone_mut()));
        }
        ui.add_space(6.);
        let count = self.model.rows.iter().filter(|r| r.enabled).count() + self.enabled_bundled();
        let line = ui.label(RichText::new("Load order").font(bold(15.))).rect;
        ui.painter().text(
            pos2(ui.max_rect().right(), line.center().y),
            Align2::RIGHT_CENTER,
            format!("{count} enabled · First to last"),
            egui::FontId::proportional(12.),
            tone_mut(),
        );
        ui.scope(|ui| {
            ui.spacing_mut().item_spacing.y = 0.;
            self.bundled_rows(ui, phone);
            for i in 0..self.model.rows.len() {
                if i >= self.model.rows.len() {
                    break;
                }
                if let Err(e) = ui.push_id(i, |ui| self.row(ui, i, phone)).inner {
                    self.note = e.to_string();
                }
            }
        });
        well(ui, |ui| {
            let (heading, detail) = self.summary();
            ui.label(RichText::new(heading).font(bold(15.)));
            let changes = self.changes();
            if !changes.is_empty() {
                ui.label(RichText::new(changes).small().color(tone_mut()));
            }
            ui.label(RichText::new(detail).small().color(tone_mut()));
        });
        ui.add_space(10.);
        if link(ui, "Discard changes", typography::Link::Mods) {
            self.note = self
                .discard()
                .err()
                .map(|e| e.to_string())
                .unwrap_or_default();
        }
    }

    fn discard(&mut self) -> std::io::Result<()> {
        self.model.save(self.live.clone())?;
        if let Some(prior) = &self.prior_order {
            crate::options::restore_order(&self.model.project, prior.sidecar.as_deref())?;
            crate::options::apply_order(&mut self.catalog, &prior.names);
            self.prior_order = None;
        }
        self.focus = None;
        self.bundled_focus = None;
        self.picker = None;
        Ok(())
    }
}
