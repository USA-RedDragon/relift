//! The Commodore 64 stage: `relift import` of a program, tape, disk or
//! cartridge image, `relift build` of a native program from it, and
//! `relift run`.
//!
//! The import takes a PRG, a P00, a T64 (its first file), a D64 (its first
//! program) or a type 0 CRT, copies it into the project's import directory
//! and writes `relift.toml` with `guest = "c64"`. The firmware is the
//! user's: `kernal`, `basic` and `chargen` in `[game]` of `relift.toml` name
//! the KERNAL (8192 bytes), BASIC (8192 bytes) and character generator
//! (4096 bytes) images, which the import and the build copy into the import
//! directory beside the game and check against `kernal_sha256`,
//! `basic_sha256` and `chargen_sha256` when the project has them. No ROM is
//! shipped. The KERNAL and BASIC are discovered and lifted like the game
//! (`relift-c64-analyze`, `relift-c64`); a build without a KERNAL stops with
//! a message, as a cartridge in Ultimax mode is the one program that has
//! none. `model = "ntsc"` in `[game]` selects the NTSC machine, PAL is the
//! default.
//!
//! A program or disk or tape file is not run by the machine's own loader
//! yet: there is no 1541 or datasette, so the runtime places the file in RAM
//! the way `LOAD` would once the KERNAL has reached the BASIC prompt and
//! starts it there. Discovery misses are written to `unresolved.txt`; the
//! program stops with a report if it reaches one, never interprets.

use std::path::{Path, PathBuf};

use relift_c64::program::{self, Program};
use relift_c64_analyze::{CartError, Config, Image};
use relift_c64_formats::{Cartridge, ChipKind, Kind, Prg};
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "c64",
    label: "Commodore 64",
    input: "a PRG, P00, T64, D64 or CRT image",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for Commodore 64 programs yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| check_original(tk)),
    wasi: None,
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    program_check: None,
    mod_includes: None,
    system_data: None,
};

/// The image's file name in the import directory.
const ROM_FILE: &str = "rom.bin";

/// The size of the KERNAL and BASIC images.
const ROM_8K: usize = 0x2000;

/// The size of the character generator image.
const CHARGEN_LEN: usize = 0x1000;

/// The runtime directories the program compiles, below the runtime root.
const LAYERS: [&str; 7] = [
    "core",
    "cpus/mos6502",
    "chips/cia",
    "chips/vic2",
    "chips/sid",
    "guests/c64",
    "guests/c64/run",
];

const C64_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/mos6502/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/mos6502/include",
        "cpus/mos6502",
        "chips/cia",
        "chips/vic2",
        "chips/sid",
        "guests/c64",
        "guests/c64/run",
    ],
    lifted_opt: "-O1",
    cache: "c64-runtime",
    ..Layers::BASE
};

/// The kinds of file the import takes.
const KINDS: [Kind; 5] = [Kind::Prg, Kind::P00, Kind::T64, Kind::D64, Kind::Crt];

/// One firmware image of the user's: its `[game]` key, its file in the
/// import directory and its size.
struct Firmware {
    key: &'static str,
    file: &'static str,
    len: usize,
}

const KERNAL: Firmware = Firmware {
    key: "kernal",
    file: "kernal.bin",
    len: ROM_8K,
};

const BASIC: Firmware = Firmware {
    key: "basic",
    file: "basic.bin",
    len: ROM_8K,
};

const CHARGEN: Firmware = Firmware {
    key: "chargen",
    file: "chargen.bin",
    len: CHARGEN_LEN,
};

fn kind_of_path(path: &Path) -> Option<Kind> {
    let ext = path.extension()?.to_str()?;
    Kind::from_name(ext).filter(|k| KINDS.contains(k))
}

