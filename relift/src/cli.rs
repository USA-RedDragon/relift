//! The subcommands, as a clap-derive tree that configulator adds the global
//! settings flags to.

use std::collections::BTreeMap;
use std::ffi::OsString;
use std::path::PathBuf;
use std::sync::OnceLock;

use clap::{Parser, Subcommand};

/// Release scripts strip `cli-v` from the tag. Cargo tracks this input via `option_env!`.
pub(crate) const VERSION: &str = match option_env!("RELIFT_CLI_VERSION") {
    Some(version) => version,
    None => "dev",
};

/// relift: executable and library compatibility through static recompilation.
#[derive(Parser, Debug)]
#[command(
    name = "relift",
    version = VERSION,
    propagate_version = true,
    after_help = "Use `relift --licenses` to print the notices bundled with this CLI."
)]
pub struct Cli {
    /// Print only the final summary and errors.
    ///
    /// A flag of its own, not a setting: configulator's boolean flags take
    /// an optional value and would swallow the subcommand in `relift -q
    /// build`.
    #[arg(short = 'q', long, global = true, conflicts_with = "verbose")]
    pub quiet: bool,
    /// Also print each file as it compiles and every instruction that does
    /// not lift.
    #[arg(short = 'v', long, global = true)]
    pub verbose: bool,
    /// Add one JSON line to stderr per progress event, alongside diagnostics.
    #[arg(long, global = true, value_parser = ["json"])]
    pub progress: Option<String>,
    /// Bind a local original for this invocation. Repeat before the command for each slot.
    #[arg(long, num_args = 2, value_names = ["SLOT", "PATH"], allow_hyphen_values = true)]
    original: Vec<OsString>,
    /// Bind a local system file from your own console. Repeat before the command for each slot.
    #[arg(long, num_args = 2, value_names = ["SLOT", "PATH"], allow_hyphen_values = true)]
    system_file: Vec<OsString>,
    #[command(subcommand)]
    pub command: Command,
}

#[derive(Default)]
struct InputBindings {
    originals: BTreeMap<String, PathBuf>,
    system_files: BTreeMap<String, PathBuf>,
}

impl InputBindings {
    fn check_system_files(&self) -> Result<(), String> {
        if self.system_files.is_empty() {
            return Ok(());
        }
        let guest = crate::guests::of_project().map_err(|e| format!("--system-file: {e}"))?;
        let manifest = crate::cartridge::manifest_with_originals(!self.originals.is_empty())
            .map_err(|e| format!("--system-file: {e}"))?;
        let console = manifest
            .get("game")
            .and_then(|game| game.get("console"))
            .and_then(toml::Value::as_str);
        let slots = relift_sysfiles::lists::for_project(guest.key, console);
        if let Some(key) = self
            .system_files
            .keys()
            .find(|key| !slots.iter().any(|slot| slot.key == key.as_str()))
        {
            let accepted = if slots.is_empty() {
                "the project takes no system files".into()
            } else {
                let keys = slots.iter().map(|slot| slot.key).collect::<Vec<_>>();
                format!("the project takes {}", keys.join(", "))
            };
            return Err(format!("--system-file {key}: {accepted}"));
        }
        Ok(())
    }
}

static INPUT_BINDINGS: OnceLock<InputBindings> = OnceLock::new();

fn input_bindings() -> &'static InputBindings {
    static EMPTY: std::sync::LazyLock<InputBindings> =
        std::sync::LazyLock::new(InputBindings::default);
    INPUT_BINDINGS.get().unwrap_or(&EMPTY)
}

/// Absolute native paths for this CLI invocation. Library callers without a CLI have no overrides.
pub fn originals() -> &'static BTreeMap<String, PathBuf> {
    &input_bindings().originals
}

pub(crate) fn system_files() -> &'static BTreeMap<String, PathBuf> {
    &input_bindings().system_files
}

fn original_slot(key: &str) -> bool {
    fn indexed(value: &str, name: &str) -> bool {
        value
            .strip_prefix(name)
            .and_then(|s| s.strip_prefix('['))
            .and_then(|s| s.strip_suffix(']'))
            .is_some_and(|s| s.parse::<usize>().is_ok_and(|n| n.to_string() == s))
    }

    let Some((table, field)) = key.split_once('.') else {
        return false;
    };
    if table == "game" {
        return matches!(field, "rom" | "program" | "disc" | "import_dir")
            || ((field == "disk" || crate::cartridge::disk_slot(key))
                && crate::guests::GUESTS.iter().any(|g| g.companion));
    }
    (table == "library" || indexed(table, "library"))
        && (matches!(field, "root" | "abi" | "trust-roots") || indexed(field, "peers"))
}

