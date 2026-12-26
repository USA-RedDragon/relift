//! Bundled hook mods for the guests besides the Switch: the `[[mods.bundled]]`
//! of a project's `relift.toml` whose `source` holds C hooks
//! (`relift/mod.h`), for code of any CPU relift lifts ([`HookCpu`]).
//!
//! A guest build reads them with [`GuestMods::read`], asks
//! [`GuestMods::hooks_of`] for the hooks of each function it emits (the
//! emitter's [`relift_emit::Options::hooks`]), checks with
//! [`GuestMods::check_placed`] that every hook landed in lifted code, and
//! compiles the units [`GuestMods::write_units`] writes. Each mod is the bool
//! setting `mod.<name>`; a hook whose mod is off returns at once, so one
//! build carries every mod.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use super::bundled::{self, Bundled};
use super::cpus::HookCpu;
use super::hooks::{self, Kind};
use crate::import::BoxError;

/// The bundled hook mods of a guest project.
#[derive(Debug)]
pub struct GuestMods {
    /// The mods, in declared order.
    pub bundled: Vec<Bundled>,
    cpu: HookCpu,
    placed: Mutex<BTreeSet<(usize, usize)>>,
}

impl GuestMods {
    /// No mods.
    #[must_use]
    pub fn none(cpu: HookCpu) -> GuestMods {
        GuestMods {
            bundled: Vec::new(),
            cpu,
            placed: Mutex::new(BTreeSet::new()),
        }
    }

    /// Reads the bundled mods of `game` (the parsed `relift.toml` of the
    /// project in `dir`) for code of `cpu`, whose hooks and `RL_ADDR` name
    /// the modules `modules`.
    ///
    /// # Errors
    ///
    /// A mod is malformed (see [`bundled::read`]), has a `patch` (bundled
    /// patches are the Switch's exefs patches; a ROM hack goes through
    /// `relift build --mods`), or names a module the game does not have.
    pub fn read(
        game: &toml::Table,
        dir: &Path,
        cpu: HookCpu,
        modules: &[&str],
    ) -> Result<GuestMods, BoxError> {
        let bundled = bundled::read_for(game, dir, "", &cpu)?;
        let mut errors = Vec::new();
        for b in &bundled {
            if !b.patches.is_empty() {
                errors.push(format!(
                    "mods.bundled {}: a bundled patch is for Switch games; for {} code write the change as hooks in a source = \"<file>.c\", or apply a ROM hack with relift build --mods",
                    b.name, cpu.label
                ));
            }
            for s in b.units() {
                let named = s
                    .scanned
                    .hooks
                    .iter()
                    .map(|h| (h.module.as_str(), h.line, h.kind.macro_name()))
                    .chain(
                        s.scanned
                            .addrs
                            .iter()
                            .map(|a| (a.module.as_str(), a.line, "RL_ADDR")),
                    );
                for (m, line, mac) in named {
                    if !modules.contains(&m) {
                        errors.push(format!(
                        "mods.bundled {}: {}:{line}: {mac} names module {m}, which this game does not have (it has {})",
                        b.name,
                        s.file,
                        modules.join(", ")
                    ));
                    }
                }
            }
        }
        if !errors.is_empty() {
            return Err(errors.join("\n").into());
        }
        Ok(GuestMods {
            bundled,
            cpu,
            placed: Mutex::new(BTreeSet::new()),
        })
    }

