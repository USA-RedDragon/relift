//! User-local installation of the running type 2 AppImage, never its extracted executable.
use crate::downloads::sha256_of;
use crate::ui::{Navigate, Register};
use std::{
    fs,
    io::{self, Read, Write},
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
};

const NAME: &str = "relift-launcher.AppImage";
const ICON: &[u8] = include_bytes!("../../../assets/dev.relift.Launcher.svg");

#[derive(serde::Serialize, serde::Deserialize)]
struct Receipt {
    path: PathBuf,
    digest: String,
}

pub(in crate::ui) struct AppImage {
    source: PathBuf,
    folder: String,
    entry: PathBuf,
    icon: PathBuf,
    record: PathBuf,
    installed: Option<PathBuf>,
    pub(in crate::ui) confirming: bool,
    message: String,
}

/// Keep uninstall's ownership proof in sync with successful replacements.
pub(in crate::ui) fn update_receipt(
    record: &Path,
    target: &Path,
    old: &str,
    new: &str,
    install: impl FnOnce() -> io::Result<()>,
) -> io::Result<()> {
    if !record.try_exists()? {
        return install();
    }
    let previous = fs::read(record)?;
    let mut receipt: Receipt = serde_json::from_slice(&previous)?;
    if receipt.path != target {
        return install();
    }
    if receipt.digest != old {
        return Err(io::Error::other(
            "The installed copy changed outside relift. Choose a new installation folder.",
        ));
    }
    receipt.digest = new.into();
    relift_cache::write_if_changed(record, &serde_json::to_vec(&receipt)?)?;
    if let Err(e) = install() {
        relift_cache::write_if_changed(record, &previous)?;
        return Err(e);
    }
    Ok(())
}

fn desktop(target: &Path) -> io::Result<String> {
    let path = target
        .to_str()
        .filter(|s| {
            !s.chars()
                .any(|c| c.is_control() || matches!(c, '"' | '`' | '$' | '\\' | '%' | '='))
        })
        .ok_or_else(|| {
            io::Error::other("Choose a simpler folder name without special characters.")
        })?;
    Ok(format!("[Desktop Entry]\nType=Application\nName=relift\nExec=\"{path}\"\nIcon=dev.relift.Launcher\nTerminal=false\nCategories=Game;\n"))
}

fn create(path: &Path, mut reader: impl Read, mode: u32) -> io::Result<()> {
    let parent = path
        .parent()
        .ok_or_else(|| io::Error::other("Missing parent folder"))?;
    fs::create_dir_all(parent)?;
    let staging = tempfile::tempdir_in(parent)?;
    let temp = staging.path().join("file");
    let mut out = relift_cache::StreamWriter::new(&temp)?;
    let mut buffer = vec![0; 64 * 1024];
    loop {
        let n = reader.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        out.write_all(&buffer[..n])?;
    }
    out.finish()?;
    fs::set_permissions(&temp, fs::Permissions::from_mode(mode))?;
    fs::hard_link(temp, path)
        .map_err(|e| io::Error::new(e.kind(), format!("{}: {e}", path.display())))?;
    Ok(())
}

impl AppImage {
    pub(in crate::ui) fn running() -> Option<Self> {
        let absolute = |name| {
            std::env::var_os(name)
                .map(PathBuf::from)
                .filter(|p| p.is_absolute())
        };
        let home = absolute("HOME")?;
        let data = absolute("XDG_DATA_HOME").unwrap_or_else(|| home.join(".local/share"));
        let appdir = absolute("APPDIR")?.canonicalize().ok()?;
        if !std::env::current_exe().ok()?.starts_with(appdir) {
            return None;
        }
        Self::new(absolute("APPIMAGE")?, home, data)
    }

    fn new(source: PathBuf, home: PathBuf, data: PathBuf) -> Option<Self> {
        let mut header = [0; 11];
        fs::File::open(&source).ok()?.read_exact(&mut header).ok()?;
        if !header.starts_with(b"\x7fELF") || &header[8..] != b"AI\x02" {
            return None;
        }
        let record = data.join("relift/launcher-install.json");
        let installed = fs::read(&record)
            .ok()
            .and_then(|b| serde_json::from_slice::<Receipt>(&b).ok())
            .map(|r| r.path);
        Some(Self {
            source,
            folder: home.join("Applications").to_str()?.into(),
            entry: data.join("applications/dev.relift.Launcher.desktop"),
            icon: data.join("icons/hicolor/scalable/apps/dev.relift.Launcher.svg"),
            record,
            installed,
            confirming: false,
            message: String::new(),
        })
    }

