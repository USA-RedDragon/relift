//! The Game Boy and Game Boy Color stage: `relift import` of a cartridge
//! ROM, `relift build` of a native program from it, and `relift run`.
//!
//! The import copies the ROM into the project's import directory and
//! writes `relift.toml` with `guest = "gb"` and where the ROM came from. The
//! build applies the ROM-hack patches given as mods, finds the functions
//! with `relift-gb-analyze`, lifts them into one unit per bank
//! (`relift-gb`), and links them with the runtime's core, SM83 and Game
//! Boy layers and the device library (`guests/gb/devices`, built with
//! cargo into the cache). The battery save lives next to the imported ROM
//! as a raw `.sav`.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_gb::LIFTED_OPT;
use relift_gb::program::Save;
use relift_gb_formats::{CgbFlag, Header};
use relift_info::Identity;
use relift_progress::{Line, Paint, discover, duration, noun};
use relift_stage::{
    BoxError, Built, HookCpu, Layers, LibraryCtx, Package, RomPatches, Stage, Toolkit, Ui,
    WasiRuntime, gb_devices,
};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "gb",
    label: "Game Boy",
    input: "a cartridge ROM",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run: |tk, _, ui| run(tk, ui),
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: Some(&WASI_RUNTIME),
    wasi_command: false,
    root_module: None,
    rom_patches: Some(RomPatches {
        file: ROM_FILE,
        identity: rom_identity,
    }),
    runtime_settings: None,
    learned_file: Some(learned_file),
    rom_len: Some(mod_rom_len),
    system_data: None,
    program_check: None,
    mod_includes: Some(GB_LAYERS.lifted_inc),
};

/// The ROM's file name in the import directory.
const ROM_FILE: &str = "rom.gb";

/// The file in the import directory where the program adds the ROM
/// locations it ran without lifted code; the next build lifts them.
mod genie;

const LEARNED_FILE: &str = "learned.txt";

/// Whether `path` is a Game Boy cartridge image: a file whose header
/// decodes, with the Nintendo logo or a `.gb`, `.gbc` or `.sgb` name.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let named = path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| ["gb", "gbc", "sgb", "cgb"].contains(&e.to_ascii_lowercase().as_str()));
    relift_stage::header::<{ relift_gb_formats::header::HEADER_END }>(path).is_some_and(
        |(rom, _)| named || relift_gb_formats::Header::parse(&rom).is_ok_and(|h| h.logo_ok),
    )
}

/// The hardware a ROM starts on: a Game Boy Color for a cartridge whose
/// CGB flag (`$0143`) knows it, else the original Game Boy.
#[must_use]
pub fn default_model(rom: &[u8]) -> &'static str {
    if is_color(rom) { "cgb" } else { "dmg" }
}

fn effective_header(rom: &[u8]) -> &[u8] {
    if rom.len() > 0x8000 && rom.len().is_power_of_two() {
        let tail = &rom[rom.len() - 0x8000..];
        use relift_gb_formats::header::{CART_TYPE, HEADER_CHECKSUM, LOGO, LOGO_LEN, LOGO_START};
        if matches!(tail[CART_TYPE], 0x0B..=0x0D)
            && tail[LOGO_START..LOGO_START + LOGO_LEN] == LOGO
            && relift_gb_formats::checksum::header_checksum(tail) == tail[HEADER_CHECKSUM]
        {
            return tail;
        }
    }
    rom
}

fn is_color(rom: &[u8]) -> bool {
    effective_header(rom)
        .get(0x143)
        .is_some_and(|b| b & 0x80 != 0)
}