    /// Whether there are no hooks.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.bundled.iter().all(|b| b.source.is_none())
    }

    /// The emitter's hooks of the function at `entry`, whose instructions
    /// are `insts` (address, whether the instruction returns from the
    /// function), by instruction. `addr` gives the guest address of a
    /// module offset as this function's code sees it, `None` when the offset
    /// is not in code the function can hold (another bank, another overlay).
    /// A hook lands in every function that holds its instruction.
    pub fn hooks_of(
        &self,
        entry: u64,
        insts: &[(u64, bool)],
        addr: &dyn Fn(&str, u64) -> Option<u64>,
    ) -> BTreeMap<u64, Vec<relift_emit::Hook>> {
        let mut out: BTreeMap<u64, Vec<relift_emit::Hook>> = BTreeMap::new();
        let mut placed = Vec::new();
        for (k, b) in self.bundled.iter().enumerate() {
            let Some(s) = &b.source else { continue };
            for (j, h) in s.scanned.hooks.iter().enumerate() {
                let Some(a) = addr(&h.module, h.offset) else {
                    continue;
                };
                let hook = |may_return| relift_emit::Hook {
                    name: h.symbol(k),
                    may_return,
                };
                let at: Vec<(u64, bool)> = match h.kind {
                    Kind::At => insts
                        .iter()
                        .filter(|(pc, _)| *pc == a)
                        .map(|&(pc, _)| (pc, false))
                        .collect(),
                    Kind::Entry if a == entry => vec![(entry, true)],
                    Kind::Return if a == entry => insts
                        .iter()
                        .filter(|(_, ret)| *ret)
                        .map(|&(pc, _)| (pc, false))
                        .collect(),
                    _ => Vec::new(),
                };
                if !at.is_empty() {
                    placed.push((k, j));
                }
                for (pc, may_return) in at {
                    out.entry(pc).or_default().push(hook(may_return));
                }
            }
        }
        if let Ok(mut p) = self.placed.lock() {
            p.extend(placed);
        }
        out
    }

    /// Checks that every hook landed in a function [`GuestMods::hooks_of`]
    /// was asked about.
    ///
    /// # Errors
    ///
    /// One `file:line` message per hook that did not.
    pub fn check_placed(&self) -> Result<(), BoxError> {
        let placed = self.placed.lock().map(|p| p.clone()).unwrap_or_default();
        let mut errors = Vec::new();
        for (k, b) in self.bundled.iter().enumerate() {
            let Some(s) = &b.source else { continue };
            for (j, h) in s.scanned.hooks.iter().enumerate() {
                if placed.contains(&(k, j)) {
                    continue;
                }
                errors.push(format!(
                    "mods.bundled {}: {}:{}: {} at {}+{:#x} {}",
                    b.name,
                    s.file,
                    h.line,
                    h.kind.macro_name(),
                    h.module,
                    h.offset,
                    match h.kind {
                        Kind::At =>
                            "is not the start of an instruction of a function the analysis found",
                        Kind::Entry => "is not the entry of a function the analysis found",
                        Kind::Return =>
                            "is not the entry of a function the analysis found with a return",
                    }
                ));
            }
        }
        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors.join("\n").into())
        }
    }

    /// Writes the C unit of each mod's source into `dir`: the module load
    /// addresses `bases` (name, address) for `RL_ADDR`, write marks when
    /// the guest keeps them, and the shared runtime's mod index.
    /// Returns the files.
    ///
    /// # Errors
    ///
    /// A file cannot be written.
    pub fn write_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError> {
        let mut out = Vec::new();
        for (k, b) in self.bundled.iter().enumerate() {
            for (index, s) in b.units().enumerate() {
                std::fs::create_dir_all(dir)?;
                let path = dir.join(b.unit_name(index));
                let text = hooks::unit_c(
                    k,
                    self.cpu.header,
                    write_marks,
                    bases,
                    &s.file,
                    &s.scanned.c,
                );
                relift_cache::write_if_changed(&path, text.as_bytes())?;
                out.push(path);
            }
        }
        Ok(out)
    }

    /// C for the shared runtime's bundled-mod table. Guests without hooks
    /// do not need a table; hook-only tables have no guest-memory writes.
    #[must_use]
    pub fn table_c(&self, bases: &[(String, u64)]) -> Option<String> {
        (!self.is_empty()).then(|| {
            bundled::mods_c(
                &[],
                &self.bundled,
                &vec![Vec::new(); self.bundled.len()],
                bases,
            )
        })
    }

    /// Writes the hooks and their shared bundled-mod table as program inputs.
    ///
    /// # Errors
    ///
    /// A file cannot be written.
    pub fn write_program_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError> {
        // Consumers that enumerate generated C must not pick up a removed
        // mod or helper. Prune before writing, including case-only renames.
        let sources = dir.join("mods");
        if sources.is_symlink() {
            return Err(format!("{} must not be a symlink", sources.display()).into());
        }
        if sources.is_dir() {
            let mut keep = BTreeSet::new();
            for b in &self.bundled {
                for (i, _) in b.units().enumerate() {
                    keep.insert(sources.join(b.unit_name(i)));
                }
            }
            for entry in std::fs::read_dir(&sources)? {
                let entry = entry?;
                let file = entry.path();
                let name = entry.file_name();
                let name = name.to_string_lossy();
                if (name.starts_with("hooks_") || name.starts_with("mod_helper_"))
                    && name.ends_with(".c")
                    && !keep.contains(&file)
                {
                    std::fs::remove_file(file)?;
                }
            }
        }
        let path = dir.join("hook_mods.c");
        let Some(table) = self.table_c(bases) else {
            if path.try_exists()? {
                std::fs::remove_file(path)?;
            }
            return Ok(Vec::new());
        };
        let mut units = self.write_units(&sources, bases, write_marks)?;
        relift_cache::write_if_changed(&path, table.as_bytes())?;
        units.push(path);
        Ok(units)
    }

    /// The mods' bool settings (`mod.<name>`).
    #[must_use]
    pub fn settings(&self) -> Vec<relift_info::Setting> {
        super::info_section(&[], &self.bundled).1
    }

    /// C that declares the mods' settings for a guest whose game settings
    /// do not hold them: each `mod.<name>`, also read from the environment
    /// variable `RELIFT_MOD_<NAME>` (for a guest whose program takes no
    /// `--relift-set`, such as a Linux program).
    #[must_use]
    pub fn settings_c(&self) -> String {
        let mut s = String::from(
            "#include <relift/settings.h>\n\nstatic const rl_setting_def rl_mod_settings[] = {\n",
        );
        for b in &self.bundled {
            s.push_str(&format!(
                "    {{ .key = {:?}, .type = RL_SETTING_BOOL, .label = {:?}, .description = {:?}, .env = \"RELIFT_MOD_{}\", .def_int = {} }},\n",
                b.key(),
                b.label,
                b.description,
                b.name.to_ascii_uppercase(),
                u8::from(b.default)
            ));
        }
        if self.bundled.is_empty() {
            s.push_str("    { .key = \"\" },\n");
        }
        s.push_str(&format!(
            "}};\n\n__attribute__((constructor)) static void rl_mod_declare_settings(void)\n{{\n    rl_settings_declare(rl_mod_settings, {});\n}}\n",
            self.bundled.len()
        ));
        s
    }

    /// The bundled half of the self-description's `mods` section.
    #[must_use]
    pub fn bundled_keys(&self) -> Vec<String> {
        self.bundled.iter().map(Bundled::key).collect()
    }

    /// Checks the settings reads of the mods' sources against the game's
    /// settings, as an override's are checked.
    ///
    /// # Errors
    ///
    /// Every misspelled, undeclared or mistyped key, each `file:line`.
    pub fn check_settings(&self, settings: &[relift_info::Setting]) -> Result<(), BoxError> {
        let errors: Vec<String> = self
            .bundled
            .iter()
            .flat_map(|b| b.units().map(move |s| (b, s)))
            .flat_map(|(b, s)| {
                crate::game_settings::check_source(&s.file, &s.text, settings)
                    .into_iter()
                    .map(move |e| format!("mods.bundled {}: {e}", b.name))
            })
            .collect();
        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors.join("\n").into())
        }
    }
}

