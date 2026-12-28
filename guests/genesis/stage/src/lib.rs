//! Cartridge import, static dual-CPU build and execution for the Genesis.

use relift_genesis_formats::{Cartridge, MapperKind, RamWidth, System, SystemString};
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{
    BoxError, Built, Entry, Layers, Package, Stage, Toolkit, Ui, WasiHost, WasiRuntime,
};
use std::path::{Path, PathBuf};

/// The Genesis entry in the CLI guest table.
pub const STAGE: Stage = Stage {
    key: "genesis",
    label: "Genesis",
    input: "a cartridge image",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input: is_rom,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for Genesis cartridges yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| {
        let built = build(tk, false, ui)?;
        let status = relift_proc::command(&built.exe).args(args).status()?;
        Ok(status.code().unwrap_or(128))
    },
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: Some(&WASI_RUNTIME),
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The stage and its import routing for the cartridge board's `/M3` strap.
pub const IMPORT_ROUTE: (&Stage, relift_stage::ImportRoute) = (&STAGE, route_import);

fn route_import(path: &Path, explicit: Option<&str>) -> Result<Option<&'static str>, BoxError> {
    if !genesis_slot(path)? {
        return Ok(None);
    }
    match explicit {
        None | Some("genesis") => Ok(Some("sms")),
        Some(_) => Err("Genesis /M3 board metadata does not match the selected guest".into()),
    }
}

fn genesis_slot(path: &Path) -> Result<bool, BoxError> {
    use std::io::Read;

    if !path.extension().and_then(|e| e.to_str()).is_some_and(|e| {
        ["md", "gen", "bin", "smd", "sms"]
            .iter()
            .any(|ext| e.eq_ignore_ascii_case(ext))
    }) {
        return Ok(false);
    }
    let mut name = path.as_os_str().to_owned();
    name.push(".board.toml");
    let name = PathBuf::from(name);
    let file = match std::fs::File::open(&name) {
        Ok(file) => file,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e.into()),
    };
    let mut text = String::new();
    file.take(1025).read_to_string(&mut text)?;
    let table: toml::Table = text
        .parse()
        .map_err(|e| format!("{}: {e}", name.display()))?;
    match (table.len(), table.get("m3").and_then(toml::Value::as_str)) {
        (1, Some("low")) if text.len() <= 1024 => Ok(true),
        (1, Some("floating")) if text.len() <= 1024 => Ok(false),
        _ => Err(format!("{}: invalid Genesis /M3 board descriptor", name.display()).into()),
    }
}

const ROM_FILE: &str = "rom.bin";
const MAX_IMAGE: usize = 0x100_0000 + 512;
const LAYERS: Layers = Layers {
    dirs: &[
        "core",
        "cpus/m68k",
        "cpus/z80",
        "guests/genesis",
        "guests/genesis/run",
    ],
    files: &["guests/sms/psg.c", "guests/sms/vdp.c"],
    lifted_inc: &[
        "core/include",
        "cpus/m68k/include",
        "cpus/z80/include",
        "guests/genesis",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/m68k/include",
        "cpus/m68k",
        "cpus/z80/include",
        "cpus/z80",
        "guests/genesis",
        "guests/genesis/run",
        "guests/sms",
    ],
    cache: "genesis-runtime",
    ..Layers::BASE
};

/// The two CPUs switch stacks on a JSPI host.
pub const WASI_RUNTIME: WasiRuntime<'static> = WasiRuntime {
    include: LAYERS.rt_inc,
    sources: &[],
    list: include_str!("../../../../runtime/host/wasm/genesis-sources.txt"),
    globs: &["guests/genesis/*.c"],
    external_includes: &[],
};

fn parse(bytes: &[u8]) -> Result<Cartridge, BoxError> {
    if bytes.len() > MAX_IMAGE {
        return Err("Genesis image exceeds the address space".into());
    }
    let c = Cartridge::parse(bytes, None)?;
    if c.system != System::Genesis
        || !matches!(
            c.header.system_string,
            SystemString::Genesis | SystemString::MegaDrive | SystemString::Ssf
        )
    {
        return Err("expected a Genesis or Mega Drive cartridge".into());
    }
    if c.rom.len() > 0x100_0000 {
        return Err("Genesis ROM exceeds the address space".into());
    }
    Ok(c)
}

fn image(path: &Path) -> Result<Vec<u8>, BoxError> {
    use std::io::Read;
    let mut bytes = Vec::new();
    std::fs::File::open(path)?
        .take(MAX_IMAGE as u64 + 1)
        .read_to_end(&mut bytes)?;
    parse(&bytes)?;
    Ok(bytes)
}

fn is_rom(path: &Path) -> bool {
    path.extension().and_then(|e| e.to_str()).is_some_and(|e| {
        ["md", "gen", "bin", "smd"]
            .iter()
            .any(|ext| e.eq_ignore_ascii_case(ext))
    }) && path.is_file()
        && image(path).is_ok()
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = image(path)?;
    let source = relift_stage::canonical(path)?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(ROM_FILE), &bytes)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&bytes));
    let title = path.file_stem().and_then(|s| s.to_str()).unwrap_or("game");
    let text = format!(
        "[game]\nguest = \"genesis\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string())
    );
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} into {}{}, {}",
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

fn project(tk: &dyn Toolkit) -> Result<(Cartridge, String), BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let input = tk.cartridge(g, ROM_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let cart = parse(&input.bytes)?;
    Ok((
        cart,
        g.get("title")
            .and_then(|v| v.as_str())
            .unwrap_or_default()
            .to_owned(),
    ))
}