impl Cli {
    fn original_bindings(&self) -> Result<BTreeMap<String, PathBuf>, String> {
        if !self.original.is_empty() && matches!(self.command, Command::Import { .. }) {
            return Err("--original cannot be used with import".into());
        }
        let mut bindings = BTreeMap::new();
        for pair in self.original.chunks(2) {
            let [key, path] = pair else {
                return Err("--original requires a slot and path".into());
            };
            let key = key.to_str().ok_or("--original slot must be UTF-8")?;
            if !original_slot(key) {
                return Err(format!("invalid --original slot {key:?}"));
            }
            if path.is_empty() {
                return Err(format!("empty --original path for {key}"));
            }
            let path = std::path::absolute(path).map_err(|e| format!("--original {key}: {e}"))?;
            if bindings.insert(key.to_owned(), path).is_some() {
                return Err(format!("duplicate --original slot {key}"));
            }
        }
        Ok(bindings)
    }

    fn system_file_bindings(&self) -> Result<BTreeMap<String, PathBuf>, String> {
        if !self.system_file.is_empty()
            && !matches!(self.command, Command::Build { .. } | Command::Run { .. })
        {
            return Err(format!(
                "--system-file cannot be used with {}",
                self.command.name()
            ));
        }
        let mut bindings = BTreeMap::new();
        for pair in self.system_file.chunks(2) {
            let [key, path] = pair else {
                return Err("--system-file requires a slot and path".into());
            };
            let key = key.to_str().ok_or("--system-file slot must be UTF-8")?;
            if !relift_sysfiles::lists::is_slot(key) {
                return Err(format!("invalid --system-file slot {key:?}"));
            }
            if path.is_empty() {
                return Err(format!("empty --system-file path for {key}"));
            }
            let path =
                std::path::absolute(path).map_err(|e| format!("--system-file {key}: {e}"))?;
            if bindings.insert(key.to_owned(), path).is_some() {
                return Err(format!("duplicate --system-file slot {key}"));
            }
        }
        Ok(bindings)
    }

    /// Validate the complete selection before making any paths visible to build workers.
    pub fn install_originals(&self) -> Result<(), String> {
        let bindings = InputBindings {
            originals: self.original_bindings()?,
            system_files: self.system_file_bindings()?,
        };
        bindings.check_system_files()?;
        INPUT_BINDINGS
            .set(bindings)
            .map_err(|_| "inputs already installed".into())
    }
}