impl relift_stage::HookMods for GuestMods {
    fn is_empty(&self) -> bool {
        GuestMods::is_empty(self)
    }

    fn hooks_of(
        &self,
        entry: u64,
        insts: &[(u64, bool)],
        addr: &dyn Fn(&str, u64) -> Option<u64>,
    ) -> BTreeMap<u64, Vec<relift_emit::Hook>> {
        GuestMods::hooks_of(self, entry, insts, addr)
    }

    fn check_placed(&self) -> Result<(), BoxError> {
        GuestMods::check_placed(self)
    }

    fn settings(&self) -> Vec<relift_info::Setting> {
        GuestMods::settings(self)
    }

    fn check_settings(&self, settings: &[relift_info::Setting]) -> Result<(), BoxError> {
        GuestMods::check_settings(self, settings)
    }

    fn write_program_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError> {
        GuestMods::write_program_units(self, dir, bases, write_marks)
    }

    fn table_c(&self, bases: &[(String, u64)]) -> Option<String> {
        GuestMods::table_c(self, bases)
    }

    fn write_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError> {
        GuestMods::write_units(self, dir, bases, write_marks)
    }

    fn settings_c(&self) -> String {
        GuestMods::settings_c(self)
    }

    fn bundled_keys(&self) -> Vec<String> {
        GuestMods::bundled_keys(self)
    }
}

/// [`GuestMods::read`] of the `relift.toml` in the working directory.
///
/// # Errors
///
/// As [`GuestMods::read`], or the file does not parse.
pub fn read_project(cpu: HookCpu, modules: &[&str]) -> Result<GuestMods, BoxError> {
    let game = crate::projectfile::merged(Path::new("relift.toml"))?;
    GuestMods::read(&game, Path::new("."), cpu, modules)
}

#[cfg(test)]
mod tests {
    use super::super::cpus;
    use super::*;

    fn game(dir: &Path, name: &str, src: &str) -> toml::Table {
        std::fs::create_dir_all(dir.join("mods")).expect("dir");
        relift_cache::write_if_changed(&dir.join(format!("mods/{name}.c")), src.as_bytes())
            .expect("write");
        format!("[[mods.bundled]]\nname = \"{name}\"\nsource = \"mods/{name}.c\"\n")
            .parse()
            .expect("toml")
    }

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("relift-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        d
    }