/// Whether `path` is a Commodore 64 image: a `.prg`, `.p00`, `.t64`, `.d64`
/// or `.crt` file the format reader takes.
#[must_use]
pub fn is_rom(path: &Path) -> bool {
    let Some(kind) = kind_of_path(path) else {
        return false;
    };
    path.is_file()
        && std::fs::read(path)
            .is_ok_and(|bytes| relift_c64_formats::Image::parse(&bytes, Some(kind)).is_ok())
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn sha_hex(bytes: &[u8]) -> String {
    relift_stage::hex(&relift_stage::sha256(bytes))
}

/// The program an image starts and the cartridge it holds.
struct Contents {
    prg: Option<Prg>,
    cart: Option<Cartridge>,
}

fn contents(bytes: &[u8], kind: Kind, what: &str) -> Result<Contents, BoxError> {
    let image =
        relift_c64_formats::Image::parse(bytes, Some(kind)).map_err(|e| format!("{what}: {e}"))?;
    let prg = image.program().map_err(|e| format!("{what}: {e}"))?;
    let cart = match image {
        relift_c64_formats::Image::Crt(c) => Some(c),
        _ => None,
    };
    if prg.is_none() && cart.is_none() {
        return Err(format!("{what}: the image holds no program").into());
    }
    Ok(Contents { prg, cart })
}

/// `relift import` of the image at `path` into the project in the working
/// directory.
///
/// # Errors
///
/// The image cannot be read or is not a program, tape, disk or cartridge
/// image the reader takes, or the import directory or `relift.toml` cannot be
/// written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let kind = kind_of_path(path).ok_or_else(|| {
        format!(
            "{}: not a .prg, .p00, .t64, .d64 or .crt file",
            path.display()
        )
    })?;
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let found = contents(&bytes, kind, &path.display().to_string())?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &bytes)?;
    let source = relift_stage::canonical(path)?;
    let sha = sha_hex(&bytes);
    let title = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("game")
        .to_string();
    let text = format!(
        "# The project file, written by relift import.\n# Name the KERNAL, BASIC and character ROM images you own with\n# kernal = \"FILE\", basic = \"FILE\" and chargen = \"FILE\" below.\n\n[game]\nguest = \"c64\"\nkind = \"{}\"\nmodel = \"pal\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        kind.name(),
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let manifest = Path::new("relift.toml");
    let wrote = tk.write_stub(manifest, &text)?;
    stage_named_roms(tk, manifest, &out)?;
    let what = match (&found.prg, &found.cart) {
        (_, Some(c)) => format!("{}, cartridge type {}", kind.name(), c.hardware.0),
        (Some(p), _) => format!("{}, {} bytes at ${:04X}", kind.name(), p.data.len(), p.load),
        _ => kind.name().to_string(),
    };
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({what}), into {}{}, {}",
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

fn game_dir(tk: &dyn Toolkit, g: &toml::Value) -> Result<PathBuf, BoxError> {
    tk.import_dir_of(g.as_table())
}

/// The firmware image `fw` names in `[game]` `g`: copied into the import
/// directory `dir` like the game file and checked against its
/// `<key>_sha256`, or the copy of an earlier build when the named file is
/// gone, or `None` when the project names none.
fn read_firmware(g: &toml::Value, dir: &Path, fw: &Firmware) -> Result<Option<Vec<u8>>, BoxError> {
    let staged = dir.join(fw.file);
    let pin = g
        .get(format!("{}_sha256", fw.key))
        .map(|v| {
            v.as_str()
                .filter(|p| p.len() == 64 && p.bytes().all(|b| b.is_ascii_hexdigit()))
                .ok_or(format!(
                    "relift.toml: game.{}_sha256 must be 64 hex digits",
                    fw.key
                ))
        })
        .transpose()?;
    let named = g
        .get(fw.key)
        .map(|v| {
            v.as_str().filter(|p| !p.is_empty()).ok_or(format!(
                "relift.toml: game.{} must be the nonempty path of a ROM image",
                fw.key
            ))
        })
        .transpose()?;
    let bytes = match named {
        Some(path) => match std::fs::read(path) {
            Ok(b) => {
                std::fs::create_dir_all(dir)?;
                relift_cache::write_if_changed(&staged, &b)?;
                b
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound && staged.is_file() => {
                std::fs::read(&staged).map_err(|e| format!("{}: {e}", staged.display()))?
            }
            Err(e) => return Err(format!("relift.toml: game.{} {path}: {e}", fw.key).into()),
        },
        None if staged.is_file() => {
            std::fs::read(&staged).map_err(|e| format!("{}: {e}", staged.display()))?
        }
        None => return Ok(None),
    };
    if bytes.len() != fw.len {
        return Err(format!(
            "relift.toml: game.{} is {} bytes, a {} image has {}",
            fw.key,
            bytes.len(),
            fw.key.to_uppercase(),
            fw.len
        )
        .into());
    }
    if pin.is_some_and(|p| !p.eq_ignore_ascii_case(&sha_hex(&bytes))) {
        return Err(format!(
            "relift.toml: game.{} does not match game.{}_sha256",
            fw.key, fw.key
        )
        .into());
    }
    Ok(Some(bytes))
}

/// At import: the firmware a `relift.toml` already names is copied into the
/// import directory, as the build would.
fn stage_named_roms(tk: &dyn Toolkit, manifest: &Path, dir: &Path) -> Result<(), BoxError> {
    let Ok(table) = tk.merged(manifest) else {
        return Ok(());
    };
    let Some(g) = table.get("game") else {
        return Ok(());
    };
    for fw in [&KERNAL, &BASIC, &CHARGEN] {
        if g.get(fw.key).is_some() {
            read_firmware(g, dir, fw)?;
        }
    }
    Ok(())
}

/// The project: the image's contents, the user's firmware and the settings.
struct Project {
    bytes: Vec<u8>,
    contents: Contents,
    kernal: Option<Vec<u8>>,
    basic: Option<Vec<u8>>,
    chargen: Option<Vec<u8>>,
    ntsc: bool,
    title: String,
}

fn check_original(tk: &mut dyn Toolkit) -> Result<(), BoxError> {
    project(tk).map(drop)
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let s = |k: &str| g.get(k).and_then(|v| v.as_str()).map(String::from);
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let bytes = input.bytes;
    let kind = match s("kind") {
        Some(k) => Kind::from_name(&k)
            .filter(|k| KINDS.contains(k))
            .ok_or_else(|| format!("relift.toml: kind {k:?} is not prg, p00, t64, d64 or crt"))?,
        None => Kind::guess(&bytes).map_err(|e| format!("game.rom: {e}"))?,
    };
    let contents = contents(&bytes, kind, "game.rom")?;
    let ntsc = match s("model").as_deref() {
        Some("ntsc") => true,
        Some("pal") | None => false,
        Some(o) => return Err(format!("relift.toml: model {o:?} is not pal or ntsc").into()),
    };
    let dir = game_dir(tk, g)?;
    Ok(Project {
        kernal: read_firmware(g, &dir, &KERNAL)?,
        basic: read_firmware(g, &dir, &BASIC)?,
        chargen: read_firmware(g, &dir, &CHARGEN)?,
        bytes,
        contents,
        ntsc,
        title: s("title").unwrap_or_default(),
    })
}

fn image(p: &Project) -> Result<Image, BoxError> {
    let mut img = Image::new();
    if let Some(k) = &p.kernal {
        img = img.with_kernal(k);
    }
    if let Some(b) = &p.basic {
        img = img.with_basic(b);
    }
    if let Some(c) = &p.chargen {
        img = img.with_char(c);
    }
    if let Some(prg) = &p.contents.prg {
        img = img.with_prg(prg);
    }
    if let Some(cart) = &p.contents.cart {
        img = img.with_cartridge(cart).map_err(|e| match e {
            CartError::Hardware(t) => {
                format!("cartridge type {t} is not supported yet: only type 0 runs")
            }
            CartError::Off => "the cartridge's EXROM and GAME lines leave it off".to_string(),
            CartError::Chip { load, len } => {
                format!(
                    "a cartridge ROM packet of {len} bytes at ${load:04X} is neither ROML nor ROMH"
                )
            }
        })?;
    }
    if p.kernal.is_none() && !img.ultimax() {
        return Err("no KERNAL: name your KERNAL ROM image (8192 bytes) with kernal = \"FILE\" in [game] of relift.toml; relift ships none".into());
    }
    if p.basic.is_none() && p.contents.prg.is_some() {
        return Err("no BASIC: name your BASIC ROM image (8192 bytes) with basic = \"FILE\" in [game] of relift.toml; a program starts through it".into());
    }
    Ok(img)
}

fn blob_file(
    cdir: &Path,
    name: &str,
    symbol: &str,
    bytes: &[u8],
    prog: &mut Vec<PathBuf>,
) -> Result<(), BoxError> {
    relift_cache::write_if_changed(&cdir.join(format!("{name}.bin")), bytes)?;
    let path = cdir.join(format!("{name}.c"));
    relift_cache::write_if_changed(
        &path,
        relift_guest::blob::blob_c(symbol, &format!("c/{name}.bin"), bytes).as_bytes(),
    )?;
    prog.push(path);
    Ok(())
}

fn data_c(
    p: &Project,
    entry: relift_guest::Entry,
    chips: &[(u16, u16, usize)],
    prg: Option<&Prg>,
    cart: Option<&Cartridge>,
) -> String {
    use std::fmt::Write as _;
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"c64main.h\"\n",
    );
    for sym in ["kernal", "basic", "chargen"] {
        let _ = writeln!(s, "extern const uint8_t rl_c64_{sym}[];");
    }
    s.push_str("extern const uint8_t rl_c64_prg[];\n");
    for i in 0..chips.len() {
        let _ = writeln!(s, "extern const uint8_t rl_c64_chip_{i}[];");
    }
    s.push_str(
        "extern const rl_unit *const rl_c64_guest_units[];\nextern const uint32_t rl_c64_guest_unit_count;\nextern const rl_c64_guest_banked rl_c64_guest_banked_units[];\nextern const uint32_t rl_c64_guest_banked_count;\n",
    );
    s.push_str("static const rl_c64_crt_chip chips[] = {\n");
    for (i, (bank, load, size)) in chips.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{{bank}u, 0x{load:04X}u, {size}u, rl_c64_chip_{i}}},"
        );
    }
    if chips.is_empty() {
        s.push_str("    {0u, 0u, 0u, NULL},\n");
    }
    s.push_str("};\nRL_TEXT_BOUNDS_DEFINE()\nextern int relift_info_main(void);\n");
    let mobile = |s: &mut String, header: &str, sig: &str, init: &str| {
        let _ = write!(
            s,
            "#include <relift/{header}>\n#include <relift/settings.h>\n{sig}\n{{\n    {init}();\n    rl_settings_set_app(\"relift\");\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n"
        );
    };
    match entry {
        relift_guest::Entry::Android => mobile(
            &mut s,
            "android.h",
            "__attribute__((visibility(\"default\"))) int SDL_main(int argc, char **argv)",
            "rl_android_init",
        ),
        relift_guest::Entry::Ios => mobile(
            &mut s,
            "ios.h",
            "int rl_ios_main(int argc, char **argv)",
            "rl_ios_init",
        ),
        relift_guest::Entry::Main => s.push_str(
            "int main(int argc, char **argv)\n{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n",
        ),
    }
    let (ctype, exrom, game) = cart.map_or((0u16, true, true), |c| (c.hardware.0, c.exrom, c.game));
    let _ = write!(
        s,
        "    rl_c64_program prog = {{\n        {title},\n        {ntsc},\n        {kernal}, {basic}, {chargen},\n        {prg}, {prg_len}u,\n        {has_cart}, {ctype}u, {exrom}, {game},\n        chips, {chip_count}u,\n        rl_c64_guest_units, rl_c64_guest_unit_count,\n        rl_c64_guest_banked_units, rl_c64_guest_banked_count,\n    }};\n    return rl_finish_main(rl_c64_main(&prog, argc, argv));\n}}\n",
        title = relift_guest::c_string(&p.title),
        ntsc = u8::from(p.ntsc),
        kernal = if p.kernal.is_some() {
            "rl_c64_kernal"
        } else {
            "NULL"
        },
        basic = if p.basic.is_some() {
            "rl_c64_basic"
        } else {
            "NULL"
        },
        chargen = if p.chargen.is_some() {
            "rl_c64_chargen"
        } else {
            "NULL"
        },
        prg = if prg.is_some() { "rl_c64_prg" } else { "NULL" },
        prg_len = prg.map_or(0, |x| x.data.len() + 2),
        has_cart = u8::from(cart.is_some()),
        exrom = u8::from(exrom),
        game = u8::from(game),
        chip_count = chips.len(),
    );
    s
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, no KERNAL, a target whose tools are missing, or a failed
/// compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(tk)?;
    let img = image(&p)?;
    let (name, host_out) = tk.project_out()?;
    tk.prepare_cross(&name, 0)?;
    let out = match tk.cross_name() {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {} bytes, {}, {})",
        p.title,
        p.bytes.len(),
        if p.ntsc { "NTSC" } else { "PAL" },
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let report = relift_c64_analyze::analyze(&img, &[], Config::default());
    let mut identity = p.bytes.clone();
    for rom in [&p.kernal, &p.basic].into_iter().flatten() {
        identity.extend_from_slice(rom);
    }
    let lifted = program::lift(&report.code, relift_stage::sha256(&identity), img.ultimax());
    let mut files = Vec::new();
    for u in std::iter::once(&lifted.entries).chain(&lifted.code) {
        let udir = cdir.join(&u.dir);
        std::fs::create_dir_all(&udir)?;
        for f in &u.output.files {
            let path = udir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
        relift_cache::write_if_changed(
            &udir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
    }
    let mut list = String::new();
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "{:02x}:{:04x}  {}\n",
            u.at.src, u.at.addr, u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    let mut misses = String::new();
    if report.truncated {
        misses.push_str("discovery stopped at its step budget\n");
    }
    for (a, kinds) in &report.unresolved {
        misses.push_str(&format!("{:02x}:{:04x}  {kinds:?}\n", a.src, a.addr));
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), misses.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} sources, {} not lifted, {} unresolved",
            noun(report.code.len() as u64, "instruction"),
            report.sources.len(),
            lifted.unlifted.len(),
            report.unresolved.len()
        )),
    );
    let desc = Program {
        title: &p.title,
        entry: tk.entry(),
        ultimax: img.ultimax(),
    };
    let mut prog = Vec::new();
    let program_c = cdir.join("program.c");
    relift_cache::write_if_changed(&program_c, program::program_c(&desc, &lifted).as_bytes())?;
    prog.push(program_c);
    let firmware = [
        ("kernal", &p.kernal),
        ("basic", &p.basic),
        ("chargen", &p.chargen),
    ];
    for (n, rom) in firmware {
        if let Some(rom) = rom {
            blob_file(&cdir, n, &format!("rl_c64_{n}"), rom, &mut prog)?;
        }
    }
    let prg = p.contents.prg.as_ref();
    if let Some(x) = prg {
        blob_file(&cdir, "prg", "rl_c64_prg", &x.to_bytes(), &mut prog)?;
    }
    let mut chips = Vec::new();
    if let Some(c) = &p.contents.cart {
        for chip in c.chips.iter().filter(|k| k.kind == ChipKind::Rom) {
            let i = chips.len();
            blob_file(
                &cdir,
                &format!("chip_{i}"),
                &format!("rl_c64_chip_{i}"),
                &chip.data,
                &mut prog,
            )?;
            chips.push((chip.bank, chip.load, chip.data.len()));
        }
    }
    let data = cdir.join("c64data.c");
    relift_cache::write_if_changed(
        &data,
        data_c(&p, tk.entry(), &chips, prg, p.contents.cart.as_ref()).as_bytes(),
    )?;
    prog.push(data);
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "c64",
        game_settings.clone(),
        &relift_input::PortSet::default(),
    );
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &C64_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} instructions, {} not lifted, {} transfers unresolved, {} in all",
        report.code.len(),
        lifted.unlifted.len(),
        report.unresolved.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: label,
        screenfx_llvm,
    })
}