fn launcher(cart: &Cartridge, title: &str, entry: Entry) -> Result<String, BoxError> {
    let mut battery = false;
    let mut memory = String::new();
    if let Some(d) = cart.header.ram() {
        if d.eeprom {
            return Err("Genesis: serial EEPROM cartridge not supported".into());
        }
        let size = d
            .size_bytes
            .filter(|_| d.end < 0x40_0000)
            .ok_or("Genesis: invalid SRAM window")?;
        let lanes = match d.width {
            RamWidth::Even => "EVEN",
            RamWidth::Odd => "ODD",
            RamWidth::Word => "WORD",
        };
        memory = format!(
            ", .sram_lanes=MD_SRAM_{lanes}, .sram_size={size}u, .sram_start={}u, .sram_end={}u",
            d.start, d.end
        );
        battery = d.saves;
    }
    let (header, sig, init) = match entry {
        Entry::Main => ("", "int main", ""),
        Entry::Android => (
            "#include <relift/android.h>",
            "__attribute__((visibility(\"default\"))) int SDL_main",
            "rl_android_init(); rl_settings_set_app(\"relift\");",
        ),
        Entry::Ios => (
            "#include <relift/ios.h>",
            "int rl_ios_main",
            "rl_ios_init(); rl_settings_set_app(\"relift\");",
        ),
    };
    let region = cart.header.region.preferred();
    let pal = region.pal();
    let japan = region.domestic();
    let ssf2 = cart.mapper.kind == MapperKind::Ssf2;
    let len = cart.rom.len();
    let title = relift_guest::c_string(title);
    let id = relift_stage::hex(&relift_stage::sha256(&cart.rom));
    Ok(format!(
        r#"#include "genesismain.h"
#include <relift/finish.h>
#include <relift/settings.h>
#include <string.h>
{header}
RL_TEXT_BOUNDS_DEFINE()
extern const uint8_t md_rom[];
extern int relift_info_main(void);
extern void md_program(md_machine_config *);
{sig}(int argc, char **argv) {{
    {init}
    if (argc > 1 && !strcmp(argv[1], "--relift-info")) return rl_finish_main(relift_info_main());
    md_machine_config cfg = {{.pal={pal}, .japan={japan}, .cart={{.rom=md_rom, .rom_size={len}u, .ssf2={ssf2}{memory}}}}};
    md_program(&cfg);
    return rl_finish_main(md_main(&cfg, {title}, "genesis-{id}", {battery}, argc, argv));
}}
"#
    ))
}

fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let (cart, title) = project(tk)?;
    let (name, host_out) = tk.project_out()?;
    let out = if tk.wasi() {
        host_out.with_file_name("wasm32-wasip1")
    } else {
        tk.prepare_cross(&name, 0)?;
        match tk.cross_name() {
            Some(c) => host_out.with_file_name(c),
            None => host_out,
        }
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({title}, {} bytes)",
        cart.rom.len()
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let main = launcher(&cart, &title, tk.entry())?;
    let lifted = relift_genesis::lift(&cart.rom)?;
    let mut files = Vec::new();
    for u in &lifted.units {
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
    let n = lifted.units.iter().map(|u| u.instructions as u64).sum();
    ui.done(row, Line::new().text(noun(n, "instruction")));
    relift_cache::write_if_changed(&cdir.join(ROM_FILE), &cart.rom)?;
    let mut prog = Vec::new();
    for (n, text) in [
        (
            "rom.c",
            relift_guest::blob::blob_c("md_rom", "c/rom.bin", &cart.rom),
        ),
        ("program.c", lifted.program_c),
        ("launcher.c", main),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let game_settings = tk.game_settings()?;
    if tk.wasi() {
        prog.push(tk.wasi_settings(&cdir, &game_settings)?);
        let path = cdir.join("wasm_save_id.c");
        relift_cache::write_if_changed(
            &path,
            tk.wasi_save_marker(STAGE.key, &cart.rom).as_bytes(),
        )?;
        prog.push(path);
        let exe = tk.compile_wasi((&out, &files, &prog), WasiHost::Jspi, &WASI_RUNTIME)?;
        ui.summary(&Line::new().text(exe.as_ref().map_or_else(
            || relift_stage::stopped_at_c(&out),
            |p| format!("output: {}", p.display()),
        )));
        return Ok(Built {
            exe: exe.unwrap_or_default(),
            source: PathBuf::new(),
            title,
            screenfx_llvm: false,
        });
    }
    let mut doc = tk.document(
        &title,
        STAGE.key,
        game_settings.clone(),
        &relift_input::native_ports(STAGE.key)?,
    );
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let label = doc.identity.title(&[]).unwrap_or(&title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} in {}",
        exe.display(),
        duration(ui.elapsed())
    )));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: label,
        screenfx_llvm,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn serial_save_is_not_a_parallel_sram_window() {
        let mut image = vec![0; 0x8000];
        image[0x100..0x110].copy_from_slice(b"SEGA MEGA DRIVE ");
        image[0x1a4..0x1a8].copy_from_slice(&0x7fffu32.to_be_bytes());
        image[0x1b0..0x1b4].copy_from_slice(b"RA\xe8\x40");
        image[0x1b4..0x1b8].copy_from_slice(&0x20_0001u32.to_be_bytes());
        image[0x1b8..0x1bc].copy_from_slice(&0x20_00ffu32.to_be_bytes());
        let source = |rom: &[u8]| launcher(&parse(rom).unwrap(), "sample", Entry::Main);
        assert!(source(&image).unwrap_err().to_string().contains("EEPROM"));
        image[0x1b2..0x1b4].copy_from_slice(&[0xf8, 0x20]);
        assert!(source(&image).unwrap().contains(".sram_size=128u"));
    }
}
