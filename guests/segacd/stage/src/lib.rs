//! Imports Sega CD discs and builds a native runner with the user's BIOS.

mod disc;

use std::fmt::Write as _;
use std::io;
use std::path::{Path, PathBuf};

use relift_progress::{Line, Paint, duration};
use relift_ramcode::{AllBytes, Found, Place, Version, Versions, hash_skipping, versions_c};
use relift_segacd::{Bios, IP_BASE, SP_BASE};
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
        if let Some(disc) = &p.disc {
            p.check_pin(&disc::pack(disc, io::sink())?)?;
        }
        Ok(())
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
        "cpus/z80/include",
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

pub const PROJECT_IMPORT: (&Stage, fn(&toml::Table) -> bool) = (&STAGE, mode1_project);

fn mode1_project(game: &toml::Table) -> bool {
    ["mode1_cartridge", "mode1_sub"]
        .iter()
        .all(|key| game.get(*key).is_some_and(toml::Value::is_str))
}

fn import_media(game: &toml::Table, path: &Path) -> Result<(), BoxError> {
    let configured = game
        .get("disc")
        .and_then(toml::Value::as_str)
        .ok_or("configure game.disc to match the import input")?;
    let source = relift_stage::canonical(path)?;
    if relift_stage::canonical(configured)? != source {
        return Err("configure game.disc to match the import input".into());
    }
    let disc = disc::media(&source)?;
    let pin = disc::pack(&disc, io::sink())?;
    if let Some(expected) = game.get("disc_sha256") {
        let expected = expected
            .as_str()
            .ok_or("game.disc_sha256 must be a string")?;
        if !expected.eq_ignore_ascii_case(&pin) {
            return Err("Sega CD disc does not match game.disc_sha256".into());
        }
    }
    Ok(())
}

fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let manifest = Path::new("relift.toml");
    let old = if manifest.is_file() {
        tk.merged(manifest)?
    } else {
        toml::Table::new()
    };
    let game = old.get("game").and_then(toml::Value::as_table);
    if let Some(g) = game
        && g.get("guest").and_then(toml::Value::as_str) == Some(STAGE.key)
        && mode1_project(g)
    {
        return import_media(g, path).map_err(|err| format!("Sega CD Mode 1 media: {err}").into());
    }
    let source = relift_stage::canonical(path)?;
    let (disc, header) = disc::open(&source)?;
    let source = source.to_str().ok_or("Sega CD disc path is not UTF-8")?;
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
    disc: Option<Disc>,
    mode1: Option<(PathBuf, PathBuf)>,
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
    let mode1 = match (text("mode1_cartridge")?, text("mode1_sub")?) {
        (Some(cart), Some(sub)) => Some((PathBuf::from(cart), PathBuf::from(sub))),
        (None, None) => None,
        _ => return Err("Sega CD Mode 1 requires both cartridge and Sub probe files".into()),
    };
    let path = tk.original("disc").or(text("disc")?.map(PathBuf::from));
    let (disc, default_region) = match (path, mode1.is_some()) {
        (Some(path), false) => {
            let (disc, header) = disc::open(&path)?;
            (
                Some(disc),
                header.regions.first().copied().unwrap_or(Region::Usa),
            )
        }
        (None, true) => (None, Region::Usa),
        (Some(path), true) => (
            Some(disc::media(&path).map_err(|err| format!("Sega CD Mode 1 media: {err}"))?),
            Region::Usa,
        ),
        (None, false) => {
            return Err(
                "relift.toml has no game.disc; use relift import or --original disc".into(),
            );
        }
    };
    let dir = tk.project_import_dir()?;
    let file = relift_stage::system_file_with(tk.system_file("bios").as_deref(), g, &dir, "bios")?
        .ok_or("Sega CD requires a 128 KiB BIOS from your console: set game.bios or use --system-file bios PATH")?;
    let region = match text("region")? {
        None => default_region,
        Some("usa") => Region::Usa,
        Some("japan") => Region::Japan,
        Some("europe") => Region::Europe,
        Some(_) => return Err("Sega CD game.region must be usa, japan or europe".into()),
    };
    Ok(Project {
        disc,
        mode1,
        pin: text("disc_sha256")?.map(String::from),
        bios: file.bytes,
        title: text("title")?.unwrap_or("Sega CD").into(),
        region,
    })
}