/// `relift run`: builds, then runs the program with `args`. Returns the
/// exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("relift-c64-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn a_prg_file_is_an_input_and_other_names_are_not() {
        let dir = scratch("input");
        let good = dir.join("a.prg");
        relift_cache::write_if_changed(&good, &[0x01, 0x08, 0x60]).unwrap();
        let short = dir.join("b.prg");
        relift_cache::write_if_changed(&short, &[0x01]).unwrap();
        let other = dir.join("c.bin");
        relift_cache::write_if_changed(&other, &[0x01, 0x08, 0x60]).unwrap();
        let tape = dir.join("d.tap");
        relift_cache::write_if_changed(&tape, b"C64-TAPE-RAW\x00\x00\x00\x00\x00\x00\x00\x00")
            .unwrap();
        assert!(is_rom(&good));
        assert!(!is_rom(&short));
        assert!(!is_rom(&other));
        assert!(!is_rom(&tape));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_firmware_image_of_the_wrong_size_is_refused() {
        let dir = scratch("firmware");
        let rom = dir.join("k.rom");
        relift_cache::write_if_changed(&rom, &[0u8; 100]).unwrap();
        let g: toml::Value =
            toml::from_str(&format!("kernal = {}", quote(&rom.display().to_string()))).unwrap();
        let err = read_firmware(&g, &dir.join("import"), &KERNAL).unwrap_err();
        assert!(err.to_string().contains("8192"), "{err}");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_named_firmware_is_staged_and_pinned() {
        let dir = scratch("staged");
        let rom = dir.join("k.rom");
        let bytes = vec![7u8; ROM_8K];
        relift_cache::write_if_changed(&rom, &bytes).unwrap();
        let import = dir.join("import");
        let text = format!(
            "kernal = {}\nkernal_sha256 = \"{}\"",
            quote(&rom.display().to_string()),
            sha_hex(&bytes)
        );
        let g: toml::Value = toml::from_str(&text).unwrap();
        assert_eq!(
            read_firmware(&g, &import, &KERNAL).unwrap(),
            Some(bytes.clone())
        );
        assert_eq!(std::fs::read(import.join("kernal.bin")).unwrap(), bytes);
        let bad: toml::Value = toml::from_str(&format!(
            "kernal = {}\nkernal_sha256 = \"{}\"",
            quote(&rom.display().to_string()),
            "0".repeat(64)
        ))
        .unwrap();
        assert!(read_firmware(&bad, &import, &KERNAL).is_err());
        let none: toml::Value = toml::from_str("title = \"x\"").unwrap();
        assert_eq!(read_firmware(&none, &import, &KERNAL).unwrap(), Some(bytes));
        assert_eq!(
            read_firmware(&none, &dir.join("empty"), &KERNAL).unwrap(),
            None
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_build_without_a_kernal_says_so() {
        let p = Project {
            bytes: vec![1, 8, 0x60],
            contents: contents(&[1, 8, 0x60], Kind::Prg, "x").unwrap(),
            kernal: None,
            basic: None,
            chargen: None,
            ntsc: false,
            title: String::new(),
        };
        let err = image(&p).unwrap_err();
        assert!(err.to_string().contains("no KERNAL"), "{err}");
    }
}