    #[test]
    fn hooks_land_at_their_instruction_entry_and_returns() {
        let d = scratch("guest-mods-place");
        let g = game(
            &d,
            "m",
            "RL_HOOK(rom, 0x152, RL_REG(a, uint8_t, a)) { a = 1; }\nRL_HOOK_ENTRY(rom, 0x150) { rl_return(); }\nRL_HOOK_RETURN(rom, 0x150) { }\nRL_HOOK(rom, 0x4002) { }\n",
        );
        let m = GuestMods::read(&g, &d, cpus::SM83, &["rom"]).expect("reads");
        let insts = [(0x150, false), (0x152, false), (0x154, true), (0x156, true)];
        let h = m.hooks_of(0x150, &insts, &|_, off| (off < 0x4000).then_some(off));
        assert_eq!(h[&0x150][0].name, "rl_hook_0_entry_rom_0x150");
        assert!(h[&0x150][0].may_return);
        assert_eq!(h[&0x152][0].name, "rl_hook_0_at_rom_0x152");
        assert_eq!(h[&0x154][0].name, "rl_hook_0_return_rom_0x150");
        assert_eq!(h[&0x156].len(), 1);
        let e = m.check_placed().expect_err("0x4002 is in no function");
        assert!(
            e.to_string()
                .contains("mods/m.c:4: RL_HOOK at rom+0x4002 is not the start of an instruction"),
            "{e}"
        );
        let banked = [(0x4002, false)];
        let h = m.hooks_of(0x4000, &banked, &|_, off| {
            (off >= 0x4000).then_some(0x4000 + off % 0x4000)
        });
        assert_eq!(h[&0x4002][0].name, "rl_hook_0_at_rom_0x4002");
        m.check_placed().expect("every hook placed");
    }

    #[test]
    fn unknown_modules_patches_and_foreign_registers_are_refused() {
        let d = scratch("guest-mods-refuse");
        let g = game(&d, "m", "RL_HOOK(arm9, 0x10) { }\n");
        let e = GuestMods::read(&g, &d, cpus::SM83, &["rom"]).expect_err("module");
        assert!(
            e.to_string().contains(
                "mods/m.c:1: RL_HOOK names module arm9, which this game does not have (it has rom)"
            ),
            "{e}"
        );
        let g = game(&d, "m", "RL_HOOK(rom, 0x10, RL_REG(x0, int, v)) { }\n");
        let e = GuestMods::read(&g, &d, cpus::SM83, &["rom"]).expect_err("register");
        assert!(
            e.to_string().contains("\"x0\" is not a register of SM83"),
            "{e}"
        );
        let g = game(&d, "m", "RL_HOOK_ENTRY(rom, 0x10, RL_ARG(0, int, v)) { }\n");
        let e = GuestMods::read(&g, &d, cpus::SM83, &["rom"]).expect_err("arg");
        assert!(
            e.to_string()
                .contains("SM83 code has no calling convention"),
            "{e}"
        );
        let g = game(&d, "m", "RL_HOOK_ENTRY(rom, 0x10, RL_ARG(3, int, v)) { }\n");
        GuestMods::read(&g, &d, cpus::ARM32, &["rom"]).expect("r3 is an ARM32 argument");
        let g = game(&d, "m", "RL_HOOK_ENTRY(rom, 0x10, RL_ARG(4, int, v)) { }\n");
        let e = GuestMods::read(&g, &d, cpus::ARM32, &["rom"]).expect_err("arg 4");
        assert!(e.to_string().contains("the index is 0 to 3"), "{e}");
    }

    #[test]
    fn units_switch_on_with_the_mod_setting() {
        let d = scratch("guest-mods-unit");
        let g = game(&d, "m", "RL_HOOK(rom, 0x10) { }\n");
        let m = GuestMods::read(&g, &d, cpus::Z80, &["rom"]).expect("reads");
        let files = m
            .write_units(&d.join("out"), &[("rom".into(), 0)], false)
            .expect("writes");
        let t = std::fs::read_to_string(&files[0]).expect("reads");
        assert!(t.starts_with("#define RL_MOD_ID 0\n"), "{t}");
        let table = m.table_c(&[("rom".into(), 0)]).expect("mod table");
        assert!(
            table.contains("{ \"mod.m\", 0u, data0, 0u, hooks0 }"),
            "{table}"
        );
        assert!(t.contains("#include <relift/z80/mod.h>\n"), "{t}");
        assert_eq!(m.settings()[0].key, "mod.m");
    }
}