    fn install(&self, folder: &Path) -> io::Result<PathBuf> {
        if !folder.is_absolute() {
            return Err(io::Error::other("Enter an absolute folder path."));
        }
        let path = folder.join(NAME);
        let entry = desktop(&path)?;
        let mut created = Vec::new();
        let result = (|| {
            create(&path, fs::File::open(&self.source)?, 0o755)?;
            created.push(&path);
            create(&self.icon, ICON, 0o644)?;
            created.push(&self.icon);
            let receipt = serde_json::to_vec(&Receipt {
                path: path.clone(),
                digest: sha256_of(&path)?,
            })?;
            create(&self.record, &receipt[..], 0o600)?;
            created.push(&self.record);
            create(&self.entry, entry.as_bytes(), 0o644)
        })();
        if let Err(e) = result {
            for file in created.into_iter().rev() {
                let _ = fs::remove_file(file);
            }
            return Err(e);
        }
        Ok(path)
    }

    fn uninstall(&self) -> io::Result<()> {
        let receipt: Receipt = serde_json::from_slice(&fs::read(&self.record)?)?;
        let path = receipt.path;
        let mut files = Vec::new();
        for file in [&path, &self.icon, &self.entry] {
            match file.symlink_metadata() {
                Ok(m) if m.is_file() => files.push(file),
                Ok(_) => return Err(io::Error::other("Expected a regular file.")),
                Err(e) if e.kind() == io::ErrorKind::NotFound => {}
                Err(e) => return Err(e),
            }
        }
        if !path.is_absolute()
            || path.file_name() != Some(NAME.as_ref())
            || self.installed.as_ref() != Some(&path)
            || (files.contains(&&path) && sha256_of(&path)? != receipt.digest)
            || (files.contains(&&self.icon) && fs::read(&self.icon)? != ICON)
            || (files.contains(&&self.entry) && fs::read_to_string(&self.entry)? != desktop(&path)?)
        {
            return Err(io::Error::other(
                "Installed files have changed. No files removed.",
            ));
        }
        files.push(&self.record);
        for file in files {
            fs::remove_file(file)?;
        }
        Ok(())
    }
}

