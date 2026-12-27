//! Imports Sega CD discs and builds a native runner with the user's BIOS.

mod disc;

use std::fmt::Write as _;
use std::io;
use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration};
use relift_segacd_formats::{Disc, Region};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

/// The Sega CD guest's command-line stage.
pub const STAGE: Stage = Stage {
    key: "segacd",
    label: "Sega CD",
    input: "an ISO, BIN, CUE or CHD Sega CD disc",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported by Sega CD yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| {
        let built = build(tk, false, ui)?;
        let status = relift_proc::command(&built.exe).args(args).status()?;
        Ok(status.code().unwrap_or(128))
    },
    check_original: Some(|tk| {
        let p = project(tk)?;
        p.check_pin(&disc::pack(&p.disc, io::sink())?)
    }),
    wasi: None,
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

const LAYERS: Layers = Layers {
    dirs: &[
        "core",
        "cpus/m68k",
        "cpus/z80",
        "guests/genesis",
        "guests/genesis/run",
        "guests/segacd",
        "guests/segacd/run",
    ],
    files: &["guests/sms/psg.c", "guests/sms/vdp.c"],
    lifted_inc: &[
        "core/include",
        "cpus/m68k/include",
        "guests",
        "guests/genesis",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/m68k/include",
        "cpus/m68k",
        "cpus/z80/include",
        "cpus/z80",
        "guests",
        "guests/genesis",
        "guests/genesis/run",
        "guests/sms",
        "guests/segacd",
        "guests/segacd/run",
    ],
    cache: "segacd-runtime",
    ..Layers::BASE
};

/// Whether the input is a disc with a Sega CD boot header.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    path.extension()
        .and_then(|s| s.to_str())
        .is_some_and(|ext| {
            ["iso", "bin", "cue", "chd"]
                .iter()
                .any(|e| e.eq_ignore_ascii_case(ext))
        })
        && relift_stage::canonical(path).is_ok_and(|source| disc::open(&source).is_ok())
}

fn value(s: &str) -> toml::Value {
    toml::Value::String(s.into())
}

fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let source = relift_stage::canonical(path)?;
    let (disc, header) = disc::open(&source)?;
    let source = source.to_str().ok_or("Sega CD disc path is not UTF-8")?;
    let manifest = Path::new("relift.toml");
    let old = if manifest.is_file() {
        tk.merged(manifest)?
    } else {
        toml::Table::new()
    };
    let game = old.get("game").and_then(toml::Value::as_table);
    if game.is_some_and(|g| {
        g.get("guest").and_then(toml::Value::as_str) != Some(STAGE.key)
            || g.get("disc").and_then(toml::Value::as_str) != Some(source)
    }) {
        return Err("relift.toml describes a different input; import into a new project".into());
    }
    let pin = disc::pack(&disc, io::sink())?;
    if game
        .and_then(|g| g.get("disc_sha256"))
        .and_then(toml::Value::as_str)
        .is_some_and(|expected| !expected.eq_ignore_ascii_case(&pin))
    {
        return Err("Sega CD disc does not match game.disc_sha256".into());
    }
    let dir = tk.import_dir_of(game)?;
    std::fs::create_dir_all(&dir)?;
    let title = if header.overseas_name.is_empty() {
        path.file_stem()
            .and_then(|s| s.to_str())
            .unwrap_or("Sega CD")
    } else {
        &header.overseas_name
    };
    let text = format!(
        "[game]\nguest = \"segacd\"\ntitle = {}\nimport_dir = {}\ndisc = {}\ndisc_sha256 = \"{pin}\"\n",
        value(title),
        value(&tk.import_dir_value(&dir)?),
        value(source)
    );
    tk.write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title}, {} tracks, {}",
        disc.tracks().len(),
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    disc: Disc,
    pin: Option<String>,
    bios: Vec<u8>,
    title: String,
    region: Region,
}

impl Project {
    fn check_pin(&self, found: &str) -> Result<(), BoxError> {
        if self
            .pin
            .as_ref()
            .is_some_and(|expected| !expected.eq_ignore_ascii_case(found))
        {
            return Err("Sega CD disc does not match game.disc_sha256".into());
        }
        Ok(())
    }
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let manifest = tk.manifest()?;
    let g = manifest.get("game").ok_or("relift.toml has no [game]")?;
    let text = |key| {
        g.get(key)
            .map(|v| {
                v.as_str()
                    .ok_or_else(|| format!("game.{key} must be a string"))
            })
            .transpose()
    };
    let path = match tk.original("disc") {
        Some(path) => path,
        None => PathBuf::from(
            text("disc")?
                .ok_or("relift.toml has no game.disc; use relift import or --original disc")?,
        ),
    };
    let (disc, header) = disc::open(&path)?;
    let dir = tk.project_import_dir()?;
    let file = relift_stage::system_file_with(tk.system_file("bios").as_deref(), g, &dir, "bios")?
        .ok_or("Sega CD requires a 128 KiB BIOS from your console: set game.bios or use --system-file bios PATH")?;
    let region = match text("region")? {
        None => header.regions.first().copied().unwrap_or(Region::Usa),
        Some("usa") => Region::Usa,
        Some("japan") => Region::Japan,
        Some("europe") => Region::Europe,
        Some(_) => return Err("Sega CD game.region must be usa, japan or europe".into()),
    };
    Ok(Project {
        disc,
        pin: text("disc_sha256")?.map(String::from),
        bios: file.bytes,
        title: text("title")?.unwrap_or("Sega CD").into(),
        region,
    })
}

