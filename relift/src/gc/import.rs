//! Import a raw GameCube ISO/GCM without buffering the entire disc.
use std::fs::{self, File};
use std::io::{self, Seek};
use std::path::Path;

use relift_gc_formats::disc;
use relift_progress::{Line, Paint, duration};

use crate::import::{BoxError, import_dir_of, import_dir_value};
use crate::projectfile::{self, DumpId};
use crate::settings::Settings;
use crate::ui::Ui;

/// Probe by signature rather than the extension shared by other consoles.
#[must_use]
pub fn is_disc(path: &Path) -> bool {
    if let Some((h, _)) = crate::guests::header::<32>(path) {
        return disc::is_gamecube(&h) || disc::is_compressed(&h);
    }
    crate::guests::header::<4>(path).is_some_and(|(h, _)| disc::is_compressed(&h))
}

/// Stage the copy beside its destination so re-importing the cached image
/// cannot truncate the source, even through a hard link.
fn copy_disc(mut source: File, out: &Path) -> io::Result<()> {
    source.rewind()?;
    let temp = out.join(format!("disc.iso.{}.part", std::process::id()));
    let mut file = File::create_new(&temp)?;
    let result = io::copy(&mut source, &mut file).and_then(|_| {
        drop(file);
        drop(source);
        fs::rename(&temp, out.join("disc.iso"))
    });
    if result.is_err() {
        let _ = fs::remove_file(temp);
    }
    result
}

/// Import a disc into the project's cache and identify it in `relift.toml`.
///
/// # Errors
/// The disc is unreadable, invalid or mismatched with the project's pin,
/// or the cache or manifest cannot be written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let mut source = File::open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let boot = disc::boot(&mut source).map_err(|e| format!("{}: {e}", path.display()))?;
    let manifest = Path::new(projectfile::FILE);
    let pin = if manifest.try_exists()? {
        projectfile::merged(manifest)?
    } else {
        toml::Table::new()
    };
    projectfile::check_pin(
        &pin,
        "gc",
        &DumpId {
            title_id: &boot.title_id,
            version: u32::from(boot.version),
            modules: &[],
        },
    )?;
    let out = import_dir_of(settings, pin.get("game").and_then(toml::Value::as_table))?;
    fs::create_dir_all(&out)?;
    copy_disc(source, &out)?;
    relift_cache::write_if_changed(&out.join("main.dol"), &boot.dol)?;
    relift_cache::write_if_changed(&out.join("apploader.img"), &boot.apploader)?;
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gc\"\ntitle = {}\ntitle_id = {}\nversion = {}\nimport_dir = {}\n",
        toml::Value::String(boot.title.clone()),
        toml::Value::String(boot.title_id),
        boot.version,
        toml::Value::String(import_dir_value(settings, &out)?),
    );
    let wrote = projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} (GameCube), into {}{}, {}",
        boot.title,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}
