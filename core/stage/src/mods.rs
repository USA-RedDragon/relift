//! Mods and roots as a stage sees them: the bundled hook mods of a project,
//! the ROM patches a cartridge guest takes, and the module a stop report's
//! target becomes a hint of.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_emit::Hook;
use relift_info::{Identity, Setting};

use crate::BoxError;

/// The CPU whose calling convention a project's hook mods are written for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HookCpu {
    /// AArch64.
    A64,
    /// ARMv4T and ARMv5TE.
    Arm32,
    /// SM83.
    Sm83,
    /// Z80.
    Z80,
    /// MIPS.
    Mips,
    /// The Nintendo 64 signal processor.
    Rsp,
}

/// The bundled hook mods of a project, read for one CPU.
pub trait HookMods: Sync {
    /// Whether there are no hooks.
    fn is_empty(&self) -> bool;

    /// The emitter's hooks of the function at `entry`, whose instructions
    /// are `insts` (address, whether the instruction returns), by
    /// instruction; `addr` gives the guest address of a module offset, or
    /// `None` when the function cannot hold it.
    fn hooks_of(
        &self,
        entry: u64,
        insts: &[(u64, bool)],
        addr: &dyn Fn(&str, u64) -> Option<u64>,
    ) -> BTreeMap<u64, Vec<Hook>>;

    /// Checks that every hook landed in a function asked about.
    ///
    /// # Errors
    ///
    /// One `file:line` message per hook that did not.
    fn check_placed(&self) -> Result<(), BoxError>;

    /// The mods' bool settings (`mod.<name>`).
    fn settings(&self) -> Vec<Setting>;

    /// Checks the settings reads of the mods' sources against `settings`.
    ///
    /// # Errors
    ///
    /// Every misspelled, undeclared or mistyped key.
    fn check_settings(&self, settings: &[Setting]) -> Result<(), BoxError>;

    /// Writes the hooks and their bundled-mod table into `dir`, with the
    /// modules' load addresses `bases`; the program inputs written.
    ///
    /// # Errors
    ///
    /// A file cannot be written.
    fn write_program_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError>;

    /// The bundled half of the self-description's `mods` section.
    fn bundled_keys(&self) -> Vec<String>;

    /// The C of the mods' hook table over the modules at `bases`, when
    /// there are mods.
    fn table_c(&self, bases: &[(String, u64)]) -> Option<String>;

    /// Writes each mod's C into `dir` for the modules at `bases`, with the
    /// write marks of a guest that keeps them; the files the build compiles.
    ///
    /// # Errors
    ///
    /// A file cannot be written.
    fn write_units(
        &self,
        dir: &Path,
        bases: &[(String, u64)],
        write_marks: bool,
    ) -> Result<Vec<PathBuf>, BoxError>;

    /// The C that declares the mods' `mod.<name>` switches.
    fn settings_c(&self) -> String;
}

/// The identity of a cartridge image, from its header.
pub type RomIdentity = fn(&[u8]) -> Result<Identity, BoxError>;

/// How a cartridge guest takes IPS, UPS and BPS patches.
pub struct RomPatches {
    /// The image's file name in the import directory.
    pub file: &'static str,
    /// The identity of an image, patched or not.
    pub identity: RomIdentity,
}

/// The module a stop report's target must lie in to become a hint.
pub struct RootModule {
    /// The module's name in hints and reports.
    pub module: &'static str,
    /// Why a target outside it adds no hint, after its address.
    pub outside: &'static str,
    /// How this module maps a banked ROM; absent for flat modules.
    pub banks: Option<crate::BankLayout>,
}