/// One `relift` action.
#[derive(Subcommand, Debug)]
pub enum Command {
    /// Import a supported executable, library or console input into a project.
    ///
    /// Executables include supported Linux ELF, Windows PE, macOS Mach-O
    /// and WebAssembly inputs. Library import uses --as library with an
    /// explicit --abi interface. Support depends on the source platform,
    /// input format and runtime interfaces; import is not a compatibility guarantee.
    ///
    /// For Switch, the input is a .nup file, or a directory holding base/{exefs,romfs},
    /// updates/<version>/{exefs,romfs} and dlc/<title id>/<index>/romfs (or
    /// exefs/ and romfs/ directly). The romfs is not extracted: a .nup's is
    /// read in place (keep the .nup where it is), a tree's becomes one
    /// image file. Encrypted dumps are refused: convert them with a
    /// separate tool first. A Game Boy or Game Boy Color
    /// cartridge ROM (.gb, .gbc) is imported as it is; its battery save
    /// stays next to it as a .sav file. A GameCube disc is imported into
    /// the cache with its DOL and apploader. A Nintendo 64 cartridge ROM is
    /// imported as it is; a 64DD disk image (.ndd, .d64 or a physical
    /// image) is imported as a disk-only title, and `--disk` adds one to a
    /// cartridge ROM. No 64DD IPL is read or needed. For Wii, supply an extracted
    /// game partition or an RVZ/WIA with plaintext partition data.
    Import {
        /// Import an AArch64 ELF shared object or x64 PE DLL as a library.
        #[arg(long = "as", value_parser = ["library"], requires = "abi", conflicts_with_all = ["update", "program", "system_data", "replace_system_data", "sysroot", "guest"])]
        product: Option<String>,
        /// TOML signature manifest for --as library.
        #[arg(long, requires = "product")]
        abi: Option<PathBuf>,
        #[arg(
            long,
            value_name = "GUEST",
            help = "Select a guest instead of detecting it"
        )]
        guest: Option<String>,
        /// A supported executable, library or decrypted console input.
        #[arg(value_name = "INPUT")]
        dump: PathBuf,
        /// For a Nintendo 64 cartridge ROM: a 64DD disk image (.ndd, .d64 or
        /// the physical image) that the title also uses. A disk given as
        /// INPUT alone is a disk-only title.
        #[arg(long, value_name = "DISK")]
        disk: Option<PathBuf>,
        /// The update version to apply, or `base` for the base alone
        /// (default: the newest update).
        #[arg(long, value_name = "VERSION|base")]
        update: Option<String>,
        /// Which program to import from a container holding several (its
        /// title id in hex); the import lists them when it must choose.
        #[arg(long, value_name = "TITLE_ID")]
        program: Option<String>,
        /// A folder of decrypted shared-font titles exported from your Switch,
        /// or a folder containing dsp_coef.bin dumped from your Wii.
        #[arg(long, value_name = "DIR")]
        system_data: Option<PathBuf>,
        /// Allow a different Wii DSP coefficient table to replace the cached one.
        #[arg(long, requires = "system_data")]
        replace_system_data: bool,
        /// For a dynamically linked Linux program: the arm64 Linux root file
        /// system, or a cross toolchain's sysroot, that holds its program
        /// interpreter and libraries. They are found the way the interpreter
        /// searches (run paths, the sysroot's ld.so.conf, the default
        /// directories) and copied into the import.
        #[arg(long, value_name = "DIR")]
        sysroot: Option<PathBuf>,
        /// With --sysroot: more files of the sysroot to lift with their
        /// libraries, those the program loads by a name it builds at run
        /// time (Python's lib-dynload modules, a browser's plugins). A
        /// guest path of a file, a directory (every aarch64 ELF file below
        /// it) or a pattern with `*` or `?` in its last component; repeat
        /// for several.
        #[arg(long, value_name = "PATH", requires = "sysroot")]
        extra: Vec<String>,
    },
    /// Lift, emit and compile the project.
    Build {
        /// Select a library namespace in a project with several [[library]] entries.
        #[arg(long, value_name = "NAMESPACE")]
        library: Option<String>,
        /// Library products (default: both).
        #[arg(long, value_delimiter = ',', value_parser = ["static", "shared"])]
        crate_type: Vec<String>,
        /// A host target to build for; repeat for several. Default: this host.
        #[arg(long)]
        target: Vec<String>,
        /// Use and remember your SDK folder or Xcode .xip/.dmg for this Apple target.
        #[arg(long, value_name = "PATH", requires = "target")]
        apple_sdk: Option<PathBuf>,
        /// Code mods to build in, in order: mod directories (Atmosphere or
        /// Ryujinx layout) or .ips and .pchtxt files, comma-separated or
        /// repeated. Later mods apply over earlier ones; two mods that
        /// write different bytes at one address are refused. For GB, GBC or
        /// GBA ROMs, IPS, UPS or BPS ROM-hack patches, applied in order.
        #[arg(long, value_delimiter = ',', value_name = "MOD")]
        mods: Vec<PathBuf>,
        /// A development build of a cartridge ROM project, as `relift run`
        /// makes: lifted C compiles at the guest's dev optimization, for
        /// compile time. For a Game Boy project, code without a lifted body
        /// also runs on the device library's CPU and `--check` works, where
        /// a release build stops at it.
        #[arg(long)]
        dev: bool,
        /// Count executed code and write a raw LLVM profile below the program.
        #[arg(long, conflicts_with_all = ["profile_use", "dev"])]
        profile_generate: bool,
        /// Compile with a merged LLVM profile, raw profile or folder of raw profiles.
        #[arg(long, value_name = "FILE", conflicts_with = "dev")]
        profile_use: Option<PathBuf>,
    },
    /// Serve a packaged WebAssembly game from the current folder on loopback.
    ServeWeb {
        /// Local HTTP port (0 picks a free port).
        #[arg(long, default_value_t = 8000)]
        port: u16,
    },
    /// Copy the project's game data (romfs, DLC) onto a phone for the app
    /// `relift build --target` made, and check every file's size against
    /// the data manifest; files that differ are copied again, and the push
    /// fails naming the first file that still differs.
    Push {
        /// The app's target: ios-arm64 or android-arm64.
        #[arg(long)]
        target: String,
        /// The device: an iOS identifier or name, or an adb serial.
        /// Default: the one connected device.
        #[arg(long)]
        device: Option<String>,
    },
    /// Build if needed, then run the project.
    Run {
        /// The host target to run on. Default: this host.
        #[arg(long)]
        target: Option<String>,
        /// Log every guest OS call and service request (RELIFT_TRACE_OS).
        #[arg(long)]
        trace_os: bool,
        /// Log entry and exit of guest functions matching this glob.
        #[arg(long)]
        trace: Vec<String>,
        /// Stop on the first unknown service command or system call.
        #[arg(long)]
        strict: bool,
        /// Arguments for guests that accept them, after `--`.
        #[arg(last = true)]
        args: Vec<String>,
    },
    /// Compare lifted functions against the reference interpreter.
    Check {
        /// A guest symbol or address.
        what: String,
    },
    /// Compare one lifted function with the reference interpreter in a live run.
    ///
    /// Switch projects only.
    ///
    /// Builds a dev build and runs it under gdb. At each call of the function
    /// the same guest function runs in the interpreter from the same registers
    /// and live guest memory, the lifted code runs with the other threads
    /// frozen, and the registers and every page the interpreter touched are
    /// compared. A run that reaches a system call or a runtime-provided
    /// function is reported and not compared. Exits 1 after a mismatch and 2
    /// when no call was compared.
    Diff {
        /// The function: a host name (`_ZN5guest...`), `module:symbol` (the
        /// guest's mangled symbol) or `module+0xoffset` for an unnamed one.
        /// With `--serve`, nothing.
        function: Option<String>,
        /// How many calls to compare.
        #[arg(long, default_value_t = 1)]
        count: u32,
        /// How many calls to let pass first.
        #[arg(long, default_value_t = 0)]
        skip: u32,
        /// Another engine to compare against, a program that speaks the
        /// protocol of `--serve` (docs/abi.md, "Differential checks"), such
        /// as the Unicorn one in check/.
        #[arg(long, value_name = "COMMAND")]
        engine: Option<String>,
        /// Speak the protocol on standard input and output as the
        /// interpreter engine, for a driver that runs the program.
        #[arg(long, conflicts_with_all = ["function", "engine"])]
        serve: bool,
        /// Flip a bit of the Nth memory read of the interpreter run, so a
        /// correct build must report a mismatch (a control for the tool).
        #[arg(long, value_name = "N", default_value_t = 0)]
        flip_read: u64,
    },
    /// Map between a host address, a guest address and a symbol.
    Where {
        /// A host address, guest address or symbol.
        what: String,
    },
    /// Describe relift's own settings (the keys of `relift.toml`) for
    /// front ends: names, types, defaults and help, generated from the
    /// settings type so a front end never copies the option list.
    Settings {
        /// Print the description as a JSON Schema document.
        #[arg(long)]
        json: bool,
        /// Print the configuration reference table for docgen.
        #[arg(long, hide = true, conflicts_with_all = ["json", "guest", "resources"])]
        markdown: bool,
        /// Describe the per-game settings of this guest's games instead
        /// (`switch`, `gbc`, `nds`, ...), as a JSON Schema.
        #[arg(long)]
        guest: Option<String>,
        /// Check memory and local tools for comma-separated build targets, as JSON.
        #[arg(long, value_delimiter = ',', conflicts_with_all = ["guest", "json"])]
        resources: Vec<String>,
        /// Inspect this source for the amount of code to compile, without importing it.
        #[arg(long, requires = "resources")]
        source: Option<PathBuf>,
    },
    /// Refresh a Windows library's offline signer and revocation verdicts.
    RefreshTrust {
        #[arg(long)]
        library: String,
        /// Check cached CRLs only, without making network requests.
        #[arg(long)]
        offline: bool,
    },
    /// Print the self-description of a built game binary, without running
    /// it: the JSON document its `--relift-info` flag prints.
    Info {
        /// The binary to read. Default: the project's last build.
        binary: Option<PathBuf>,
    },
    /// List what discovery could not resolve: per module, functions,
    /// instructions not lifted and every unresolved indirect call or jump,
    /// with hints from earlier hot-load runs. Switch projects only; for a
    /// Game Boy ROM use `relift-gbrom functions`.
    Coverage {
        /// Print JSON instead of text.
        #[arg(long)]
        json: bool,
        /// Report only the module of this name.
        #[arg(long, value_name = "NAME")]
        module: Option<String>,
        /// Print only the instructions that do not lift, in the format of
        /// the build's `unlifted.txt`, without building.
        #[arg(long, conflicts_with = "json")]
        unlifted: bool,
        /// Print only the instructions that lift to the undefined-instruction
        /// trap (unallocated words and UDF, which hardware raises as an
        /// exception), in the same format, without building.
        #[arg(long, conflicts_with_all = ["json", "unlifted"])]
        undefined: bool,
    },
    /// Translate the GPU programs a build recorded again, for the device of
    /// its `shaders/device.json`, and rewrite its tables, without building
    /// the game. Switch 2 builds only.
    Shaders {
        /// The build directory (the folder that holds `shaders/`).
        build_dir: PathBuf,
        /// The float math of the tables to write: exact, native, or both.
        #[arg(long, value_name = "MODE", default_value = "exact",
              value_parser = ["exact", "native", "both"])]
        math: String,
        /// Instead of translating, make every program of the tables in
        /// `build_dir` (or `build_dir/shaders`) on this machine's Vulkan
        /// device, as the launch warm-up does, and name each program the
        /// driver crashes on, hangs on or refuses. Needs a C compiler and
        /// make, which build the runtime's check tool on first use.
        #[arg(long)]
        check_compile: bool,
        /// With `--check-compile`: the `device.json` the tables were made
        /// from, compared with this device's (default: the folder's own).
        #[arg(long, value_name = "FILE", requires = "check_compile")]
        device: Option<PathBuf>,
        /// With `--check-compile`: the folder for the check's scratch files,
        /// failed programs' SPIR-V and report (default: `compile-check-work`).
        #[arg(long, value_name = "DIR", requires = "check_compile")]
        work: Option<PathBuf>,
        /// With `--check-compile`: children running at once.
        #[arg(long, value_name = "N", requires = "check_compile")]
        children: Option<u32>,
        /// With `--check-compile`: compile threads in each child (the
        /// warm-up runs many at once; a crash that needs them needs this).
        #[arg(long, value_name = "N", requires = "check_compile")]
        threads: Option<u32>,
        /// With `--check-compile`: programs per child.
        #[arg(long, value_name = "N", requires = "check_compile")]
        chunk: Option<u32>,
        /// With `--check-compile`: seconds without progress before a child
        /// counts as hung and is killed.
        #[arg(long, value_name = "S", requires = "check_compile")]
        timeout: Option<u32>,
        /// With `--check-compile`: make the pipelines a game's launches
        /// recorded in this keys file (a `pipeline-keys.bin` of the pipeline
        /// cache folder) instead of the table's programs, each by the
        /// warm-up's own path for records.
        #[arg(long, value_name = "FILE", requires = "check_compile")]
        recorded: Option<PathBuf>,
        /// A debugging table in trace mode instead: `<key prefix>[,...]:<condition>`, where the condition is
        /// `nan`, `inf`, `denorm` or `any`, comma-separated, then `@<pc>` and `/R<n>` to narrow it. The selected
        /// programs record the first register write meeting it per instruction (runtime README,
        /// RELIFT_NVN_GPU_TRACE). Written to --trace-dir; the build's own tables stay as they are.
        #[arg(long, value_name = "SELECTION", requires = "trace_dir")]
        trace: Option<String>,
        /// Where the trace-mode table goes (run with RELIFT_NVN_TABLES set to it).
        #[arg(long, value_name = "DIR")]
        trace_dir: Option<PathBuf>,
        /// Discover the programs again from this import folder first (the project's `import`), as a build
        /// does: for a build whose scan outputs (programs, meshes.json, kernels.json) predate this relift.
        #[arg(long, value_name = "IMPORT")]
        discover: Option<PathBuf>,
    },
    /// Check a game repo's bundled mods: `check` without the game,
    /// `verify` against the player's own dump.
    Mods {
        /// What to check.
        #[command(subcommand)]
        action: ModsAction,
    },
    /// Explain a stop report a shipped build wrote (missed code, an
    /// instruction it could not run) and add the missed target as a root
    /// for the next build.
    ///
    /// Prints the transfer site and target with the guest instructions
    /// around them, the site's lifted function and its C at the site, and
    /// what the build knew about the target. Run in the project directory
    /// to read its build and add the root (a hint in relift.toml for a Switch
    /// project, the learned file for a Game Boy one).
    Report {
        /// The report file (`relift-stop-*.txt`).
        file: PathBuf,
        /// The build directory to read instead of the project's.
        #[arg(long, value_name = "DIR")]
        build_dir: Option<PathBuf>,
        /// Print only; add no root.
        #[arg(long)]
        no_hint: bool,
    },
}

