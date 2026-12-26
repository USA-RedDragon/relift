//! Cartridge projects bind an original for one invocation, never an import.

use std::path::{Path, PathBuf};

use crate::import::BoxError;

/// An explicit binding must match the shared recipe, not a local pin override.
pub(crate) fn manifest() -> Result<toml::Table, BoxError> {
    manifest_with_originals(!crate::cli::originals().is_empty())
}

pub(crate) fn manifest_with_originals(bound: bool) -> Result<toml::Table, BoxError> {
    let path = Path::new(crate::projectfile::FILE);
    if !bound {
        return crate::projectfile::merged(path);
    }
    let text = std::fs::read_to_string(path).map_err(|e| format!("relift.toml: {e}"))?;
    Ok(text.parse().map_err(|e| format!("relift.toml: {e}"))?)
}

/// Whether `key` is a 64DD disk slot: `game.disk`, or `game.disk2` and up
/// for the further disks of a title that swaps them.
pub(crate) fn disk_slot(key: &str) -> bool {
    key.strip_prefix("game.disk").is_some_and(|n| {
        n.is_empty()
            || n.parse::<usize>()
                .is_ok_and(|v| v >= 2 && v.to_string() == n)
    })
}

pub(crate) struct Input<'a> {
    pub bytes: Vec<u8>,
    pub source: PathBuf,
    pub selected: bool,
    pin: Option<&'a str>,
}

impl<'a> Input<'a> {
    /// GB alone resolves relative import directories under the cache root.
    pub fn read(game: &'a toml::Value, name: &str, dir: Option<&Path>) -> Result<Self, BoxError> {
        let bindings = crate::cli::originals();
        let disk = game.get("disk_sha256").is_some();
        if let Some(slot) = bindings
            .keys()
            .find(|key| key.as_str() != "game.rom" && !(disk && disk_slot(key)))
        {
            return Err(format!("{slot} is not applicable to a cartridge project").into());
        }
        let selected = bindings.get("game.rom");
        let pin = game
            .get("rom_sha256")
            .map(|v| v.as_str().ok_or("game.rom_sha256 must be a string"))
            .transpose()?;
        if selected.is_some() && pin.is_none() {
            return Err("selecting a local original requires game.rom_sha256".into());
        }
        let (path, source) = if let Some(path) = selected {
            (path.clone(), path.clone())
        } else {
            let dir = dir
                .or_else(|| game.get("import_dir")?.as_str().map(Path::new))
                .ok_or("relift.toml has no game.import_dir")?;
            let source = game
                .get("rom")
                .and_then(toml::Value::as_str)
                .unwrap_or_default();
            (dir.join(name), PathBuf::from(source))
        };
        let bytes = std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        Ok(Self {
            bytes,
            source,
            selected: selected.is_some(),
            pin,
        })
    }

    /// The project's `game.rom_sha256`.
    pub fn pin(&self) -> Option<&'a str> {
        self.pin
    }
}

/// Checks `normalized` against the project's `game.rom_sha256` `pin`; its
/// SHA-256.
pub(crate) fn verify(pin: Option<&str>, normalized: &[u8]) -> Result<[u8; 32], BoxError> {
    let id = relift_switch_formats::sha256(normalized);
    if let Some(pin) = pin
        && !pin.eq_ignore_ascii_case(&relift_stage::hex(&id))
    {
        return Err("cartridge does not match game.rom_sha256".into());
    }
    Ok(id)
}

/// Reject a bad binding before sticky CPU settings or SDK setup touch the cache.
/// The build verifies its own read too, in case the file changes meanwhile.
///
/// # Errors
///
/// The selected cartridge cannot be read or does not match the project.
pub fn preflight(settings: &crate::settings::Settings) -> Result<(), BoxError> {
    if crate::cli::originals().is_empty() {
        return Ok(());
    }
    crate::guests::of_project()?.check_original(settings)
}

#[cfg(test)]
mod tests {
    use super::disk_slot;

    #[test]
    fn disk_slots_are_the_first_disk_and_the_numbered_ones_from_two() {
        assert!(disk_slot("game.disk") && disk_slot("game.disk2") && disk_slot("game.disk12"));
        assert!(!disk_slot("game.disk1") && !disk_slot("game.disk02") && !disk_slot("game.diskx"));
    }
}