fn launcher(p: &Project, disc_name: &str, id: &str) -> String {
    let mut toc_rows = String::new();
    for t in p.disc.tracks() {
        let _ = writeln!(
            toc_rows,
            "    {{ {}, {} }},",
            t.start,
            u8::from(t.kind.is_data())
        );
    }
    let n = p.disc.tracks().len();
    let lead = p.disc.lead_out();
    let title = relift_guest::c_string(&p.title);
    let pal = p.region == Region::Europe;
    let japan = p.region == Region::Japan;
    format!(
        r#"#include "segacdmain.h"
#include <relift/finish.h>
#include <string.h>
RL_TEXT_BOUNDS_DEFINE()
extern const uint8_t segacd_bios[];
extern const rl_unit rl_unit_segacd_main, rl_unit_segacd_sub;
extern int relift_info_main(void);
static const rl_unit *const main_units[] = {{ &rl_unit_segacd_main }};
static const rl_unit *const sub_units[] = {{ &rl_unit_segacd_sub }};
static const segacd_toc disc = {{ .count = {n}, .lead_out = {lead}, .track = {{
{toc_rows}}} }};
int main(int argc, char **argv) {{
    if (argc > 1 && !strcmp(argv[1], "--relift-info")) return rl_finish_main(relift_info_main());
    static const segacd_program program = {{ .bios = segacd_bios,
        .main_units = main_units, .main_count = 1, .sub_units = sub_units, .sub_count = 1,
        .toc = &disc, .disc_asset = "{disc_name}", .title = {title}, .id = "segacd-{id}",
        .pal = {pal}, .japan = {japan} }};
    return rl_finish_main(segacd_main(&program, argc, argv));
}}
"#
    )
}

fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    if tk.cross_requested() || tk.wasi() {
        return Err("Sega CD currently builds for the native host only".into());
    }
    let p = project(tk)?;
    let (_, out) = tk.project_out()?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!("relift build: {}", p.title));
    let row = ui.row("code");
    ui.begin(row, "lift BIOS");
    let sp = p.disc.boot_header()?.sp;
    let mut program = Vec::new();
    if sp.size != 0 {
        let end = sp
            .offset
            .checked_add(sp.size)
            .ok_or("Sega CD system program wraps")?;
        if sp.size > 0x7a000 || end > p.disc.lead_out() * 2048 {
            return Err("Sega CD system program outside PRG RAM or disc".into());
        }
        let mut pos = sp.offset;
        while pos < end {
            let sector = p.disc.read_sector(pos / 2048)?;
            let from = pos % 2048;
            let n = (end - pos).min(2048 - from);
            program.extend_from_slice(&sector[from as usize..(from + n) as usize]);
            pos += n;
        }
    }
    let bios = relift_segacd::lift_with_sp(&p.bios, &program)?;
    let report = bios.report.summary();
    relift_cache::write_if_changed(&out.join("bios-discovery.txt"), report.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} main and {} sub instructions",
            bios.report.main.instructions.len(),
            bios.report.sub.instructions.len()
        )),
    );
    let mut files = Vec::new();
    for (side, unit) in [("main", bios.main), ("sub", bios.sub)] {
        let dir = cdir.join(side);
        std::fs::create_dir_all(&dir)?;
        relift_cache::write_if_changed(
            &dir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        for f in unit.files {
            let path = dir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
    }
    let mut tmp = tempfile::NamedTempFile::new_in(&out)?;
    let mut packed = io::BufWriter::new(tmp.as_file_mut());
    let disc_id = disc::pack(&p.disc, &mut packed)?;
    io::Write::flush(&mut packed)?;
    drop(packed);
    p.check_pin(&disc_id)?;
    let disc_name = format!("segacd-{disc_id}.sectors");
    tmp.persist(out.join(&disc_name))?;
    relift_cache::write_if_changed(&cdir.join("bios.bin"), &p.bios)?;
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        STAGE.key,
        game_settings.clone(),
        &relift_input::native_ports("genesis")?,
    );
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    let mut prog = vec![tk.write_info(&cdir, &doc)?];
    for (name, source) in [
        (
            "bios.c",
            relift_guest::blob::blob_c("segacd_bios", "c/bios.bin", &p.bios),
        ),
        ("launcher.c", launcher(&p, &disc_name, &disc_id)),
        ("game_settings.c", tk.settings_c(&game_settings, &defaults)),
    ] {
        let path = cdir.join(name);
        relift_cache::write_if_changed(&path, source.as_bytes())?;
        prog.push(path);
    }
    let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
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