impl Command {
    /// The subcommand's name as typed.
    pub fn name(&self) -> &'static str {
        match self {
            Command::Import { .. } => "import",
            Command::Build { .. } => "build",
            Command::ServeWeb { .. } => "serve-web",
            Command::Run { .. } => "run",
            Command::Push { .. } => "push",
            Command::Check { .. } => "check",
            Command::Diff { .. } => "diff",
            Command::Where { .. } => "where",
            Command::Coverage { .. } => "coverage",
            Command::RefreshTrust { .. } => "refresh-trust",
            Command::Info { .. } => "info",
            Command::Settings { .. } => "settings",
            Command::Report { .. } => "report",
            Command::Shaders { .. } => "shaders",
            Command::Mods { .. } => "mods",
        }
    }
}

/// A `relift mods` check.
#[derive(Subcommand, Debug)]
pub enum ModsAction {
    /// Validate user mods against a source or the project import; print JSON.
    Preview {
        /// Source platform (gb, gba or switch).
        #[arg(long)]
        guest: String,
        /// A cartridge or NUP before import. Defaults to this project's import.
        #[arg(long)]
        source: Option<PathBuf>,
        /// Ordered files and folders, as for `build --mods`.
        #[arg(long, value_delimiter = ',', required = true)]
        mods: Vec<PathBuf>,
    },
    /// List the project's bundled mods and the settings they expose.
    List {
        /// Emit the source hashes, load constraints and complete setting schema.
        #[arg(long)]
        json: bool,
    },
    /// The checks that need no game data, for any machine and hosted CI.
    ///
    /// `relift.toml` and every bundled mod parse and validate; each mod's C
    /// compiles against relift's mod headers for the game's CPU, with every
    /// warning an error; every `relift_setting_*` read names a declared
    /// setting of its type and every declared setting is read; hooks and
    /// `RL_ADDR` name valid modules. On Switch, patches name pinned build ids and the
    /// site lock `mods.lock` lists exactly the mods' hook and patch sites,
    /// for the pinned build ids.
    Check {
        /// Skip compiling the mods' C (no C compiler needed).
        #[arg(long)]
        no_compile: bool,
    },
    /// Run `check`, then verify Switch site fingerprints against the dump or
    /// GB hook offsets against the cartridge (`--original game.rom <file>` or
    /// the existing import). A full build checks instruction placement.
    Verify {
        /// The decrypted dump to import first, as `relift import` takes it;
        /// default: the project's existing import.
        #[arg(long, value_name = "DUMP")]
        game: Option<PathBuf>,
        /// Write the fingerprints into `mods.lock` instead of checking them,
        /// after a mod adds, moves or removes a site.
        #[arg(long)]
        update: bool,
        /// Skip the build.
        #[arg(long)]
        no_build: bool,
    },
}