/// The header title, or the raw title bytes when the header does not
/// decode (an unknown cartridge type).
fn title(rom: &[u8]) -> String {
    let rom = effective_header(rom);
    match Header::parse(rom) {
        Ok(h) => h.title,
        Err(_) => rom
            .get(0x134..0x143)
            .unwrap_or_default()
            .iter()
            .take_while(|b| **b != 0)
            .map(|&b| {
                if (0x20..0x7F).contains(&b) {
                    char::from(b)
                } else {
                    '?'
                }
            })
            .collect(),
    }
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// `relift import` of the ROM at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The ROM cannot be read or its header does not decode, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let rom = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let header = effective_header(&rom);
    let h = Header::parse(header);
    if let Err(e) = &h {
        ui.note(&Line::new().paint(
            Paint::Yellow,
            format!("ROM header: {e}; the ROM runs without discovery"),
        ));
    }
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &rom)?;
    let source = relift_stage::canonical(path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&rom));
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gb\"\ntitle = {}\nversion = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\nmodel = \"{}\"\n",
        quote(&title(&rom)),
        header.get(0x14C).copied().unwrap_or(0),
        quote(&tk.import_dir_value(&out)?),
        quote(&source.display().to_string()),
        default_model(&rom)
    );
    let manifest = Path::new("relift.toml");
    let wrote = tk.write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({}, {} bytes, {}), into {}{}, {}",
        title(&rom),
        h.as_ref().map_or("unknown cartridge type", |h| h.mapper.kind.name()),
        rom.len(),
        if is_color(&rom) {
            "Game Boy Color"
        } else {
            "Game Boy"
        },
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    rom: Vec<u8>,
    dir: PathBuf,
    source: PathBuf,
    model: String,
}

/// The verified cartridge bounds for SM83 hook offsets, before lifting.
///
/// # Errors
///
/// No import, or the ROM's header does not decode.
pub fn mod_rom_len(tk: &mut dyn Toolkit) -> Result<u64, BoxError> {
    let p = project(tk)?;
    Header::parse(effective_header(&p.rom))?;
    Ok(p.rom.len() as u64)
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let import_dir = || tk.import_dir_of(g.as_table());
    let dir = (!tk.originals_bound()).then(import_dir).transpose()?;
    let input = tk.cartridge(g, ROM_FILE, dir.as_deref())?;
    tk.verify(&input, &input.bytes)?;
    Ok(Project {
        rom: input.bytes,
        dir: match dir {
            Some(dir) => dir,
            None => import_dir()?,
        },
        source: input.source,
        model: s("model").unwrap_or_else(|| "cgb".into()),
    })
}

/// The learned file of the Game Boy project in the working directory,
/// which the next build lifts from.
///
/// # Errors
///
/// No `relift.toml` or no import.
pub fn learned_file(tk: &mut dyn Toolkit) -> Result<PathBuf, BoxError> {
    let p = project(tk)?;
    let manifest = tk.manifest()?;
    let digest = genie::plan(&manifest, &p.rom)?.map(|plan| plan.digest);
    Ok(learn_path(&p.dir, digest))
}

fn learn_path(dir: &Path, digest: Option<[u8; 32]>) -> PathBuf {
    digest.map_or_else(
        || dir.join(LEARNED_FILE),
        |digest| dir.join(format!("learned-genie-{}.txt", relift_stage::hex(&digest))),
    )
}

/// The export the launcher and standalone viewer select the data root from.
fn wasi_save_marker(original: [u8; 32]) -> String {
    let hex: String = original.iter().map(|b| format!("{b:02x}")).collect();
    format!(
        "\n__attribute__((export_name(\"relift_save_v1_gb_{hex}\"))) void rl_gb_save_id(void) {{}}\n"
    )
}

fn analysis_error(rom: &[u8], error: &relift_gb_analyze::AnalyzeError) -> String {
    let mapper = rom.get(0x147).map_or_else(
        || "no mapper byte".to_string(),
        |&code| {
            let name = relift_gb_formats::Mapper::from_code(code)
                .map_or("unknown mapper", |mapper| mapper.kind.name());
            format!("{name}, type 0x{code:02X}")
        },
    );
    format!("could not analyze Game Boy cartridge ({mapper}): {error}")
}