struct LoadedCode {
    bytes: Vec<u8>,
    base: u32,
    entry: u32,
    note: Option<String>,
}

impl LoadedCode {
    fn end(&self) -> u32 {
        if self.bytes.is_empty() {
            0
        } else {
            self.base + self.bytes.len() as u32
        }
    }

    fn found(&self, instructions: &std::collections::BTreeMap<u32, u8>) -> Vec<Found> {
        instructions
            .range(self.base..self.end().max(self.base))
            .map(|(&pc, &len)| {
                let start = (pc - self.base) as usize;
                Found {
                    at: Place {
                        src: 0,
                        ctx: 0,
                        off: u64::from(if self.base == IP_BASE {
                            pc - IP_BASE
                        } else {
                            pc
                        }),
                    },
                    addr: u64::from(pc),
                    bytes: self.bytes[start..start + usize::from(len)].to_vec(),
                }
            })
            .collect()
    }
}

fn program_range(disc: &Disc, offset: u32, size: u32, out: &mut Vec<u8>) -> Result<(), BoxError> {
    let end = offset
        .checked_add(size)
        .ok_or("Sega CD disc program range wraps")?;
    if u64::from(end) > u64::from(disc.lead_out()) * 2048 {
        return Err("Sega CD disc program outside the disc".into());
    }
    let mut pos = offset;
    while pos < end {
        let sector = disc.read_sector(pos / 2048)?;
        let from = pos % 2048;
        let n = (end - pos).min(2048 - from);
        out.extend_from_slice(&sector[from as usize..(from + n) as usize]);
        pos += n;
    }
    Ok(())
}

fn load_ip(disc: &Disc, offset: u32, size: u32, entry: u32) -> Result<Vec<u8>, BoxError> {
    let prefix = match offset {
        0x200 => 0,
        0x800.. => 0x600,
        _ => return Err(format!("unsupported disc offset {offset:#x}").into()),
    };
    if size > 0x10000 - prefix {
        return Err("payload does not fit in 64 KiB of work RAM".into());
    }
    if entry & 1 != 0 || entry >= (prefix + size).saturating_sub(1) {
        return Err(format!("entry offset {entry:#x} is unaligned or outside the payload").into());
    }
    let mut bytes = Vec::new();
    if prefix != 0 {
        program_range(disc, 0x200, prefix, &mut bytes)?;
    }
    program_range(disc, offset, size, &mut bytes)?;
    Ok(bytes)
}

fn boot_code(disc: &Disc) -> Result<(LoadedCode, LoadedCode), BoxError> {
    let boot = disc.boot_header()?;
    let ip = boot.ip;
    let sp = boot.sp;
    let mut main = LoadedCode {
        bytes: Vec::new(),
        base: IP_BASE,
        entry: ip.entry,
        note: None,
    };
    let mut sub = LoadedCode {
        bytes: Vec::new(),
        base: SP_BASE,
        entry: sp.entry,
        note: None,
    };
    if ip.size != 0 {
        match load_ip(disc, ip.offset, ip.size, ip.entry) {
            Ok(bytes) => main.bytes = bytes,
            Err(reason) => main.note = Some(format!("disc IP not lifted: {reason}")),
        }
    }
    if sp.size != 0 {
        if sp.size > 0x80000 - SP_BASE {
            return Err("Sega CD system program outside PRG RAM".into());
        }
        program_range(disc, sp.offset, sp.size, &mut sub.bytes)?;
    }
    Ok((main, sub))
}