#[test]
fn cli_and_info_report_the_release_or_dev() {
    let expected = option_env!("RELIFT_CLI_VERSION").unwrap_or("dev");
    let version = Cli::try_parse_from(["relift", "--version"]).unwrap_err();
    assert_eq!(version.to_string(), format!("relift {expected}\n"));
    assert_eq!(crate::info::linux_document("test").relift.version, expected);
}

#[cfg(test)]
mod original_tests {
    #[test]
    fn repeatable_system_file_bindings_keep_absolute_paths() {
        let cwd = std::env::current_dir().unwrap();
        let cli = Cli::try_parse_from([
            "relift",
            "--system-file",
            "bios",
            "arbitrary-name",
            "--system-file",
            "font",
            "another-name",
            "build",
        ])
        .unwrap();
        let bindings = cli.system_file_bindings().unwrap();
        assert_eq!(bindings["bios"], cwd.join("arbitrary-name"));
        assert_eq!(bindings["font"], cwd.join("another-name"));
    }

    #[test]
    fn invalid_system_file_selections_are_rejected() {
        for (args, expected) in [
            (&["--system-file", "rom", "a", "build"][..], "invalid"),
            (&["--system-file", "bios", "", "build"][..], "empty"),
            (
                &[
                    "--system-file",
                    "bios",
                    "a",
                    "--system-file",
                    "bios",
                    "b",
                    "build",
                ][..],
                "duplicate",
            ),
            (
                &["--system-file", "bios", "a", "import", "b"][..],
                "cannot be used with import",
            ),
        ] {
            let cli =
                Cli::try_parse_from(std::iter::once("relift").chain(args.iter().copied())).unwrap();
            let error = cli.system_file_bindings().unwrap_err();
            assert!(error.contains(expected), "{error}");
        }
    }
    use super::*;

