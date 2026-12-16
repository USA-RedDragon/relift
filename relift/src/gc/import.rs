//! Cache the logical GameCube ISO without buffering the entire disc.
use std::fs;
use std::io::{self, Read, Seek, Write};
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
    disc::is_disc(path)
}

/// Stream the logical disc through the cache so an unchanged image keeps its mtime.
fn copy_disc(mut source: impl Read + Seek, out: &Path) -> io::Result<()> {
    source.rewind()?;
    let mut file = relift_cache::StreamWriter::new(&out.join("disc.iso"))?;
    let mut buf = vec![0; 1 << 16];
    loop {
        let n = source.read(&mut buf)?;
        if n == 0 {
            break;
        }
        file.write_all(&buf[..n])?;
    }
    file.finish()?;
    Ok(())
}

/// Import a disc into the project's cache and identify it in `relift.toml`.
///
/// # Errors
/// The disc is unreadable, invalid or mismatched with the project's pin,
/// or the cache or manifest cannot be written.
pub fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let mut source = disc::open(path).map_err(|e| format!("{}: {e}", path.display()))?;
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
    let model = if boot.wii { "model = \"wii\"\n" } else { "" };
    let console = if boot.wii { "Wii" } else { "GameCube" };
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gc\"\n{model}title = {}\ntitle_id = {}\nversion = {}\nimport_dir = {}\n",
        toml::Value::String(boot.title.clone()),
        toml::Value::String(boot.title_id),
        boot.version,
        toml::Value::String(import_dir_value(settings, &out)?),
    );
    let wrote = projectfile::write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({console}), into {}{}, {}",
        boot.title,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}