impl AppImage {
    pub(in crate::ui) fn portable(&mut self, ui: &mut egui::Ui) {
        if self.installed.is_some() || !self.source.is_file() {
            return;
        }
        egui::Frame::new()
            .fill(crate::ui::source_view::tone_bg())
            .corner_radius(9)
            .inner_margin(16)
            .show(ui, |ui| {
                ui.set_min_width(ui.available_width());
                ui.label(egui::RichText::new("Running from a download").font(crate::ui::bold(15.)));
                ui.label(
                    egui::RichText::new(
                        "Install this launcher for your account. No build tools will be installed.",
                    )
                    .color(crate::ui::tone_mut())
                    .size(14.),
                );
                if ui.button("Install launcher").nav().clicked() {
                    match self.install(Path::new(&self.folder)) {
                        Ok(path) => {
                            self.installed = Some(path);
                            self.message.clear();
                        }
                        Err(e) => self.message = e.to_string(),
                    }
                }
                if !self.message.is_empty() {
                    ui.label(&self.message);
                }
            });
    }
    pub(in crate::ui) fn show(&mut self, ui: &mut egui::Ui) {
        use crate::ui::{
            bold,
            components_view::outlined,
            queue_view::{confirm_modal, Choice},
            tone_accent, tone_mut, tone_paper,
        };
        use egui::RichText;
        ui.label(RichText::new("Launcher").font(bold(16.)));
        if let Some(target) = &self.installed {
            ui.label(
                RichText::new(format!("Installed in {}", target.display()))
                    .size(13.)
                    .color(tone_mut()),
            );
            let ask = ui
                .add_sized([176., 44.], outlined("Uninstall launcher"))
                .nav()
                .clicked();
            self.confirming |= ask;
            if self.confirming {
                let width = (ui.available_width() - 48.).min(416.);
                let body = "Remove the installed AppImage, icon and menu entry. Your projects and components will stay on this device.";
                match confirm_modal(
                    ui,
                    egui::Id::unique("remove-launcher"),
                    width,
                    ask,
                    "Uninstall launcher?",
                    body,
                    ["Keep", "Uninstall"],
                ) {
                    Choice::Open => {}
                    Choice::Keep => self.confirming = false,
                    Choice::Stop => {
                        self.confirming = false;
                        match self.uninstall() {
                            Ok(()) => {
                                self.installed = None;
                                self.message = "Launcher uninstalled.".into();
                            }
                            Err(e) => self.message = e.to_string(),
                        }
                    }
                }
            }
        } else if self.source.is_file() {
            ui.label(
                RichText::new(
                    "Copy this AppImage to a folder and add it to your applications menu.",
                )
                .size(13.)
                .color(tone_mut()),
            );
            ui.add_sized(
                [ui.available_width(), 44.],
                egui::TextEdit::singleline(&mut self.folder).hint_text("Installation folder"),
            )
            .nav_field("Installation folder", &mut self.folder);
            if ui
                .add_sized(
                    [166., 44.],
                    egui::Button::new(
                        RichText::new("Install launcher")
                            .color(tone_paper())
                            .font(bold(14.)),
                    )
                    .fill(tone_accent()),
                )
                .nav()
                .clicked()
            {
                match self.install(Path::new(&self.folder)) {
                    Ok(path) => {
                        self.installed = Some(path);
                        self.message.clear();
                    }
                    Err(e) => self.message = e.to_string(),
                }
            }
        }
        if !self.message.is_empty() {
            ui.label(&self.message);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const IMAGE: &[u8] = b"\x7fELF\x02\x01\x01\0AI\x02test";
    fn fixture(root: &Path) -> AppImage {
        let image = root.join("download");
        crate::fixture_file(&image, IMAGE).unwrap();
        AppImage::new(image, root.into(), root.join("data")).unwrap()
    }
    #[test]
    fn downloaded_launcher_can_be_installed_from_updates() {
        let tmp = tempfile::tempdir().unwrap();
        let mut launcher = crate::ui::Launcher::default();
        let app = fixture(tmp.path());
        let record = app.record.clone();
        launcher.appimage = Some(app);
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            launcher.release_settings(ui, false)
        });
        for label in ["Running from a download", "Install launcher"] {
            assert!(
                out.shapes
                    .iter()
                    .any(|s| matches!(&s.shape,egui::Shape::Text(t) if t.galley.text()==label)),
                "{label}"
            );
        }
        assert!(!record.exists());
    }
    #[test]
    fn refuse_an_existing_entry_and_leave_no_partial_install() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let app = fixture(root);
        fs::create_dir_all(app.entry.parent().unwrap()).unwrap();
        crate::fixture_file(&app.entry, b"user entry").unwrap();
        let folder = root.join("other");
        assert!(app.install(&folder).is_err());
        assert_eq!(fs::read(&app.entry).unwrap(), b"user entry");
        assert!(!folder.join(NAME).exists() && !app.record.exists() && !app.icon.exists());
    }
    #[test]
    fn refuse_a_changed_image_and_leave_the_menu_intact() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let mut app = fixture(root);
        let target = app.install(&root.join("Apps")).unwrap();
        app.installed = Some(target.clone());
        crate::fixture_file(&target, b"user file").unwrap();
        assert!(app.uninstall().is_err());
        assert_eq!(fs::read(&target).unwrap(), b"user file");
        assert!(app.entry.is_file() && app.icon.is_file() && app.record.is_file());
    }
    #[test]
    fn receipt_follows_only_a_successful_upgrade_of_our_copy() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let mut app = fixture(root);
        let target = app.install(&root.join("Apps")).unwrap();
        app.installed = Some(target.clone());
        let old = sha256_of(&target).unwrap();
        let next = crate::fixture_file(root.join("update"), b"new");
        next.unwrap();
        let hash = sha256_of(&root.join("update")).unwrap();
        assert!(update_receipt(&app.record, &target, &hash, &old, || Ok(())).is_err());
        assert!(
            update_receipt(&app.record, &target, &old, &hash, || Err(io::Error::other(
                "startup failed"
            )))
            .is_err()
        );
        assert_eq!(
            serde_json::from_slice::<Receipt>(&fs::read(&app.record).unwrap())
                .unwrap()
                .digest,
            old
        );
        update_receipt(&app.record, &target, &old, &hash, || {
            relift_cache::write_if_changed(&target, b"new")?;
            Ok(())
        })
        .unwrap();
        app.uninstall().unwrap();
        assert!(!target.exists());
    }
    #[test]
    fn a_missing_installed_image_can_still_be_unregistered() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let mut app = fixture(root);
        let target = app.install(&root.join("Apps")).unwrap();
        fs::remove_file(&target).unwrap();
        app.installed = Some(target);
        app.uninstall().unwrap();
        assert!(!app.entry.exists() && !app.icon.exists() && !app.record.exists());
    }
    #[test]
    fn install_and_remove_use_the_recorded_folder_and_keep_the_download() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let image = root.join("download");
        let folder = root.join("My apps");
        crate::fixture_file(&image, IMAGE).unwrap();
        let app = AppImage::new(image.clone(), root.into(), root.join("share")).unwrap();
        assert_eq!(app.folder, root.join("Applications").to_str().unwrap());
        app.install(&folder).unwrap();
        let target = folder.join(NAME);
        assert_eq!(fs::read(&target).unwrap(), IMAGE);
        assert_eq!(
            target.metadata().unwrap().permissions().mode() & 0o777,
            0o755
        );
        assert!(fs::read_to_string(&app.entry)
            .unwrap()
            .contains(&format!("Exec=\"{}\"", target.display())));
        assert_eq!(fs::read(&app.icon).unwrap(), ICON);
        let restarted = AppImage::new(target.clone(), root.into(), root.join("share")).unwrap();
        assert_eq!(restarted.installed.as_deref(), Some(target.as_path()));
        restarted.uninstall().unwrap();
        assert!(
            !target.exists() && !app.entry.exists() && !app.icon.exists() && !app.record.exists()
        );
        assert_eq!(fs::read(&image).unwrap(), IMAGE);
    }
}