/// `relift build` of the Game Boy project in the working directory, with
/// the ROM-hack patches `mods` (IPS, UPS or BPS) applied in order. A
/// release build lifts what the analysis finds and nothing more: it leaves
/// the learned file of earlier dev runs out.
///
/// # Errors
///
/// No import, a patch that does not apply, a ROM the analysis refuses, or
/// a failed compile or link.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let wasi = tk.wasi();
    let p = project(tk)?;
    let (name, host_out) = tk.project_out()?;
    let host_out = if wasi {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        host_out
    };
    tk.prepare_cross(&name, 0)?;
    let cross = tk.cross_name();
    let original = (wasi || p.rom.get(0x147) == Some(&0x20)).then(|| relift_stage::sha256(&p.rom));
    let mut marker = original.filter(|_| wasi).map(wasi_save_marker);
    let flash_identity = original
        .filter(|_| p.rom.get(0x147) == Some(&0x20))
        .map(|id| relift_stage::hex(&id));
    if let (Some(marker), Some(id)) = (&mut marker, &flash_identity) {
        use std::fmt::Write as _;
        let _ = writeln!(
            marker,
            "__attribute__((export_name(\"relift_mbc6_flash_{id}\"))) void rl_gb_flash_id(void) {{}}"
        );
    }
    let manifest = tk.manifest()?;
    let plan = genie::plan(&manifest, &p.rom)?;
    let digest = plan.as_ref().map(|plan| plan.digest);
    let (mut rom, hack, mods_section) = tk.patch_rom(p.rom, mods, rom_identity, ui)?;
    if let Some(plan) = plan {
        plan.apply(&mut rom)?;
    }
    let out = match cross {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };

    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} KiB, {})",
        title(&rom),
        rom.len() / 1024,
        cross.map_or_else(
            || if wasi {
                "wasm32-wasip1".to_string()
            } else {
                format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH)
            },
            str::to_string
        )
    ));
    let row = ui.row("rom");
    let learn = learn_path(&p.dir, digest);
    let learned = if release {
        relift_gb::program::Learned::default()
    } else {
        std::fs::read_to_string(&learn)
            .map(|t| relift_gb::program::read_learned(&t))
            .unwrap_or_default()
    };
    let seen = &learned.rom;
    let report = discover(ui, row, "analyze", "in ROM", |_| {
        relift_gb_analyze::analyze_with(&rom, seen)
    })
    .map_err(|e| analysis_error(&rom, &e))?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} unresolved{}",
            noun(report.functions.len() as u64, "function"),
            report.unresolved.len(),
            if seen.is_empty() {
                String::new()
            } else {
                format!(", {} seen at run time", seen.len())
            }
        )),
    );
    let refused: std::collections::BTreeSet<_> = report
        .unresolved
        .iter()
        .filter(|u| u.kind == relift_gb_analyze::UnresolvedKind::InvalidVector)
        .map(|u| &u.detail)
        .collect();
    for vector in refused {
        ui.note(&Line::new().text(format!("not lifted: {vector} did not validate as code")));
    }
    if rom.len() == 0x100000 && matches!(rom.get(0x147), Some(1..=3)) {
        ui.note(
            &Line::new().text(if relift_gb_formats::cartridge::is_mbc1_multicart(&rom) {
                "MBC1M: Nintendo logos at subcartridge header boundaries"
            } else {
                "MBC1: no matching Nintendo subcartridge header; using the regular layout"
            }),
        );
    }
    ui.begin(row, "lift");
    let image_id = relift_stage::sha256(&rom);
    let image_id = digest.map_or(image_id, |digest| {
        relift_stage::sha256(&[image_id, digest].concat())
    });
    let mods = tk.hook_mods(HookCpu::Sm83, &["rom"])?;
    let map = relift_gb_formats::banks::RomMap::for_rom(&rom);
    let hook_src = |unit: u32, entry, insts: &[(u64, bool)]| {
        mods.hooks_of(entry, insts, &|module, off| {
            if module != "rom" || off >= rom.len() as u64 {
                return None;
            }
            if unit == relift_gb::program::FIXED {
                return (off < 0x4000).then_some(off);
            }
            if off < 0x4000 && !map.split() {
                return None;
            }
            if let Some(bank) = unit.checked_sub(relift_gb::program::LOWER_BANK_BASE) {
                let page = 0x4000;
                return (u64::from(bank) == off / page).then_some(off % page);
            }
            let page = map.bank_bytes() as u64;
            let pc = if map.split() && entry >= 0x6000 {
                0x6000
            } else {
                0x4000
            };
            (u64::from(unit) == off / page).then_some(pc + off % page)
        })
    };
    let keys = relift_gb::program::every_unit(&rom);
    let ram: Vec<(u16, u16)> = learned
        .ram
        .iter()
        .copied()
        .chain(report.ram_ops.ops.iter().map(|o| (o.addr, o.key)))
        .collect::<std::collections::BTreeSet<_>>()
        .into_iter()
        .collect();
    let ram = relift_gb::program::complete_ram_slots(&ram, relift_gb_analyze::MAX_KEYS);
    let mut lifted = relift_gb::program::lift_with_hooks(
        &rom,
        &report,
        &ram,
        image_id,
        &keys,
        (!mods.is_empty()).then_some(&hook_src as relift_gb::program::Hooks<'_>),
    );
    let live: Vec<_> = report
        .ram_ops
        .live
        .iter()
        .map(|&(bank, addr, k)| (relift_gb_analyze::Loc { bank, addr }, k))
        .collect();
    relift_gb::program::lift_live(&live, image_id, &mut lifted);
    lifted.sleds.extend(
        report
            .ram_ops
            .sleds
            .iter()
            .map(|&(s, e)| (relift_gb::program::RAM_UNIT, s, e)),
    );
    mods.check_placed()?;
    let mut files = Vec::new();
    let mut unlifted_list = String::new();
    for u in &lifted.unlifted {
        unlifted_list.push_str(&format!(
            "{:03x}:{:04x}  {:06x}  {}\n",
            u.at.bank, u.at.addr, u.failure.insn, u.failure.message
        ));
    }
    for u in lifted.units.iter().filter(|u| !u.output.files.is_empty()) {
        let dir = cdir.join(&u.dir);
        std::fs::create_dir_all(&dir)?;
        for f in &u.output.files {
            let path = dir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        let prelude = dir.join(relift_emit::PRELUDE_NAME);
        relift_cache::write_if_changed(&prelude, relift_emit::PRELUDE.as_bytes())?;
    }
    let undefined: usize = lifted.units.iter().map(|u| u.output.undefined).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} not lifted, {} left to dispatch, {}",
            noun(
                lifted.units.iter().map(|u| u.functions as u64).sum(),
                "function"
            ),
            noun(lifted.units.len() as u64, "unit"),
            lifted.unlifted.len().max(undefined),
            lifted.filler,
            noun(lifted.sleds.len() as u64, "nop sled")
        )),
    );
    let unlifted_file = out.join("unlifted.txt");
    relift_cache::write_if_changed(&unlifted_file, unlifted_list.as_bytes())?;
    let source = p.source.to_string_lossy();
    let save = if wasi {
        Save::File("")
    } else if cross.is_some() {
        Save::File("battery.sav")
    } else if source.is_empty() {
        Save::File("")
    } else {
        Save::BesideRom(&source)
    };
    let mut prog = Vec::new();
    relift_cache::write_if_changed(&cdir.join("rom.bin"), &rom)?;
    for (n, text) in [
        (
            "rom.c",
            relift_gb::program::rom_c(&rom) + marker.as_deref().unwrap_or_default(),
        ),
        (
            "program.c",
            relift_gb::program::program_c_with_mods(
                &lifted.units,
                &lifted.sleds,
                &lifted.ram,
                &lifted.halt_bug,
                &lifted.live,
                &relift_gb::program::Program {
                    title: &name,
                    model: &p.model,
                    save,
                    flash_identity: flash_identity.as_deref(),
                    remapped_lower: report.remapped_lower,
                    entry: tk.entry(),
                    learn: &if wasi {
                        String::new()
                    } else {
                        learn.display().to_string()
                    },
                },
                !mods.is_empty(),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut game_settings = tk.game_settings()?;
    game_settings.extend(mods.settings());
    mods.check_settings(&game_settings)?;
    prog.extend(mods.write_program_units(&cdir, &[("rom".into(), 0)], false)?);
    // The browser compiles the emitted C itself, including the hook table and
    // the setting declarations that gate each bundled hook.
    if wasi {
        prog.push(tk.wasi_settings(&cdir, &game_settings)?);
    }
    if wasi && !tk.wasi_can_compile() {
        ui.summary(&Line::new().text(relift_stage::stopped_at_c(&out)));
        return Ok(Built {
            exe: PathBuf::new(),
            source: p.source,
            title: name,
            screenfx_llvm: false,
        });
    }
    if wasi {
        let runtime = tk.runtime_dir()?;
        let lib = gb_devices::device_library(
            &tk.cache_root()?,
            "",
            &runtime,
            Some("wasm32-wasip1"),
            relift_proc::command("cargo"),
        )?;
        let zig = tk.zig().ok_or("wasm32-wasip1 needs zig cc")?;
        let exe = std::env::current_dir()?.join("program.wasm");
        let mut cc = relift_proc::command(zig);
        cc.args([
            "cc",
            "-target",
            "wasm32-wasi",
            "-mcpu=generic",
            "-mtail-call",
            "-std=gnu11",
            "-O2",
            "-ffp-contract=off",
            "-D_WASI_EMULATED_MMAN",
            "-D_GNU_SOURCE",
            "-I.",
        ]);
        for inc in WASI_INCLUDE {
            cc.arg("-I").arg(runtime.join(inc));
        }
        let sources = tk
            .wasi_console_sources(&runtime)
            .into_iter()
            .chain(wasi_platform_sources(&runtime))
            .chain(files)
            .chain(prog)
            .collect::<Vec<_>>();
        cc.current_dir(&out)
            .args(["-lwasi-emulated-mman", "-lwasi-emulated-signal"]);
        tk.wasi_link(&mut cc, &out, &sources, &[lib], &exe)?;
        ui.summary(&Line::new().text(format!("output: {}", exe.display())));
        return Ok(Built {
            exe,
            source: p.source,
            title: name,
            screenfx_llvm: false,
        });
    }
    let platform = if is_color(&rom) { "gbc" } else { "gb" };
    let mut ports = relift_input::native_ports(platform)?;
    if cross.is_some()
        && let Some(t) = relift_input::touchpad_port(platform)
    {
        ports.add_port(t)?;
    }
    let mut mods_section = mods_section;
    mods_section.bundled = mods.bundled_keys();
    let document = |rom: &[u8], mods_section| -> Result<_, BoxError> {
        Ok(relift_stage::handheld_document(
            tk.info(),
            &name,
            from_gb(rom)?,
            tk.settings_section(game_settings.clone()),
            &ports,
            mods_section,
            hack.as_ref(),
        ))
    };
    let mut doc = document(&rom, mods_section.clone()).or_else(|_| {
        let mut fixed = rom.clone();
        if let Some(b) = fixed.get_mut(0x147) {
            *b = 0;
        }
        document(&fixed, mods_section)
    })?;
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    prog.extend(tk.winres(
        &cdir,
        doc.identity.title(&[]).unwrap_or(&name),
        doc.identity.icon.as_ref(),
    )?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let layers = if cfg!(windows) && cross.is_none() {
        &GB_WINDOWS_LAYERS
    } else {
        &GB_LAYERS
    };
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), layers, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {}, {} instructions not lifted, {} in all",
        noun(
            lifted.units.iter().map(|u| u.functions as u64).sum(),
            "function"
        ),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: p.source,
        title: doc.identity.title(&[]).unwrap_or(&name).to_string(),
        screenfx_llvm,
    })
}