fn push_sub_versions<'a>(versions: &mut Versions, code: impl Iterator<Item = (u32, &'a [u8])>) {
    let blob = versions.blobs.len();
    let mut storage = Vec::new();
    for (pc, bytes) in code {
        let addr = u64::from(pc);
        let at = Place {
            src: 0,
            ctx: 0,
            off: addr,
        };
        let hash = hash_skipping(bytes, &[]);
        versions.by_key.insert(
            (at, hash),
            Version {
                at,
                addr,
                block: addr,
                len: bytes.len() as u64,
                blob,
                blob_off: storage.len() as u64,
                skips: Vec::new(),
                insns: Vec::new(),
                hash,
            },
        );
        storage.extend_from_slice(bytes);
    }
    versions.blobs.push(storage);
}

fn sub_versions(
    bios: &Bios,
    sp: &LoadedCode,
    later: &[LoadedCode],
    mode1: bool,
) -> (Versions, u32) {
    let mut versions = Versions::default();
    if let Some(overlay) = &bios.sub_overlay {
        for code in [&overlay.resident, &overlay.replacement] {
            push_sub_versions(
                &mut versions,
                code.iter().map(|(&pc, bytes)| (pc, bytes.as_slice())),
            );
        }
        (versions, overlay.guard_end)
    } else if mode1 {
        let upload = bios.report.sub_image.as_ref().expect("proved Mode 1 image");
        let mut image = upload.bytes.clone();
        image[sp.base as usize..sp.end() as usize].copy_from_slice(&sp.bytes);
        for (&pc, bytes) in &bios.report.sub_stubs {
            let at = pc as usize;
            image[at..at + bytes.len()].copy_from_slice(bytes);
        }
        push_sub_versions(
            &mut versions,
            bios.report
                .sub
                .instructions
                .iter()
                .map(|(&pc, &len)| (pc, &image[pc as usize..pc as usize + usize::from(len)])),
        );
        (versions, sp.end())
    } else {
        let end = sp.end();
        let instructions = &bios.report.sub.instructions;
        let spans = std::iter::once(sp).chain(later);
        let entries = spans.flat_map(|code| {
            instructions
                .range(code.base..code.end().max(code.base))
                .map(|(&pc, &len)| {
                    let start = (pc - code.base) as usize;
                    (pc, &code.bytes[start..start + usize::from(len)])
                })
        });
        push_sub_versions(&mut versions, entries);
        (versions, end)
    }
}

