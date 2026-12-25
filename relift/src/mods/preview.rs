//! Read-only user mod validation, before building or creating an import.
use std::path::{Path, PathBuf};

use relift_switch_formats::{nso::Nso, nup::UpdateSelect};
use serde_json::{Value, json};

use super::user::{self, Loaded};
use crate::{import::BoxError, settings::Settings, ui::Ui};

fn switch_source(
    settings: &Settings,
    source: Option<&Path>,
) -> Result<(Vec<Loaded>, String), BoxError> {
    if let Some(source) = source {
        let nup = crate::info::open_nup(source).ok_or("Cannot open this NUP")?;
        let title = nup.effective_title(UpdateSelect::Newest)?;
        let mut modules = Vec::new();
        for (slot, entry) in title.exefs {
            if matches!(slot.as_str(), "rtld" | "main" | "sdk") || slot.starts_with("subsdk") {
                modules.push(Loaded {
                    name: slot.clone(),
                    slot,
                    nso: Nso::parse(&nup.read(&entry)?)?,
                });
            }
        }
        return Ok((modules, format!("{:016x}", title.program_id)));
    }
    let (modules, npdm) = crate::build::load_slots(&crate::build::import_dir(settings)?)?;
    Ok((
        modules,
        npdm.map(|n| format!("{:016x}", n.program_id))
            .unwrap_or_default(),
    ))
}

fn data_mod(path: &Path, title: &str) -> bool {
    let data = |p: &Path| p.join("romfs").is_dir() || p.join("cheats").is_dir();
    let layer = |p: &Path| {
        data(p)
            || p.read_dir()
                .into_iter()
                .flatten()
                .flatten()
                .any(|e| data(&e.path()))
    };
    layer(path)
        || path
            .join("contents")
            .read_dir()
            .into_iter()
            .flatten()
            .flatten()
            .any(|e| {
                e.file_name().to_string_lossy().eq_ignore_ascii_case(title) && layer(&e.path())
            })
}

fn switch(
    settings: &Settings,
    source: Option<&Path>,
    paths: &[PathBuf],
) -> Result<Vec<Value>, BoxError> {
    let (mut modules, title) = switch_source(settings, source)?;
    let mut rows = Vec::new();
    let mut mods = Vec::new();
    for path in paths {
        let data = data_mod(path, &title);
        let m = user::read_inner(path, &title, data)?;
        let code = !m.replacements.is_empty() || !m.patches.is_empty();
        rows.push(json!({"name": m.name, "code": code, "data": data, "hash": m.hash}));
        if code {
            mods.push(m);
        }
    }
    let applied = user::apply(&mods, &mut modules)?;
    for (i, m) in mods.iter().enumerate() {
        if !applied
            .writes
            .iter()
            .any(|w| w.user_mod == i && !w.ranges.is_empty())
        {
            return Err(format!(
                "{}: no patch matches this build. {}",
                m.name,
                applied.notes.join("; ")
            )
            .into());
        }
    }
    Ok(rows)
}

/// Report ordered build-time and launch-time inputs as JSON.
///
/// # Errors
///
/// A source or mod cannot be read, the patches conflict or a patch does
/// not apply to this version.
pub fn run(
    settings: &Settings,
    guest: &str,
    source: Option<&Path>,
    paths: &[PathBuf],
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let rows = match guest {
        "switch" => switch(settings, source, paths)?,
        other => {
            let Some(rom) = crate::guests::by_key(other).and_then(|g| g.rom_patches) else {
                return Err(format!("User mods are not supported for {guest}").into());
            };
            let path = match source {
                Some(path) => path.to_owned(),
                None => crate::build::import_dir(settings)?.join(rom.file),
            };
            let (_, _, section) =
                super::rom::patched(std::fs::read(path)?, paths, rom.identity, ui, true)?;
            section
                .code
                .into_iter()
                .map(|m| json!({"name": m.name, "code": true, "data": false, "hash": m.hash}))
                .collect()
        }
    };
    println!("{}", serde_json::to_string(&rows)?);
    Ok(())
}