/// The identity and save of a Game Boy or Game Boy Color cartridge.
///
/// # Errors
///
/// The header does not decode.
pub fn from_gb(rom: &[u8]) -> Result<(Identity, relift_info::Save), BoxError> {
    let h = Header::parse(effective_header(rom)).map_err(|e| format!("a Game Boy header: {e}"))?;
    let platform = if h.cgb == CgbFlag::DmgOnly {
        "gb"
    } else {
        "gbc"
    };
    let mut names = BTreeMap::new();
    names.insert("default".to_string(), h.title.clone());
    let f = h.mapper.features;
    let save = if f.battery && f.ram && h.layout.ram_bytes > 0 {
        relift_info::Save {
            kind: "raw".into(),
            size: Some(h.layout.ram_bytes as u64),
            location: Some("launcher".into()),
            ..relift_info::Save::default()
        }
    } else {
        relift_info::Save {
            kind: "none".into(),
            ..relift_info::Save::default()
        }
    };
    Ok((
        Identity {
            platform: platform.into(),
            title_id: h.manufacturer.clone(),
            names,
            version: Some(h.version.to_string()),
            ..Identity::default()
        },
        save,
    ))
}

/// The identity a Game Boy or Game Boy Color ROM's header gives.
///
/// # Errors
///
/// The header does not decode.
pub fn rom_identity(rom: &[u8]) -> Result<Identity, BoxError> {
    let h = Header::parse(effective_header(rom)).map_err(|e| format!("ROM header: {e}"))?;
    let platform = if h.cgb_byte & 0x80 != 0 { "gbc" } else { "gb" };
    let mut id = Identity {
        platform: platform.into(),
        title_id: h.manufacturer.clone(),
        version: Some(h.version.to_string()),
        ..Identity::default()
    };
    id.names.insert("default".into(), h.title);
    Ok(id)
}