fn launcher(
    p: &Project,
    media: (Option<&str>, usize),
    id: &str,
    (ip, sub_code_end, later): (&LoadedCode, u32, &[LoadedCode]),
    (main, sub): (&Versions, &Versions),
    z80: bool,
) -> String {
    let (disc_name, cart_size) = media;
    let (cart_decl, cart, main_unit) = if cart_size == 0 {
        ("", "NULL", "rl_unit_segacd_main")
    } else {
        (
            "extern const uint8_t segacd_cart[];",
            "segacd_cart",
            "rl_unit_md_main",
        )
    };
    let z80_unit = if z80 { "&rl_unit_md_z80" } else { "NULL" };
    let main_code_end = ip.end();
    let later_base = later.first().map_or(0, |p| p.base);
    let later_end = later.last().map_or(0, LoadedCode::end);
    let main_code = versions_c(main, "main_code", &|_| "rl_unit_segacd_main".into());
    let sub_code = versions_c(sub, "sub_code", &|v| {
        if v.blob == 1 {
            "rl_unit_segacd_sub_sp"
        } else {
            "rl_unit_segacd_sub"
        }
        .into()
    });
    let sub_overlay = if sub.blobs.len() == 2 {
        ", &rl_unit_segacd_sub_sp"
    } else {
        ""
    };
    let mut toc_rows = String::new();
    if let Some(disc) = &p.disc {
        for t in disc.tracks() {
            let _ = writeln!(
                toc_rows,
                "    {{ {}, {} }},",
                t.start,
                u8::from(t.kind.is_data())
            );
        }
    }
    let toc = p.disc.as_ref().map_or_else(String::new, |disc| format!(
        "static const segacd_toc disc = {{ .count = {}, .lead_out = {}, .track = {{\n{toc_rows}}} }};",
        disc.tracks().len(), disc.lead_out(),
    ));
    let toc_ptr = if p.disc.is_some() { "&disc" } else { "NULL" };
    let disc_name = disc_name.map_or_else(|| "NULL".into(), relift_guest::c_string);
    let title = relift_guest::c_string(&p.title);
    let pal = p.region == Region::Europe;
    let japan = p.region == Region::Japan;
    format!(
        r#"#include "segacdmain.h"
#include <relift/finish.h>
#include <string.h>
RL_TEXT_BOUNDS_DEFINE()
extern const uint8_t segacd_bios[];
{cart_decl}
extern const rl_unit {main_unit}, rl_unit_segacd_sub, rl_unit_segacd_sub_sp, rl_unit_md_z80;
extern int relift_info_main(void);
static const rl_unit *const main_units[] = {{ &{main_unit} }};
static const rl_unit *const sub_units[] = {{ &rl_unit_segacd_sub{sub_overlay} }};
{main_code}
{sub_code}
{toc}
int main(int argc, char **argv) {{
    if (argc > 1 && !strcmp(argv[1], "--relift-info")) return rl_finish_main(relift_info_main());
    static const segacd_program program = {{ .bios = segacd_bios,
        .cart = {cart}, .cart_size = {cart_size},
        .main_units = main_units, .main_count = 1, .sub_units = sub_units, .sub_count = sizeof sub_units / sizeof *sub_units,
        .z80_unit = {z80_unit},
        .main_code = {main_code_end} ? &main_code : NULL, .main_code_end = {main_code_end},
        .sub_code = {sub_code_end} ? &sub_code : NULL, .sub_code_end = {sub_code_end},
        .later_base = {later_base}, .later_end = {later_end},
        .toc = {toc_ptr}, .disc_asset = {disc_name}, .title = {title}, .id = "segacd-{id}",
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
    let (ip, sp, mut bios, cart) = if let Some((cart, sub)) = &p.mode1 {
        let ip = LoadedCode {
            bytes: Vec::new(),
            base: IP_BASE,
            entry: 0,
            note: None,
        };
        let sp = LoadedCode {
            bytes: std::fs::read(sub)?,
            base: SP_BASE,
            entry: 0,
            note: None,
        };
        let (bios, cart) = relift_segacd::lift_mode1(&p.bios, std::fs::read(cart)?, &sp.bytes)?;
        ui.summary(&Line::new().text(format!(
            "Sub call table proven: {}",
            bios.report.sub_stubs.len()
        )));
        for (&reason, &count) in &bios.report.sub_stub_counts {
            ui.summary(&Line::new().text(format!("Sub call table {reason}: {count}")));
        }
        if std::env::var_os("RELIFT_SEGACD_MODE1_MAP").is_some_and(|value| value == "1")
            && let Some(image) = &bios.report.sub_image
        {
            let flags: Vec<u8> = image
                .mask
                .iter()
                .enumerate()
                .map(|(address, &recovered)| {
                    let pc = address as u32;
                    u8::from(recovered && image.mask.get(address + 1) == Some(&true))
                        | (u8::from(bios.report.sub.instructions.contains_key(&pc)) << 1)
                        | (u8::from(bios.report.sub.functions.contains_key(&pc)) << 2)
                })
                .collect();
            relift_cache::write_if_changed(&out.join("mode1-target-map.bin"), &flags)?;
            relift_cache::write_if_changed(
                &out.join("mode1-table.bin"),
                &bios.report.sub_table_evidence,
            )?;
        }
        (ip, sp, bios, cart)
    } else {
        let disc = p.disc.as_ref().ok_or("missing Sega CD disc")?;
        let (ip, sp) = boot_code(disc)?;
        let bios = relift_segacd::lift_boot_media(
            &p.bios,
            &ip.bytes,
            ip.entry,
            &sp.bytes,
            sp.entry,
            &|lba| {
                if disc.track_at(lba)?.kind != relift_segacd_formats::disc::TrackKind::Mode1 {
                    return None;
                }
                let raw = disc.read_raw(lba).ok()?;
                (raw[15] == 1).then(|| raw[16..16 + 2048].try_into().unwrap())
            },
        )?;
        (ip, sp, bios, Vec::new())
    };
    if let Some(note) = &ip.note {
        ui.summary(&Line::new().text(format!("warning: {note}")));
        bios.report.boot_notes.push(note.clone());
    }
    let main_code = Versions::build(&ip.found(&bios.report.main.instructions), &AllBytes);
    let later: Vec<_> = bios
        .report
        .later_sub
        .iter()
        .map(|p| LoadedCode {
            bytes: p.bytes.clone(),
            base: p.load.destination().addr as u32,
            entry: p.entry,
            note: None,
        })
        .collect();
    let (sub_code, sub_code_end) = sub_versions(&bios, &sp, &later, p.mode1.is_some());
    if p.mode1.is_none() {
        let report = bios.report.summary();
        relift_cache::write_if_changed(&out.join("bios-discovery.txt"), report.as_bytes())?;
    }
    ui.done(
        row,
        Line::new().text(format!(
            "{} main and {} sub instructions",
            bios.report.main.instructions.len(),
            bios.report.sub.instructions.len()
        )),
    );
    let mut files = Vec::new();
    let has_z80 = bios.z80.is_some();
    for (side, unit) in [("main", bios.main), ("sub", bios.sub)]
        .into_iter()
        .chain(bios.sub_overlay.map(|overlay| ("sub_sp", overlay.output)))
        .chain(bios.z80.map(|unit| ("z80", unit)))
    {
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
    let (disc_name, id) = if let Some(disc) = &p.disc {
        let mut tmp = tempfile::NamedTempFile::new_in(&out)?;
        let mut packed = io::BufWriter::new(tmp.as_file_mut());
        let id = disc::pack(disc, &mut packed)?;
        io::Write::flush(&mut packed)?;
        drop(packed);
        p.check_pin(&id)?;
        let disc_name = format!("segacd-{id}.sectors");
        tmp.persist(out.join(&disc_name))?;
        (Some(disc_name), id)
    } else {
        (None, "mode1-probe".into())
    };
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
    if !cart.is_empty() {
        relift_cache::write_if_changed(&cdir.join("cart.bin"), &cart)?;
        let path = cdir.join("cart.c");
        let source = relift_guest::blob::blob_c("segacd_cart", "c/cart.bin", &cart);
        relift_cache::write_if_changed(&path, source.as_bytes())?;
        prog.push(path);
    }
    for (name, source) in [
        (
            "bios.c",
            relift_guest::blob::blob_c("segacd_bios", "c/bios.bin", &p.bios),
        ),
        (
            "launcher.c",
            launcher(
                &p,
                (disc_name.as_deref(), cart.len()),
                &id,
                (&ip, sub_code_end, &later),
                (&main_code, &sub_code),
                has_z80,
            ),
        ),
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

#[cfg(test)]
mod boot_tests {
    use super::*;
    use std::sync::Arc;

    #[test]
    fn unusual_ip_does_not_discard_the_disc_system_program() {
        for (offset, size, entry) in [
            (0x400u32, 0x40u32, 0u32),
            (0x200, 0x1_0002, 0),
            (0x200, 0x40, 1),
            (0x200, 0x40, 0x40),
        ] {
            let mut image = vec![0; 0x1_0800];
            image[..16].copy_from_slice(b"SEGADISCSYSTEM  ");
            image[0x30..0x34].copy_from_slice(&offset.to_be_bytes());
            image[0x34..0x38].copy_from_slice(&size.to_be_bytes());
            image[0x38..0x3c].copy_from_slice(&entry.to_be_bytes());
            image[0x40..0x44].copy_from_slice(&0x800u32.to_be_bytes());
            image[0x44..0x48].copy_from_slice(&0x10u32.to_be_bytes());
            image[0x800..0x810].fill(0x52);
            let disc = Disc::from_image(Arc::new(image)).unwrap();
            let (ip, sp) = boot_code(&disc).expect("unsupported IP still builds the other side");
            assert!(ip.bytes.is_empty());
            assert!(
                ip.note
                    .as_deref()
                    .unwrap()
                    .starts_with("disc IP not lifted:")
            );
            assert_eq!(sp.bytes, [0x52; 0x10]);
        }
    }
}
