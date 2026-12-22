use crate::{platform::Files, InputError, InputRequirement};
use std::{collections::BTreeMap, path::PathBuf};

pub(crate) type Check = (usize, Result<PathBuf, InputError>);

/// Stop at the first unresolved input. Only report success after checking the
/// entire recipe, including previously picked paths in the caller's namespace.
pub(crate) fn check_originals(
    files: &dyn Files,
    inputs: &mut Vec<InputRequirement>,
    picks: &BTreeMap<String, PathBuf>,
    active: usize,
) -> Check {
    resolve_originals(files, inputs, picks, active, &mut BTreeMap::new())
}

/// Keep the exact paths chosen by this resolver pass, including automatic
/// candidates. Resolving a second time could select a different file.
pub(crate) fn resolve_originals(
    files: &dyn Files,
    inputs: &mut Vec<InputRequirement>,
    picks: &BTreeMap<String, PathBuf>,
    active: usize,
    resolved: &mut BTreeMap<String, PathBuf>,
) -> Check {
    let mut selected = None;
    let mut index = 0;
    while index < inputs.len() {
        let path = picks.get(&inputs[index].key).map(PathBuf::as_path);
        let result = crate::nds_input::resolve_slot(files, inputs, index, path);
        let Ok(path) = &result else {
            return (index, result);
        };
        resolved.insert(inputs[index].key.clone(), path.clone());
        if index == active.min(inputs.len() - 1) {
            selected = Some(result);
        }
        index += 1;
    }
    (
        active.min(inputs.len() - 1),
        selected.expect("active project input"),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::platform::MemFiles;
    use std::path::Path;

    fn original(
        files: &dyn Files,
        project: &Path,
        path: Option<&Path>,
    ) -> Result<Option<PathBuf>, InputError> {
        let mut inputs = crate::project_inputs(files, project)?;
        let Some(input) = inputs.first() else {
            return Ok(None);
        };
        let mut picks = BTreeMap::new();
        if let Some(path) = path {
            picks.insert(input.key.clone(), path.to_owned());
        }
        check_originals(files, &mut inputs, &picks, 0).1.map(Some)
    }

    #[test]
    fn linux_program_pick_determines_whether_to_ask_for_modules() {
        let files = MemFiles::default();
        let project = Path::new("p");
        files
            .write(
                &project.join("relift.toml"),
                b"[game]\nguest='linux'\nprogram='/tool'\nimport_dir='cache'",
            )
            .unwrap();
        let mut inputs = crate::project_inputs(&files, project).unwrap();
        let program = PathBuf::from("picked/tool");
        let mut picks = BTreeMap::from([("game.program".into(), program.clone())]);
        // AArch64 ELF64 with one PT_LOAD and an optional PT_INTERP.
        let mut elf = [0u8; 192];
        elf[..6].copy_from_slice(b"\x7fELF\x02\x01");
        elf[16] = 2;
        elf[18] = 183;
        elf[32] = 64;
        elf[54] = 56;
        elf[56] = 1;
        elf[64] = 1;
        elf[96] = 192;
        elf[104] = 192;
        files.write(&program, &elf).unwrap();
        assert_eq!(
            check_originals(&files, &mut inputs, &picks, 0).1.unwrap(),
            program
        );
        assert_eq!(inputs.len(), 1);
        elf[56] = 2;
        elf[120] = 3;
        elf[128] = 176;
        elf[152] = 4;
        elf[176..180].copy_from_slice(b"/ld\0");
        files.write(&program, &elf).unwrap();
        assert!(matches!(
            check_originals(&files, &mut inputs, &picks, 0),
            (1, Err(InputError::Missing(_)))
        ));
        assert_eq!(inputs[1].key, "game.import_dir");
        assert_eq!(inputs[1].kind, crate::InputKind::Directory);
        assert_eq!(inputs[1].candidates, [project.join("cache")]);
        let dir = PathBuf::from("picked/modules");
        picks.insert("game.import_dir".into(), dir.clone());
        files
            .write(&dir.join("modules.toml"), b"wrapped=[]")
            .unwrap();
        assert!(check_originals(&files, &mut inputs, &picks, 1).1.is_err());
        files
            .write(&dir.join("program"), b"another program")
            .unwrap();
        assert!(matches!(
            check_originals(&files, &mut inputs, &picks, 1),
            (1, Err(InputError::Mismatch))
        ));
        files.write(&dir.join("program"), &elf).unwrap();
        assert_eq!(
            check_originals(&files, &mut inputs, &picks, 1).1.unwrap(),
            dir
        );
        assert_eq!(inputs.len(), 2);
    }

    #[test]
    fn only_the_matching_original_can_replace_a_missing_import() {
        use relift_nds_formats::checksum::{hex, sha256};
        let files = MemFiles::default();
        let dir = Path::new("shared");
        let manifest = dir.join("relift.toml");
        let local = dir.join("images/game.nds");
        let picked = Path::new("uploads/game.nds");
        let pin = hex(&sha256(b"correct")).to_ascii_uppercase();
        let recipe = format!("[game]\nguest='nds'\nrom='images/game.nds'\nrom_sha256='{pin}'\n");
        files.write(&manifest, recipe.as_bytes()).unwrap();
        assert!(matches!(
            original(&files, dir, None),
            Err(InputError::Missing(_))
        ));
        files.write(&local, b"correct").unwrap();
        assert_eq!(original(&files, dir, None).unwrap(), Some(local));
        files.write(picked, b"different").unwrap();
        assert!(matches!(
            original(&files, &manifest, Some(picked)),
            Err(InputError::Mismatch)
        ));
        files.write(picked, b"correct").unwrap();
        assert_eq!(
            original(&files, &manifest, Some(picked)).unwrap(),
            Some(picked.to_owned())
        );
        assert_eq!(files.read(&manifest).unwrap(), recipe.as_bytes());
    }

    #[test]
    fn legacy_import_does_not_authorize_an_unpinned_replacement() {
        let files = MemFiles::default();
        let manifest = Path::new("shared/relift.toml");
        let picked = Path::new("uploads/game.nds");
        files.write(manifest, b"[game]\nguest='nds'\n").unwrap();
        assert_eq!(original(&files, manifest, None).unwrap(), None);
        assert!(crate::resolve_nds_input(&files, manifest, Some(picked)).is_err());
    }

    #[test]
    fn missing_recipe_is_not_a_missing_cartridge() {
        let files = MemFiles::default();
        let dir = Path::new("shared");
        assert!(matches!(
            original(&files, dir, None),
            Err(InputError::Read(_))
        ));
        files.write(&dir.join("relift.toml"), b"[game").unwrap();
        assert!(matches!(
            original(&files, dir, None),
            Err(InputError::Invalid(_))
        ));
    }

    #[test]
    fn invalid_pin_cannot_be_fixed_by_picking_another_file() {
        let files = MemFiles::default();
        let manifest = Path::new("shared/relift.toml");
        let recipe = b"[game]\nguest='nds'\nrom_sha256='oops'\n";
        files.write(manifest, recipe).unwrap();
        assert!(matches!(
            original(&files, manifest, None),
            Err(InputError::Invalid(_))
        ));
        assert_eq!(files.read(manifest).unwrap(), recipe);
    }
}