/// The include paths of the `wasm32-wasip1` program, below the runtime
/// root.
pub const WASI_INCLUDE: &[&str] = &[
    "core",
    "core/include",
    "cpus/sm83",
    "cpus/sm83/include",
    "guests/gb",
    "guests/gb/exact",
    "guests/gb/exact/include",
    "host/wasm",
];

/// The Game Boy sources of the `wasm32-wasip1` program, one per line.
const WASI_SOURCES: &str = include_str!("../../../../runtime/host/wasm/console-gb-sources.txt");

/// The `wasm32-wasip1` program's runtime: the console host and the Game
/// Boy sources, linked with the device library by the stage itself.
pub const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: WASI_INCLUDE,
    sources: &[],
    list: WASI_SOURCES,
    globs: &[],
    external_includes: &[],
};

/// The Game Boy sources of the `wasm32-wasip1` program, below the
/// runtime root `runtime`.
pub fn wasi_platform_sources(runtime: &Path) -> impl Iterator<Item = PathBuf> {
    WASI_SOURCES.lines().map(|src| runtime.join(src))
}

/// The Game Boy runtime: compiled from a copy in the cache, with the
/// device library the program links.
pub const GB_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/sm83", "guests/gb/exact"],
    files: &[
        "guests/gb/gameid.c",
        "guests/gb/ports_gen.c",
        "guests/gb/touchpad.c",
    ],
    mirror: &[
        "core",
        "cpus/sm83",
        "guests/gb",
        "host/android_display.c",
        "host/code_failure.h",
        "host/code_lock.h",
        "host/code_park.h",
        "host/code_swap.h",
        "host/code_threads.h",
        "host/code_trap.h",
        "host/metalfx.m",
        "host/menu_rmlui.cpp",
        "host/android_sdl3.c",
        "host/apple_availability.c",
        "host/audio_sdl3.c",
        "host/data_sdl3.c",
        "host/ios_sdl3.c",
        "host/keep_awake.h",
        "host/keep_awake_win.h",
        "host/opus_libopus.c",
        "host/window_sdl3.c",
        "third_party/renderdoc",
    ],
    lifted_inc: &[
        "core/include",
        "cpus/sm83/include",
        "guests/gb/exact/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/sm83/include",
        "cpus/sm83",
        "guests/gb",
        "guests/gb/exact",
        "guests/gb/exact/include",
    ],
    lifted_opt: LIFTED_OPT,
    release_lifted_opt: Some(LIFTED_OPT),
    lifted_extra_flags: &["-mllvm", "-enable-machine-outliner=always"],
    omit_release_line_tables: true,
    cache: "gb-runtime",
    libraries: Some(devices),
    ..Layers::BASE
};