    #[test]
    fn original_pairs_are_repeatable_and_before_the_verb() {
        let cli = Cli::try_parse_from([
            "relift",
            "--original",
            "game.rom",
            "a b=c",
            "--original",
            "library[2].peers[0]",
            "-peer",
            "build",
        ])
        .unwrap();
        assert_eq!(
            cli.original_bindings().unwrap(),
            BTreeMap::from([
                (
                    "game.rom".into(),
                    std::env::current_dir().unwrap().join("a b=c")
                ),
                (
                    "library[2].peers[0]".into(),
                    std::env::current_dir().unwrap().join("-peer")
                ),
            ])
        );
        assert!(Cli::try_parse_from(["relift", "build", "--original", "game.rom", "x"]).is_err());
        assert!(Cli::try_parse_from(["relift", "--original", "game.rom", "build"]).is_err());
    }

    #[test]
    fn a_disk_original_is_accepted_for_a_guest_that_declares_it() {
        let cli =
            Cli::try_parse_from(["relift", "--original", "game.disk", "image.n64dd", "build"])
                .unwrap();
        assert_eq!(
            cli.original_bindings().unwrap(),
            BTreeMap::from([(
                "game.disk".into(),
                std::env::current_dir().unwrap().join("image.n64dd")
            )])
        );
    }