const GB_WINDOWS_LAYERS: Layers = Layers {
    lifted_extra_flags: &[],
    ..GB_LAYERS
};

fn devices(ctx: &LibraryCtx<'_>) -> Result<Vec<PathBuf>, BoxError> {
    Ok(vec![gb_devices::device_library(
        ctx.cache_root,
        ctx.host_target,
        ctx.rt,
        ctx.triple,
        relift_proc::command("cargo"),
    )?])
}

/// `relift run` of the Game Boy project: builds, then runs the program
/// with its save next to the imported ROM. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wasi_save_marker_uses_the_original_rom_digest() {
        let marker = wasi_save_marker([0x0a; 32]);
        assert!(marker.contains(&format!(
            "export_name(\"relift_save_v1_gb_{}\")",
            "0a".repeat(32)
        )));
        assert_ne!(marker, wasi_save_marker([0x0b; 32]));
    }

    #[test]
    fn wasi_links_the_guest_touchpad_with_the_gb_host() {
        let runtime = Path::new("runtime");
        for src in ["host/wasm/gb.c", "guests/gb/touchpad.c"] {
            let path = runtime.join(src);
            assert_eq!(
                wasi_platform_sources(runtime)
                    .filter(|source| *source == path)
                    .count(),
                1,
                "{src}"
            );
        }
    }

    #[test]
    fn gb_lifted_c_uses_size_optimization_and_machine_outlining() {
        let base = ["-std=c11".to_string(), "-O2".to_string()];
        for release in [false, true] {
            for cross in [false, true] {
                let flags = GB_LAYERS.lifted_flags(&base, release, cross, true);
                assert_eq!(
                    flags
                        .iter()
                        .filter(|f| f.starts_with("-O"))
                        .map(String::as_str)
                        .collect::<Vec<_>>(),
                    ["-Os"],
                    "release={release}, cross={cross}: {flags:?}",
                );
                assert!(
                    flags
                        .windows(2)
                        .any(|f| f == ["-mllvm", "-enable-machine-outliner=always"])
                );
            }
        }
    }

    #[test]
    fn analysis_error_names_the_mapper_and_the_bad_header_field() {
        let mut rom = [0; 0x150];
        rom[0x147] = 1;
        rom[0x148] = 0xff;
        let error = relift_gb_analyze::analyze(&rom).expect_err("invalid size code");
        assert_eq!(
            analysis_error(&rom, &error),
            "could not analyze Game Boy cartridge (mbc1, type 0x01): unsupported: ROM size code $FF"
        );
    }

    #[test]
    fn gb_lifted_c_omits_release_line_tables() {
        let base = ["-O2".to_string()];
        let flags = |release, cross, line_tables| {
            GB_LAYERS.lifted_flags(&base, release, cross, line_tables)
        };
        for line_tables in [false, true] {
            assert!(flags(true, false, line_tables).iter().any(|f| f == "-g0"));
            assert!(
                !flags(true, false, line_tables)
                    .iter()
                    .any(|f| f == "-gline-tables-only")
            );
        }
        assert!(
            flags(false, false, true)
                .iter()
                .any(|f| f == "-gline-tables-only")
        );
        assert!(flags(false, false, false).iter().any(|f| f == "-g0"));
        for release in [false, true] {
            assert!(
                !flags(release, true, true)
                    .iter()
                    .any(|f| f.starts_with("-g"))
            );
        }
        assert!(
            Layers::BASE
                .lifted_flags(&base, true, false, true)
                .iter()
                .any(|f| f == "-gline-tables-only")
        );
    }

    #[test]
    fn mapper_and_devices_share_the_non_interpreter_pin() {
        let host: toml::Table = toml::from_str(include_str!("../../../../Cargo.toml")).unwrap();
        let devices: toml::Table =
            toml::from_str(include_str!("../../devices/Cargo.toml")).unwrap();
        let host = &host["workspace"]["dependencies"]["rustyboi-core"];
        let devices = &devices["dependencies"]["rustyboi-core"];
        assert_eq!(host, devices);
        assert_eq!(host["default-features"].as_bool(), Some(false));
        assert!(host.get("features").is_none());
    }

    #[test]
    fn packaged_devices_select_the_exact_target_without_cargo_sources() {
        let root = std::env::temp_dir().join(format!("gb-devices-{}", std::process::id()));
        let cache = root.join("cache");
        let host = "x86_64-unknown-linux-gnu";
        let rt = root.join("runtime");
        for triple in [None, Some("aarch64-linux-android")] {
            let target = triple.unwrap_or(host);
            let dir = rt.join("lib").join(target);
            std::fs::create_dir_all(&dir).unwrap();
            let lib = dir.join(gb_devices::device_library_name(target.ends_with("-msvc")));
            relift_cache::write_if_changed(&lib, b"!<arch>\n").unwrap();
            assert_eq!(
                gb_devices::device_library(
                    &cache,
                    host,
                    &rt,
                    triple,
                    relift_proc::command("cargo")
                )
                .unwrap(),
                lib
            );
        }
        assert!(
            gb_devices::device_library(
                &cache,
                host,
                &rt,
                Some("wasm32-wasip1"),
                relift_proc::command("cargo")
            )
            .is_err()
        );
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn the_device_library_is_a_lib_only_for_the_msvc_abi() {
        assert_eq!(
            gb_devices::device_library_name(true),
            "relift_gb_devices.lib"
        );
        assert_eq!(
            gb_devices::device_library_name(false),
            "librelift_gb_devices.a"
        );
    }

    #[test]
    fn a_gb_header_gives_platform_title_and_battery_save() {
        let (id, save) = from_gb(&relift_gb_formats::synth::rom(
            &relift_gb_formats::synth::Spec {
                title: "SYNTHGB".into(),
                cart_type: 0x03,
                rom_size: 1,
                ram_size: 2,
                ..relift_gb_formats::synth::Spec::default()
            },
        ))
        .unwrap();
        assert_eq!(
            (id.platform.as_str(), id.names["default"].as_str()),
            ("gb", "SYNTHGB")
        );
        assert_eq!((save.kind.as_str(), save.size), ("raw", Some(0x2000)));
        let (id, save) = from_gb(&relift_gb_formats::synth::rom(
            &relift_gb_formats::synth::Spec {
                cgb: 0x80,
                ..relift_gb_formats::synth::Spec::default()
            },
        ))
        .unwrap();
        assert_eq!(id.platform, "gbc");
        assert_eq!(save.kind, "none");
        assert!(from_gb(&[0; 8]).is_err());
    }

    #[test]
    fn mmm01_prefers_the_effective_menu_header_for_identity_and_save() {
        use relift_gb_formats::synth::{Spec, rom};

        let mut front = rom(&Spec {
            title: "SUBGAME".into(),
            rom_size: 3,
            ..Spec::default()
        });
        let mut menu = rom(&Spec {
            title: "MENU".into(),
            cgb: 0x80,
            cart_type: 0x0D,
            rom_size: 3,
            ram_size: 3,
            ..Spec::default()
        });
        menu[0x14C] = 7;
        menu[0x14D] = relift_gb_formats::checksum::header_checksum(&menu);
        let offset = front.len() - 0x8000;
        front[offset..offset + 0x150].copy_from_slice(&menu[..0x150]);
        for image in [front.clone(), [&front[offset..], &front[..offset]].concat()] {
            let (id, save) = from_gb(&image).unwrap();
            assert_eq!(id.names["default"], "MENU");
            assert_eq!(title(&image), "MENU");
            assert_eq!(id.version.as_deref(), Some("7"));
            assert_eq!(default_model(&image), "cgb");
            assert_eq!(rom_identity(&image).unwrap().platform, "gbc");
            assert_eq!((save.kind.as_str(), save.size), ("raw", Some(0x8000)));
        }
        front[offset + 0x104] ^= 1;
        let (id, save) = from_gb(&front).unwrap();
        assert_eq!(id.names["default"], "SUBGAME");
        assert_eq!(default_model(&front), "dmg");
        assert_eq!(save.kind, "none");
    }

    #[test]
    fn a_header_without_a_known_name_or_the_logo_is_not_a_rom() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../target/tmp")
            .join(format!("gb-is-rom-{}", std::process::id()));
        std::fs::create_dir_all(&d).unwrap();
        let mut rom = vec![0u8; 0x8000];
        rom[0x147] = 0;
        let bin = d.join("x.bin");
        let gb = d.join("x.gb");
        relift_cache::write_if_changed(&bin, &rom).unwrap();
        relift_cache::write_if_changed(&gb, &rom).unwrap();
        assert!(!is_rom(&bin));
        assert!(is_rom(&gb));
        assert!(!is_rom(&d));
        std::fs::remove_dir_all(&d).unwrap();
    }
}