    #[test]
    fn reject_bad_originals_before_dispatch() {
        for key in [
            "",
            "game.rom ",
            "game.unknown",
            "library[01].root",
            "library.peers[-1]",
            "library.peers[0].root",
            "library[].abi",
            "library[+2].abi",
        ] {
            let cli = Cli::try_parse_from(["relift", "--original", key, "file", "build"]).unwrap();
            assert!(cli.original_bindings().is_err(), "{key:?}");
        }
        let duplicate = Cli::try_parse_from([
            "relift",
            "--original",
            "game.rom",
            "a",
            "--original",
            "game.rom",
            "b",
            "build",
        ])
        .unwrap();
        assert!(
            duplicate
                .original_bindings()
                .unwrap_err()
                .contains("duplicate")
        );
        let empty = Cli::try_parse_from(["relift", "--original", "game.rom", "", "build"]).unwrap();
        assert!(empty.original_bindings().is_err());
        let import =
            Cli::try_parse_from(["relift", "--original", "game.rom", "a", "import", "b"]).unwrap();
        assert!(import.original_bindings().is_err());
    }

    #[cfg(unix)]
    #[test]
    fn only_original_keys_require_utf8() {
        use std::ffi::OsStr;
        use std::os::unix::ffi::OsStrExt;

        let raw = OsStr::from_bytes(b"/native-\xff");
        let parse = |key: &OsStr, path: &OsStr| {
            Cli::try_parse_from([
                OsStr::new("relift"),
                OsStr::new("--original"),
                key,
                path,
                OsStr::new("build"),
            ])
            .unwrap()
            .original_bindings()
        };
        assert_eq!(
            parse(OsStr::new("game.rom"), raw).unwrap()["game.rom"].as_os_str(),
            raw
        );
        assert!(parse(raw, OsStr::new("path")).is_err());
    }
}
