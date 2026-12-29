//! The Nintendo 3DS stage: `relift import` of a 3DSX or decrypted CXI, CCI or CIA,
//! and `relift build` and `relift run` of it on this host.
//!
//! The import copies the file into the project's import directory and
//! writes `relift.toml` with `guest = "3ds"`. The build reads the program's
//! units (`relift-3ds-analyze`), finds their code and lifts each unit into
//! a C unit of its own (`relift-3ds`), written under the build directory's
//! `c/` with the code set's segments and the program's entry, and compiles
//! and links them with the runtime's 3DS layer (`runtime/guests/3ds`: the
//! kernel, IPC and `srv:`; the system services come later). The program
//! runs headless.
//!
//! APT's GetSharedFont serves relift's own font unless the project names a
//! shared font the user dumped from their own console: `font = "FILE"` in
//! `[game]` (relift never ships, fetches or commits one), read by
//! `relift_3ds_formats::shared_font` in any of the forms such dumps take,
//! copied into the import directory as `font.bin` like the game file,
//! pinned by `font_sha256` (written on first use, as for a BIOS) and
//! embedded in the build. A file that is not a shared font, or does not
//! match its pin, stops the build with the reason.

use std::path::{Path, PathBuf};

use relift_info::Save;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Layers, Package, Stage, Toolkit, Ui};

mod cia;

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "3ds",
    label: "Nintendo 3DS",
    input: "a 3DSX, decrypted CXI, or CCI/CIA with a decrypted executable",
    dev_build: true,
    package: Package::Never,
    sysroot: false,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build,
    run: |tk, _, ui| run(tk, ui),
    check_original: Some(|tk| project(tk).map(drop)),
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

/// The 3DSX file name in the import directory.
const X3DSX_FILE: &str = "program.3dsx";
/// The CXI file name in the import directory.
const CXI_FILE: &str = "program.cxi";

/// What the program compiles: the core, the ARM32 layer and the 3DS kernel.
pub const CTR_LAYERS: Layers = Layers {
    dirs: &["core", "cpus/arm32", "guests/3ds"],
    lifted_inc: &[
        "core/include",
        "cpus/arm32/include",
        "cpus/teak/include",
        "guests/3ds/include",
    ],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/arm32/include",
        "cpus/arm32",
        "cpus/teak/include",
        "guests/3ds",
        "guests/3ds/include",
    ],
    cache: "3ds-runtime",
    ..Layers::BASE
};

/// The PICA200 command processor's static library (`gpus/picac`), built
/// from the runtime's source tree into the cache, and its include folder.
fn picac(tk: &dyn Toolkit, rt: &Path) -> Result<(PathBuf, PathBuf), BoxError> {
    const NAME: &str = "librelift_gpu_picac.a";
    let cache = relift_stage::canonical(tk.cache_root()?)?;
    let dir = rt.join("../gpus/picac");
    let target = cache.join("3ds-picac");
    let out = relift_proc::command("cargo")
        .args(["build", "--locked", "--release", "--quiet", "--target-dir"])
        .arg(&target)
        .current_dir(&dir)
        .output()
        .map_err(|e| {
            format!(
                "building the PICA200 command processor in {}: {e}",
                dir.display()
            )
        })?;
    if !out.status.success() {
        return Err(format!(
            "building the PICA200 command processor: {}",
            String::from_utf8_lossy(&out.stderr)
        )
        .into());
    }
    Ok((target.join("release").join(NAME), dir.join("include")))
}

/// What hands the runtime the command processor (`pica.h`'s table).
const PICA_BIND: &str = r#"#include "pica.h"
#include "rlpc.h"

static const ctr_pica_api api = {
    rlpc_abi, rlpc_new, rlpc_free, rlpc_run, rlpc_color_to_rgba, rlpc_rgba_to_color, rlpc_depth_to_float,
    rlpc_float_to_depth, rlpc_format_bytes, rlpc_host_formats, rlpc_host_bytes, rlpc_color_to_host,
    rlpc_host_to_color, rlpc_depth_to_host, rlpc_host_to_depth,
};

__attribute__((constructor)) static void bind(void) { ctr_pica_bind(&api); }
"#;

/// What a 3DS input is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Input {
    /// A 3DSX homebrew executable.
    X3dsx,
    /// A decrypted CXI (an executable NCCH).
    Cxi,
    Cci,
    Cia,
}

impl Input {
    fn file(self) -> &'static str {
        match self {
            Input::X3dsx => X3DSX_FILE,
            Input::Cxi => CXI_FILE,
            Input::Cci => "program.cci",
            Input::Cia => "program.cia",
        }
    }

    fn key(self) -> &'static str {
        match self {
            Input::X3dsx => "3dsx",
            Input::Cxi => "cxi",
            Input::Cci => "cci",
            Input::Cia => "cia",
        }
    }
}

/// What the first bytes of a file say it is: a 3DSX by its magic, a CXI
/// by the `NCCH` magic at 0x100.
#[must_use]
pub fn kind_of(head: &[u8]) -> Option<Input> {
    if head.starts_with(b"3DSX") {
        return Some(Input::X3dsx);
    }
    match head.get(0x100..0x104) {
        Some(b"NCCH") => Some(Input::Cxi),
        Some(b"NCSD") => Some(Input::Cci),
        _ if cia::recognizes(head) => Some(Input::Cia),
        _ => None,
    }
}

/// Whether the path names a recognized 3DS program image.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    let named = path.extension().and_then(|e| e.to_str()).is_some_and(|e| {
        ["cxi", "app", "ncch", "3dsx", "cci", "3ds", "cia"]
            .iter()
            .any(|x| e.eq_ignore_ascii_case(x))
    });
    named && head(path).is_some_and(|h| kind_of(&h).is_some())
}

fn head(path: &Path) -> Option<Vec<u8>> {
    use std::io::Read;
    if !path.metadata().ok()?.is_file() {
        return None;
    }
    let mut bytes = Vec::with_capacity(0x104);
    std::fs::File::open(path)
        .ok()?
        .take(0x104)
        .read_to_end(&mut bytes)
        .ok()?;
    Some(bytes)
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

struct CciPartition {
    slot: usize,
    filesystem: u8,
    kind: u8,
    id: u64,
    extent: std::ops::Range<u64>,
}

struct Cci<'a> {
    cxi: &'a [u8],
    media_id: u64,
    media_unit: u32,
    media_size: u64,
    card_type: u8,
    additional_header_size: u32,
    sector_zero_offset: u32,
    partitions: Vec<CciPartition>,
    partition_id: u64,
    ncch_id: u64,
}

fn cci_partition(bytes: &[u8]) -> Result<Cci<'_>, BoxError> {
    let h = bytes.get(..0x200).ok_or("truncated NCSD header")?;
    if &h[0x100..0x104] != b"NCSD" || h[0x18C] != 1 || !matches!(h[0x18D], 1 | 2) {
        return Err("NCSD is not a CTR game-card image".into());
    }
    let media_unit = 1u32
        .checked_shl(9 + u32::from(h[0x18E]))
        .ok_or("invalid NCSD media unit")?;
    let unit = u64::from(media_unit);
    let media_id = u64::from_le_bytes(h[0x108..0x110].try_into()?);
    if !matches!(h[0x110], 0 | 1) {
        return Err("unsupported NCSD partition zero filesystem".into());
    }
    let partition_id = u64::from_le_bytes(h[0x190..0x198].try_into()?);
    let size = u64::from(u32::from_le_bytes(h[0x104..0x108].try_into()?))
        .checked_mul(unit)
        .ok_or("NCSD media size overflows")?;
    let mut partitions: Vec<CciPartition> = Vec::new();
    let mut selected = None;
    for (index, entry) in h[0x120..0x160].as_chunks::<8>().0.iter().enumerate() {
        let offset = u64::from(u32::from_le_bytes(entry[..4].try_into()?));
        let length = u64::from(u32::from_le_bytes(entry[4..].try_into()?));
        if offset == 0 && length == 0 {
            continue;
        }
        let start = offset.checked_mul(unit).ok_or("NCSD offset overflows")?;
        let end = offset
            .checked_add(length)
            .and_then(|n| n.checked_mul(unit))
            .ok_or("NCSD partition end overflows")?;
        if start < 0x4000 || start == end || end > size || end > bytes.len() as u64 {
            return Err("NCSD partition is outside the card image".into());
        }
        if partitions
            .iter()
            .any(|p| start < p.extent.end && p.extent.start < end)
        {
            return Err("NCSD partitions overlap".into());
        }
        if index == 0 {
            selected = Some(&bytes[usize::try_from(start)?..usize::try_from(end)?]);
        }
        let id_at = 0x190 + 8 * index;
        partitions.push(CciPartition {
            slot: index,
            filesystem: h[0x110 + index],
            kind: h[0x118 + index],
            id: u64::from_le_bytes(h[id_at..id_at + 8].try_into()?),
            extent: start..end,
        });
    }
    let cx = selected.ok_or("NCSD has no executable partition zero")?;
    let cxi = bounded_cxi(cx)?;
    let ncch_id = u64::from_le_bytes(cxi[0x108..0x110].try_into()?);
    Ok(Cci {
        cxi,
        media_id,
        media_unit,
        media_size: size,
        card_type: h[0x18D],
        additional_header_size: u32::from_le_bytes(h[0x180..0x184].try_into()?),
        sector_zero_offset: u32::from_le_bytes(h[0x184..0x188].try_into()?),
        partitions,
        partition_id,
        ncch_id,
    })
}

fn bounded_cxi(cx: &[u8]) -> Result<&[u8], BoxError> {
    let ncch = relift_3ds_formats::Ncch::parse(cx)?;
    let header = ncch.header();
    if !header.flags.is_executable() {
        return Err("selected content is not an executable NCCH".into());
    }
    let size = usize::try_from(header.content_size)?;
    if size < 0x200 {
        return Err("invalid selected NCCH content size".into());
    }
    cx.get(..size)
        .ok_or_else(|| "NCCH content exceeds its container extent".into())
}

fn executable(input: Input, bytes: &[u8]) -> Result<(Input, &[u8]), BoxError> {
    match input {
        Input::Cci => Ok((Input::Cxi, cci_partition(bytes)?.cxi)),
        Input::Cia => Ok((Input::Cxi, bounded_cxi(cia::parse(bytes)?.boot)?)),
        Input::X3dsx | Input::Cxi => Ok((input, bytes)),
    }
}

fn units(input: Input, bytes: &[u8]) -> Result<relift_3ds_analyze::Program, BoxError> {
    let (input, bytes) = executable(input, bytes)?;
    Ok(if input == Input::X3dsx {
        relift_3ds::program::import_3dsx(bytes)?
    } else {
        relift_3ds::program::import_cxi(bytes)?
    })
}

fn report_cci(out: &mut relift_progress::Reporter<impl std::io::Write>, card: &Cci<'_>) {
    out.detail(&Line::new().text(format!(
        "  CCI media ID {:016x}, media unit {} bytes",
        card.media_id, card.media_unit
    )));
    out.detail(&Line::new().text(format!(
        "  CCI card type {}, declared media size {} bytes, additional header size {}, sector zero offset {}",
        card.card_type, card.media_size, card.additional_header_size, card.sector_zero_offset,
    )));
    for p in &card.partitions {
        out.detail(&Line::new().text(format!(
            "  CCI partition {}: filesystem {}, ID {:016x}, offset {}, length {}, type tag {:02x}",
            p.slot,
            p.filesystem,
            p.id,
            p.extent.start,
            p.extent.end - p.extent.start,
            p.kind,
        )));
    }
    if card.partition_id != 0 && card.partition_id != card.ncch_id {
        out.detail(&Line::new().text(format!(
            "  CCI partition zero ID {:016x} differs from NCCH ID {:016x}",
            card.partition_id, card.ncch_id
        )));
    }
}

fn report_cia(
    out: &mut relift_progress::Reporter<impl std::io::Write>,
    archive: &cia::Archive<'_>,
) {
    if let Some(title) = &archive.title {
        out.detail(&Line::new().text(format!(
            "CIA title metadata: version {}, save data {} bytes, {} content records, {} content groups",
            title.version, title.save_size, title.record_count, title.group_count,
        )));
        out.detail(&Line::new().text(format!(
            "CIA title {:016x}: metadata format {}, system version {:016x}, type {:08x}, group {:04x}, private save data {} bytes, SRL flag {:02x}",
            title.title_id, title.format_version, title.system_version, title.title_type,
            title.group_id, title.private_save_size, title.srl_flag,
        )));
        if title.groups_verified == Some(false) {
            out.detail(
                &Line::new().text("CIA title metadata: content groups could not be verified."),
            );
        }
    }
    if out.verbosity() == relift_progress::Verbosity::Verbose {
        for member in &archive.contents {
            let record = member.record;
            let status = match member.bytes {
                None => "location is ambiguous",
                Some(_) if record.digest == [0; 32] => "no checksum supplied",
                Some(bytes) if relift_stage::sha256(bytes) == record.digest => "checksum matches",
                Some(_) => "checksum does not match",
            };
            out.detail(&Line::new().text(format!(
                "CIA content {}: ID {:08x}, {} bytes, {status}.",
                record.index, record.id, record.size,
            )));
        }
    }
    let count = archive.omitted_contents;
    if count != 0 {
        let suffix = if count == 1 { "" } else { "s" };
        out.note(&Line::new().text(format!(
            "The CIA omits {count} listed content item{suffix}."
        )));
    }
    if let Some(meta) = &archive.meta {
        let deps = meta.dependencies.iter().filter(|&&id| id != 0).count();
        let icon = meta.icon.as_ref().map_or_else(
            || "no icon".to_owned(),
            |icon| format!("{}x{} icon", icon.large.width, icon.large.height),
        );
        out.detail(&Line::new().text(format!(
            "  CIA metadata: core version {}, {deps} dependencies, {icon}",
            meta.core_version
        )));
    }
}

fn import_units(
    input: Input,
    bytes: &[u8],
) -> Result<(relift_3ds_analyze::Program, Vec<&'static str>), BoxError> {
    let program = units(input, bytes)?;
    let mut mismatches = Vec::new();
    if input == Input::Cxi {
        use relift_3ds_formats::Error;

        let ncch = relift_3ds_formats::Ncch::parse(bytes)?;
        for (name, check) in ncch.region_checks() {
            match check {
                Ok(Some(false)) => mismatches.push(name),
                Err(Error::Range { what, .. } | Error::Malformed(what)) => mismatches.push(what),
                Err(_) => mismatches.push(name),
                Ok(_) => {}
            }
        }
        match ncch.romfs_checks() {
            Ok(Some(matched)) => mismatches.extend(
                matched
                    .into_iter()
                    .zip([
                        "RomFS IVFC master",
                        "RomFS IVFC level 1",
                        "RomFS IVFC level 2",
                    ])
                    .filter_map(|(matched, label)| (!matched).then_some(label)),
            ),
            Ok(None) => {}
            Err(_) => mismatches.push("RomFS checksum table"),
        }
    }
    if let Ok(Some(level)) = relift_3ds::program::romfs_level3(bytes)
        && let Ok(fs) = relift_3ds_formats::romfs::RomFs::parse_level3(level)
        && fs.check_lookup_tables().is_err()
    {
        mismatches.push("RomFS name lookup tables");
    }
    Ok((program, mismatches))
}

fn report_checks(out: &mut relift_progress::Reporter<impl std::io::Write>, issues: &[&str]) {
    if !issues.is_empty() {
        out.note(
            &Line::new()
                .text("  Some game data could not be verified. The file was imported unchanged."),
        );
        out.detail(&Line::new().text(format!("  Verification details: {}", issues.join(", "))));
    }
}

/// `relift import` of the program at `path` into the project in the
/// working directory.
///
/// # Errors
///
/// The file cannot be read or its units do not read (an encrypted CXI
/// among them), or the import directory or `relift.toml` cannot be
/// written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let input = kind_of(&bytes)
        .ok_or_else(|| format!("{}: not a 3DSX, CXI, CCI or CIA", path.display()))?;
    let contextual = |e: BoxError| format!("{}: {e}", path.display());
    let cci = if input == Input::Cci {
        Some(cci_partition(&bytes).map_err(contextual)?)
    } else {
        None
    };
    let cia = if input == Input::Cia {
        Some(cia::parse(&bytes).map_err(contextual)?)
    } else {
        None
    };
    let (kind, inner) = if let Some(card) = &cci {
        (Input::Cxi, card.cxi)
    } else if let Some(archive) = &cia {
        (Input::Cxi, bounded_cxi(archive.boot).map_err(contextual)?)
    } else {
        executable(input, &bytes).map_err(contextual)?
    };
    let (program, hash_mismatches) = import_units(kind, inner).map_err(contextual)?;
    let upload_count = relift_3ds::dsp::upload_count(inner)?;
    if upload_count != 0 {
        ui.summary(&Line::new().text(format!("  DSP1 components: {upload_count}")));
    }
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(input.file()), &bytes)?;
    let title = path
        .file_stem()
        .map(|s| s.to_string_lossy().into_owned())
        .unwrap_or_default();
    let source = relift_stage::canonical(path)?;
    let sha = relift_3ds::program::sha256_hex(&bytes);
    let text = format!(
        "# The project file, written by relift import.\n# The shared system font is relift's own (Latin only). For Japanese, Chinese, Korean, Greek, Cyrillic and the button symbols, set font to the shared font dumped from your own console (the font archive, the shared memory block, or a BCFNT); relift ships none.\n\n[game]\nguest = \"3ds\"\ntitle = {}\nformat = \"{}\"\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\n",
        quote(&title),
        input.key(),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
    );
    let manifest = Path::new("relift.toml");
    let wrote = tk.write_stub(manifest, &text)?;
    stage_named_font(tk, manifest, &out)?;
    report_checks(ui, &hash_mismatches);
    if kind == Input::Cxi && ui.verbosity() == relift_progress::Verbosity::Verbose {
        report_banner(ui, inner);
    }
    if let Some(archive) = &cia {
        report_cia(ui, archive);
    }
    if let Some(card) = cci {
        report_cci(ui, &card);
    }
    let text_len = program.units.first().map_or(0, |u| u.text.bytes.len());
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({}, {} KiB of code, Nintendo 3DS), into {}{}, {}",
        input.key(),
        text_len / 1024,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

fn report_banner(ui: &mut Ui, cxi: &[u8]) {
    use relift_3ds_formats::{Ncch, banner::Banner};
    let result = (|| {
        let ncch = Ncch::parse(cxi)?;
        ncch.exefs()?
            .and_then(|fs| fs.file("banner"))
            .map(Banner::parse)
            .transpose()
    })();
    match result {
        Ok(Some(banner)) => {
            let entries = banner.graphics.iter().flatten().count();
            let resources: usize = banner
                .graphics
                .iter()
                .flatten()
                .map(|g| g.resources.len())
                .sum();
            let channels = banner.sound.as_ref().map_or(0, |s| s.samples.len());
            ui.detail(&Line::new().text(format!(
                "Home menu banner: {entries} graphics entries, {resources} named resources, {channels} audio channels"
            )));
            for (i, graphics) in banner
                .graphics
                .iter()
                .enumerate()
                .filter_map(|(i, g)| g.as_ref().map(|g| (i, g)))
            {
                let variant = i
                    .checked_sub(1)
                    .map_or_else(|| "common".to_owned(), |n| format!("locale {n}"));
                ui.detail(&Line::new().text(format!(
                    "  Banner graphics ({variant}): {} image sections",
                    graphics.images.len()
                )));
            }
        }
        Ok(None) => {}
        Err(error) => {
            ui.detail(&Line::new().text(format!("Home menu banner could not be read: {error}")));
        }
    }
}

struct Project {
    image_id: [u8; 32],
    input: Input,
    original_input: Input,
    bytes: Vec<u8>,
    title: String,
    font: Option<UserFont>,
    model: relift_3ds::program::Model,
}

/// The shared font `game.font` names, ready for the runtime.
struct UserFont {
    font: relift_3ds_formats::shared_font::SharedFont,
    path: PathBuf,
    /// The SHA-256 to write to `game.font_sha256`, when the project has no pin yet.
    record: Option<String>,
}

fn read_font(
    bound: Option<&Path>,
    g: &toml::Value,
    dir: &Path,
) -> Result<Option<UserFont>, BoxError> {
    let loaded = relift_stage::system_file_with_checked(bound, g, dir, "font", |bytes, path| {
        use relift_3ds_formats::shared_font::{BLOCK_SIZE, prepare};
        if bytes.len() > BLOCK_SIZE as usize * 4 {
            return Err(format!(
                "relift.toml: game.font {} is larger than a shared font dump",
                path.display()
            )
            .into());
        }
        prepare(bytes).map_err(|e| {
            format!(
                "relift.toml: game.font {} is not a 3DS shared font: {e}",
                path.display()
            )
            .into()
        })
    })?;
    Ok(loaded.map(|(file, font)| UserFont {
        font,
        path: file.path,
        record: file.record,
    }))
}

/// Writes `font_sha256` under the `font` line of `relift.toml`, so that the
/// project pins the dump it was built with. A project file that does not
/// have the line itself (the key is in a local override) is left alone.
fn record_font_sha(manifest: &Path, sha: &str) -> Result<(), BoxError> {
    let text = std::fs::read_to_string(manifest)?;
    let mut out = String::with_capacity(text.len() + 80);
    let mut done = false;
    for line in text.split_inclusive('\n') {
        out.push_str(line);
        if !done && line.trim_start().starts_with("font =") {
            if !line.ends_with('\n') {
                out.push('\n');
            }
            out.push_str(&format!("font_sha256 = \"{sha}\"\n"));
            done = true;
        }
    }
    if done {
        relift_cache::write_if_changed(manifest, out.as_bytes())?;
    }
    Ok(())
}

/// At import: a project whose `relift.toml` already names a `game.font` has
/// the dump checked, copied into the import directory and pinned, as the
/// build would.
fn stage_named_font(tk: &dyn Toolkit, manifest: &Path, dir: &Path) -> Result<(), BoxError> {
    let Ok(table) = tk.merged(manifest) else {
        return Ok(());
    };
    let Some(g) = table.get("game") else {
        return Ok(());
    };
    if let Some(sha) = read_font(tk.system_file("font").as_deref(), g, dir)?.and_then(|f| f.record)
    {
        record_font_sha(manifest, &sha)?;
    }
    Ok(())
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    use relift_3ds::program::Model;
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let model = match g.get("model") {
        None => Model::Default,
        Some(v) if v.as_str() == Some("old") => Model::Old,
        Some(v) if v.as_str() == Some("new") => Model::New,
        Some(_) => return Err("relift.toml: game.model must be \"old\" or \"new\"".into()),
    };
    let format = g
        .get("format")
        .and_then(toml::Value::as_str)
        .unwrap_or("3dsx");
    let input = match format {
        "3dsx" => Input::X3dsx,
        "cxi" => Input::Cxi,
        "cci" => Input::Cci,
        "cia" => Input::Cia,
        other => {
            return Err(
                format!("relift.toml: game.format {other:?} is not 3dsx, cxi, cci or cia").into(),
            );
        }
    };
    let file = tk.cartridge(g, input.file(), None)?;
    let dir = g
        .get("import_dir")
        .and_then(toml::Value::as_str)
        .map(PathBuf::from)
        .ok_or("relift.toml has no game.import_dir")?;
    let font = read_font(tk.system_file("font").as_deref(), g, &dir)?;
    let image_id = tk.verify(&file, &file.bytes)?;
    let original_input = input;
    let (input, inner) = executable(input, &file.bytes)?;
    let bytes = if inner.len() == file.bytes.len() {
        file.bytes
    } else {
        inner.to_vec()
    };
    Ok(Project {
        font,
        model,
        image_id,
        input,
        original_input,
        bytes,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_owned(),
    })
}

/// The main thread's entry, stack size and priority and the service access
/// list of the program: a 3DSX gets the Homebrew Launcher's (any service),
/// a CXI its extended header's.
fn process(p: &Project, units: &relift_3ds_analyze::Program) -> Result<Process, BoxError> {
    use relift_3ds::program::{Launch, Model};
    let launch = |new_exclusive, new_mode, cpu_config| {
        (p.model != Model::Default || new_exclusive).then_some(Launch {
            model: p.model,
            new_exclusive,
            new_mode,
            input_kind: p.original_input.key(),
            cpu_config,
        })
    };
    let entry = units
        .units
        .first()
        .map_or(relift_3ds::program::CODE_BASE, |u| u.text.base);
    Ok(match p.input {
        Input::X3dsx => Process {
            entry,
            stack: relift_3ds::program::STACK_3DSX,
            priority: relift_3ds::program::MAIN_PRIORITY,
            services: None,
            identity: None,
            launch: launch(false, None, 0),
            new_platform_label: false,
        },
        Input::Cxi => {
            let ncch = relift_3ds_formats::Ncch::parse(&p.bytes)?;
            let h = ncch.exheader()?.ok_or("the NCCH has no extended header")?;
            let local = &h.access.local;
            let header = ncch.header();
            let new_exclusive = ncch
                .exefs()?
                .and_then(|fs| fs.file("icon"))
                .and_then(|bytes| relift_3ds_formats::smdh::Smdh::parse(bytes).ok())
                .is_some_and(|icon| icon.settings.flags & 0x1000 != 0);
            Process {
                entry,
                stack: h.system.stack_size,
                priority: i32::from(local.priority),
                services: Some(local.services.clone()),
                launch: launch(
                    new_exclusive,
                    Some(local.flag2 & 0x0F),
                    u8::from(local.cpu_804mhz()) | (u8::from(local.l2_cache()) << 1),
                ),
                new_platform_label: header.flags.platform() == 2
                    && !new_exclusive
                    && p.model != Model::New,
                identity: Some(relift_3ds::program::ProgramIdentity {
                    program_id: header.program_id.0,
                    product_code: header.product_code_raw,
                    maker_code: u16::from_le_bytes(header.maker_code_raw),
                    remaster_version: h.system.remaster,
                }),
            }
        }
        Input::Cci | Input::Cia => return Err("expected a selected executable NCCH".into()),
    })
}

struct Process {
    entry: u32,
    stack: u32,
    priority: i32,
    services: Option<Vec<String>>,
    identity: Option<relift_3ds::program::ProgramIdentity>,
    launch: Option<relift_3ds::program::Launch>,
    new_platform_label: bool,
}

fn save_identity(input: Input, bytes: &[u8]) -> Result<String, BoxError> {
    if input == Input::Cxi {
        let id = relift_3ds_formats::Ncch::parse(bytes)?.header().program_id;
        if id.0 != 0 {
            return Ok(id.to_string());
        }
    }
    Ok(relift_3ds::program::sha256_hex(bytes))
}

/// `relift build` of the 3DS project in the working directory: discovery,
/// C emission, and the program compiled and linked with the runtime's 3DS
/// layer for this host.
///
/// # Errors
///
/// Mods or a cross target (not supported yet), no import, units that do
/// not read, or a compile or link that fails.
pub fn build(
    tk: &mut dyn Toolkit,
    mods: &[std::path::PathBuf],
    release: bool,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("mods are not supported for Nintendo 3DS programs yet".into());
    }
    if tk.cross_requested() {
        return Err("a Nintendo 3DS build is for this host only for now".into());
    }
    let p = project(tk)?;
    if let Some(sha) = p.font.as_ref().and_then(|f| f.record.as_deref()) {
        record_font_sha(Path::new("relift.toml"), sha)?;
    }
    let (name, out) = tk.project_out()?;
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {}, {} KiB)",
        p.title,
        p.input.key(),
        p.bytes.len() / 1024
    ));
    let units = units(p.input, &p.bytes)?;
    let proc_info = process(&p, &units)?;
    if proc_info.new_platform_label {
        ui.note(
            &Line::new()
                .text("This program is labeled for New Nintendo 3DS and may not run correctly."),
        );
        ui.detail(&Line::new().text("NCCH content platform 2 (flags[4] at offset 0x18C)"));
    }
    let row = ui.row("analyze");
    let reports = units.analyze();
    let found: usize = reports.iter().map(|r| r.report.functions.len()).sum();
    let unresolved: usize = reports.iter().map(|r| r.report.unresolved.len()).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {unresolved} unresolved",
            noun(found as u64, "function"),
            noun(units.units.len() as u64, "unit"),
        )),
    );
    let mut notes = String::new();
    for r in &reports {
        for u in &r.report.unresolved {
            notes.push_str(&format!(
                "{}  {}  {}  {}\n",
                r.id.name(),
                u.at,
                u.kind.name(),
                u.detail
            ));
        }
    }
    relift_cache::write_if_changed(&out.join("unresolved.txt"), notes.as_bytes())?;
    ui.begin(row, "lift");
    let uploads = relift_3ds::dsp::components(&p.bytes)?;
    let dsp_clock = uploads.values().any(|upload| upload.program.is_some());
    let lifted = relift_3ds::program::lift_with_dsp_clock(&units, &reports, p.image_id, dsp_clock);
    let mut files: Vec<PathBuf> = Vec::new();
    let mut dirs = Vec::new();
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
        dirs.push(u.dir.clone());
    }
    for upload in uploads.values() {
        let Some(image) = &upload.program else {
            continue;
        };
        let dir = cdir.join(&upload.symbol);
        std::fs::create_dir_all(&dir)?;
        dirs.push(upload.symbol.clone());
        let table = dir.join("table.c");
        relift_cache::write_if_changed(&table, image.table.as_bytes())?;
        files.push(table);
        relift_cache::write_if_changed(
            &dir.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        let output = upload.emit();
        if output.undefined != 0 {
            return Err("DSP1: undefined instruction in emitted image".into());
        }
        for f in output.files {
            let path = dir.join(&f.name);
            relift_cache::write_if_changed(&path, f.text.as_bytes())?;
            if f.name.ends_with(".c") {
                files.push(path);
            }
        }
    }
    for e in std::fs::read_dir(&cdir)?.flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        if e.path().is_dir() && !dirs.contains(&n) {
            std::fs::remove_dir_all(e.path())?;
        }
    }
    let mut list = String::new();
    for u in &lifted.unlifted {
        list.push_str(&format!(
            "{}  {}  {:08x}  {}\n",
            u.unit.name(),
            u.at,
            u.failure.insn as u32,
            u.failure.message
        ));
    }
    relift_cache::write_if_changed(&out.join("unlifted.txt"), list.as_bytes())?;
    ui.done(
        row,
        Line::new().text(format!(
            "{} in {}, {} instructions, {} not lifted",
            noun(lifted.functions() as u64, "function"),
            noun(lifted.units.len() as u64, "unit"),
            lifted.instructions,
            lifted.unlifted.len()
        )),
    );
    let segs = relift_3ds::program::segments(&units);
    for (k, g) in segs.iter().enumerate() {
        relift_cache::write_if_changed(&cdir.join(relift_3ds::program::segment_file(k)), &g.bytes)?;
    }
    let title = if p.title.is_empty() {
        name.clone()
    } else {
        p.title.clone()
    };
    let id = save_identity(p.input, &p.bytes)?;
    let romfs_file = out.join("romfs.bin");
    let romfs = match relift_3ds::program::romfs_level3(&p.bytes)? {
        Some(level3) => {
            relift_cache::write_if_changed(&romfs_file, level3)?;
            Some(std::path::absolute(&romfs_file)?.display().to_string())
        }
        None => {
            if romfs_file.exists() {
                std::fs::remove_file(&romfs_file)?;
            }
            None
        }
    };
    let mut prog = Vec::new();
    let font_file = cdir.join(relift_3ds::program::FONT_FILE);
    let font = match &p.font {
        Some(u) => {
            relift_cache::write_if_changed(&font_file, &u.font.bytes)?;
            let path = cdir.join("font.c");
            relift_cache::write_if_changed(
                &path,
                relift_3ds::program::font_c(&u.font.bytes).as_bytes(),
            )?;
            prog.push(path);
            ui.summary(&Line::new().text(format!(
                "  shared font: {} ({})",
                u.path.display(),
                u.font.describe()
            )));
            Some(relift_3ds::program::UserFont {
                size: u.font.bytes.len() as u32,
                pointers: u.font.pointers.clone(),
                region: u.font.region,
            })
        }
        None => {
            for stale in [font_file, cdir.join("font.c")] {
                if stale.exists() {
                    std::fs::remove_file(stale)?;
                }
            }
            None
        }
    };
    for (n, text) in [
        ("data.c", relift_3ds::program::data_c(&segs)),
        ("uploads.c", relift_3ds::dsp::registry(&uploads)),
        (
            "program.c",
            relift_3ds::program::program_c(
                (&title, &id),
                &lifted,
                &segs,
                proc_info.entry,
                proc_info.stack,
                proc_info.priority,
                proc_info.services.as_deref(),
                romfs.as_deref(),
                font.as_ref(),
                proc_info.identity.as_ref(),
                proc_info.launch.as_ref(),
            ),
        ),
    ] {
        let path = cdir.join(n);
        relift_cache::write_if_changed(&path, text.as_bytes())?;
        prog.push(path);
    }
    let mut doc = tk.info();
    doc.identity.platform = "3ds".into();
    doc.identity.names = std::iter::once(("default".to_string(), title.clone())).collect();
    doc.identity.default_language = doc.identity.first_language();
    doc.save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let (lib, include) = picac(&*tk, &tk.runtime_dir()?)?;
    let bind_c = cdir.join("pica_bind.c");
    relift_cache::write_if_changed(&bind_c, PICA_BIND.as_bytes())?;
    prog.push(bind_c);
    let screenfx_llvm = tk.compile_with(
        (&out, &cdir),
        (&files, &prog),
        &CTR_LAYERS,
        (Some(&include), &[lib]),
        release,
        ui,
    )?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} in {}, {} instructions not lifted, {} in all",
        noun(lifted.functions() as u64, "function"),
        noun(lifted.units.len() as u64, "unit"),
        lifted.unlifted.len(),
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title,
        screenfx_llvm,
    })
}

/// `relift run` of the 3DS project: builds, then runs the program headless
/// with its debug output on stdout. Returns the exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, &[], false, ui)?;
    let status = relift_proc::command(&built.exe)
        .args(["--headless", "--debug-out", "-"])
        .status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_magic_names_the_input() {
        let x = relift_3ds_formats::synth::x3dsx(&relift_3ds_formats::synth::X3dsxSpec {
            code: vec![0xE12F_FF1E],
            ..Default::default()
        });
        assert_eq!(kind_of(&x), Some(Input::X3dsx));
        let c = relift_3ds_formats::synth::ncch(&relift_3ds_formats::synth::NcchSpec::default());
        assert_eq!(kind_of(&c), Some(Input::Cxi));
        assert_eq!(kind_of(&[0u8; 0x200]), None);
    }

    fn authored_cxi_for_hash_test() -> (Vec<u8>, Vec<u8>) {
        use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch, words};

        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let mut image = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            romfs: vec![("sample.txt".to_owned(), b"authored".to_vec())],
            ..Default::default()
        });
        let logo = [0x3A; 0x200];
        let logo_offset = (image.len() / 0x200) as u32;
        image[0x104..0x108].copy_from_slice(&(logo_offset + 1).to_le_bytes());
        image[0x130..0x150].copy_from_slice(&relift_stage::sha256(&logo));
        image[0x198..0x19C].copy_from_slice(&logo_offset.to_le_bytes());
        image[0x19C..0x1A0].copy_from_slice(&1u32.to_le_bytes());
        image.extend_from_slice(&logo);
        (image, text)
    }

    #[test]
    fn cxi_import_clean_checks_have_no_notice() -> Result<(), BoxError> {
        let (image, text) = authored_cxi_for_hash_test();
        let (program, mismatches) = import_units(Input::Cxi, &image)?;
        assert_eq!(&program.units[0].text.bytes, &text);
        assert!(mismatches.is_empty());
        Ok(())
    }

    #[test]
    fn cxi_import_skips_zero_and_absent_filesystem_checks() -> Result<(), BoxError> {
        let (image, text) = authored_cxi_for_hash_test();
        let mut reports = Vec::new();
        for (zero_at, missing_at) in [(&[0x1A8, 0x1B8][..], None), (&[0x1B8][..], Some(0x1B4))] {
            let mut input = image.clone();
            for &at in zero_at {
                input[at..at + 4].fill(0);
            }
            if let Some(at) = missing_at {
                input[at..at + 4].fill(0);
            }
            let (program, mismatches) = import_units(Input::Cxi, &input)?;
            assert_eq!(&program.units[0].text.bytes, &text);
            assert_eq!(relift_3ds::dsp::upload_count(&input)?, 0);
            reports.extend(mismatches);
        }
        assert!(reports.is_empty(), "unrequested checks: {reports:?}");
        Ok(())
    }

    #[test]
    fn cxi_import_preserves_acceptance_when_checksum_spans_are_malformed() -> Result<(), BoxError> {
        let (image, text) = authored_cxi_for_hash_test();
        let mut failures = Vec::new();
        for (field, invalid, expected) in [
            (0x1A8, u32::MAX, "ExeFS hash region"),
            (0x1B8, u32::MAX, "RomFS hash region"),
            (0x1B4, 0, "RomFS hash region"),
            (0x198, u32::MAX, "logo region"),
            (0x180, 0x401, "extended header hash region"),
        ] {
            let mut bad = image.clone();
            bad[field..field + 4].copy_from_slice(&invalid.to_le_bytes());
            let baseline = units(Input::Cxi, &bad)?;
            assert_eq!(&baseline.units[0].text.bytes, &text);
            assert_eq!(relift_3ds::dsp::upload_count(&bad)?, 0);
            match import_units(Input::Cxi, &bad) {
                Ok((program, details)) => {
                    assert_eq!(program.units[0].text.bytes, baseline.units[0].text.bytes);
                    if details != [expected] {
                        failures.push(format!("expected only {expected}, got {details:?}"));
                    }
                }
                Err(err) => failures.push(format!("{expected} refused import: {err}")),
            }
        }
        let mut bad = image;
        bad[0x1A4..0x1A8].copy_from_slice(&u32::MAX.to_le_bytes());
        let Err(old) = units(Input::Cxi, &bad) else {
            return Err("baseline accepted a truncated executable region".into());
        };
        let Err(new) = import_units(Input::Cxi, &bad) else {
            return Err("checksum import accepted a truncated executable region".into());
        };
        assert_eq!(old.to_string(), new.to_string());
        assert!(failures.is_empty(), "{}", failures.join("\n"));
        Ok(())
    }

    #[test]
    fn cxi_import_checks_the_declared_plaintext_digests() -> Result<(), BoxError> {
        let (image, text) = authored_cxi_for_hash_test();
        for (at, name) in [
            (0x130, "logo"),
            (0x160, "extended header"),
            (0x1C0, "ExeFS"),
            (0x1E0, "RomFS"),
        ] {
            let mut bad = image.clone();
            bad[at] ^= 1;
            let (program, mismatches) = import_units(Input::Cxi, &bad)?;
            assert_eq!(&program.units[0].text.bytes, &text);
            assert_eq!(mismatches, [name]);
        }
        let mut bad = image;
        bad[0x130] ^= 1;
        bad[0x1E0] ^= 1;
        let (_, issues) = import_units(Input::Cxi, &bad)?;
        assert_eq!(issues, ["logo", "RomFS"]);
        for verbosity in [
            relift_progress::Verbosity::Normal,
            relift_progress::Verbosity::Verbose,
        ] {
            let mut output = Vec::new();
            {
                let mut reporter = relift_progress::Reporter::new(
                    &mut output,
                    Box::new(relift_progress::ManualClock::new()),
                    relift_progress::Mode::Plain,
                    false,
                    100,
                    verbosity,
                );
                report_checks(&mut reporter, &issues);
            }
            let output = String::from_utf8(output)?;
            let lines = output.lines().map(str::trim).collect::<Vec<_>>();
            let note = "Some game data could not be verified. The file was imported unchanged.";
            if verbosity == relift_progress::Verbosity::Normal {
                assert_eq!(lines, [note]);
            } else {
                assert_eq!(lines, [note, "Verification details: logo, RomFS"]);
            }
        }
        Ok(())
    }

    #[test]
    fn cxi_import_checks_romfs_directory_and_file_lookup_tables() -> Result<(), BoxError> {
        use relift_3ds_formats::romfs::{Kind, RomFs};
        use relift_3ds_formats::synth::{
            ExHeaderSpec, NcchSpec, ncch, romfs_ivfc, romfs_level3, words,
        };

        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let files = [("a/x", vec![1]), ("d/x", vec![2]), ("a/y", vec![3])];
        let image = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            romfs: files
                .iter()
                .map(|(p, b)| ((*p).to_owned(), b.clone()))
                .collect(),
            ..Default::default()
        });
        let romfs = usize::try_from(u32::from_le_bytes(image[0x1B0..0x1B4].try_into()?))? * 0x200;
        let level3 = romfs_level3(&files);
        let lookup = RomFs::parse_level3(&level3)?;
        assert_eq!(lookup.lookup("a")?, Some(Kind::Dir));
        assert_eq!(lookup.lookup("d")?, Some(Kind::Dir));
        for (path, bytes) in &files {
            assert_eq!(lookup.file(path)?, Some(bytes.as_slice()));
        }
        assert_eq!(lookup.file("d/y")?, None);
        let header = *lookup.header();
        let chain_head = usize::try_from(header.dir_hash.0)? + 4;
        let head = u32::from_le_bytes(level3[chain_head..chain_head + 4].try_into()?);
        let next = usize::try_from(header.dir_meta.0)? + usize::try_from(head)? + 0x10;
        assert_ne!(
            u32::from_le_bytes(level3[next..next + 4].try_into()?),
            u32::MAX
        );

        let verify = |plain: &[u8]| -> Result<Vec<&'static str>, BoxError> {
            let mut fixture = image.clone();
            let ivfc = romfs_ivfc(plain);
            assert_eq!(ivfc.len(), fixture.len() - romfs);
            fixture[romfs..].copy_from_slice(&ivfc);
            fixture[0x1E0..0x200].copy_from_slice(&relift_stage::sha256(&ivfc[..0x200]));
            let (program, issues) = import_units(Input::Cxi, &fixture)?;
            assert_eq!(program.units[0].text.bytes, text);
            assert_eq!(relift_3ds::dsp::upload_count(&fixture)?, 0);
            Ok(issues)
        };
        assert!(verify(&level3)?.is_empty());
        let mut clipped = level3.clone();
        clipped[0x14..0x18].fill(0xff);
        let Err(error) = verify(&clipped) else {
            return Err("import accepted an out-of-range file lookup table".into());
        };
        assert!(error.to_string().contains("RomFS file hash table"));

        let mut missed = Vec::new();
        for (label, offset, value) in [
            ("directory chain cycle", next, head),
            ("missing directory chain", chain_head, u32::MAX),
            (
                "bad file bucket",
                usize::try_from(header.file_hash.0)?,
                u32::MAX - 1,
            ),
        ] {
            let mut damaged = level3.clone();
            damaged[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
            let issues = verify(&damaged)?;
            if issues != ["RomFS name lookup tables"] {
                missed.push(format!("{label}: {issues:?}"));
            }
        }
        assert!(missed.is_empty(), "{}", missed.join("\n"));
        Ok(())
    }

    #[test]
    fn cxi_import_reports_each_romfs_ivfc_hash_level() -> Result<(), BoxError> {
        use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch, words};
        use relift_stage::sha256;

        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let mut image = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            romfs: vec![("multi-block.bin".to_owned(), vec![0x72; 0x1100])],
            ..Default::default()
        });
        const BLOCK: usize = 0x1000;
        let romfs = usize::try_from(u32::from_le_bytes(image[0x1B0..0x1B4].try_into()?))? * 0x200;
        let ivfc = &mut image[romfs..];
        assert_eq!(ivfc.len(), 5 * BLOCK);
        for (at, value) in [(0x14, 32u64), (0x2C, 64), (0x3C, 2 * BLOCK as u64)] {
            ivfc[at..at + 8].copy_from_slice(&value.to_le_bytes());
        }
        for (hash, data) in [
            (4 * BLOCK, BLOCK),
            (4 * BLOCK + 32, 2 * BLOCK),
            (3 * BLOCK, 4 * BLOCK),
            (0x60, 3 * BLOCK),
        ] {
            let digest = sha256(&ivfc[data..data + BLOCK]);
            ivfc[hash..hash + 32].copy_from_slice(&digest);
        }
        let digest = sha256(&ivfc[..0x200]);
        image[0x1E0..0x200].copy_from_slice(&digest);
        let (program, mismatches) = import_units(Input::Cxi, &image)?;
        assert_eq!(&program.units[0].text.bytes, &text);
        assert!(mismatches.is_empty());

        let mut reports = Vec::new();
        for (damaged, expect) in [
            (3 * BLOCK + 0x800, "RomFS IVFC master"),
            (4 * BLOCK + 0x800, "RomFS IVFC level 1"),
            (2 * BLOCK + 0x80, "RomFS IVFC level 2"),
        ] {
            let mut bad = image.clone();
            bad[romfs + damaged] ^= 1;
            let (program, mismatches) = import_units(Input::Cxi, &bad)?;
            assert_eq!(&program.units[0].text.bytes, &text);
            if mismatches != [expect] {
                reports.push(format!("expected {expect}, got {mismatches:?}"));
            }
        }
        let mut truncated = image.clone();
        truncated.truncate(romfs + 4 * BLOCK);
        let units = u32::try_from((truncated.len() - romfs) / 0x200)?;
        truncated[0x1B4..0x1B8].copy_from_slice(&units.to_le_bytes());
        let content_units = u32::try_from(truncated.len() / 0x200)?;
        truncated[0x104..0x108].copy_from_slice(&content_units.to_le_bytes());
        assert_eq!(relift_3ds::dsp::upload_count(&truncated)?, 0);
        let (program, mismatches) = import_units(Input::Cxi, &truncated)?;
        assert_eq!(&program.units[0].text.bytes, &text);
        if mismatches != ["RomFS checksum table"] {
            reports.push(format!(
                "expected a truncated RomFS checksum table, got {mismatches:?}"
            ));
        }

        for (field, value) in [(0x0C, u64::MAX), (0x14, u64::MAX), (0x1C, 64)] {
            let mut bad = image.clone();
            bad[romfs + field..romfs + field + 8].copy_from_slice(&value.to_le_bytes());
            let digest = sha256(&bad[romfs..romfs + 0x200]);
            bad[0x1E0..0x200].copy_from_slice(&digest);
            let (program, mismatches) = import_units(Input::Cxi, &bad)?;
            assert_eq!(&program.units[0].text.bytes, &text);
            assert_eq!(relift_3ds::dsp::upload_count(&bad)?, 0);
            assert_eq!(mismatches, ["RomFS checksum table"]);
        }

        let mut zero_master = image.clone();
        zero_master[romfs + 8..romfs + 12].fill(0);
        let digest = sha256(&zero_master[romfs..romfs + 0x200]);
        zero_master[0x1E0..0x200].copy_from_slice(&digest);
        let (program, mismatches) = import_units(Input::Cxi, &zero_master)?;
        assert_eq!(&program.units[0].text.bytes, &text);
        assert!(mismatches.is_empty());
        assert_eq!(relift_3ds::dsp::upload_count(&zero_master)?, 0);

        let mut empty = image;
        empty[0x1B4..0x1BC].fill(0);
        empty.truncate(romfs);
        let content_units = u32::try_from(empty.len() / 0x200)?;
        empty[0x104..0x108].copy_from_slice(&content_units.to_le_bytes());
        let (program, mismatches) = import_units(Input::Cxi, &empty)?;
        assert_eq!(&program.units[0].text.bytes, &text);
        assert!(mismatches.is_empty());
        assert!(reports.is_empty(), "{}", reports.join("\n"));
        Ok(())
    }

    #[test]
    fn fixed_ncch_and_ncsd_magic_win_over_a_cia_header_prefix() {
        let mut cxi = [0; 0x104];
        cxi[..4].copy_from_slice(&0x2020u32.to_le_bytes());
        cxi[0x100..].copy_from_slice(b"NCCH");
        let mut cci = cxi;
        cci[0x100..].copy_from_slice(b"NCSD");
        assert_eq!(
            [kind_of(&cxi), kind_of(&cci)],
            [Some(Input::Cxi), Some(Input::Cci)]
        );
    }

    #[test]
    fn a_plain_cia_imports_the_present_boot_content() -> Result<(), BoxError> {
        use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch, words};

        let title = ExHeaderSpec::default().program_id.to_be_bytes();
        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let cx = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            ..Default::default()
        });
        let ticket_at = 0x2040;
        let tmd_at = 0x2300;
        let records_at = tmd_at + 0x140 + 0x9C4;
        let content_at = 0x2EC0;
        let first_size = 0x30;
        let second_size = 0x40;
        let boot_at = content_at + 0x40 + second_size;
        let total = boot_at - content_at + cx.len();
        let mut cia = vec![0; content_at + total];
        cia[..4].copy_from_slice(&0x2020u32.to_le_bytes());
        cia[0x0C..0x10].copy_from_slice(&0x2A4u32.to_le_bytes());
        cia[0x10..0x14].copy_from_slice(&0xB94u32.to_le_bytes());
        cia[0x18..0x20].copy_from_slice(&(total as u64).to_le_bytes());
        cia[0x20] = 0x11;
        cia[0x21] = 0x08;
        for start in [ticket_at, tmd_at] {
            cia[start..start + 4].copy_from_slice(&0x0001_0004u32.to_be_bytes());
        }
        let ticket_title = ticket_at + 0x140 + 0x9C;
        cia[ticket_title..ticket_title + 8].copy_from_slice(&title);
        let tmd = tmd_at + 0x140;
        cia[tmd + 0x4C..tmd + 0x54].copy_from_slice(&title);
        cia[tmd + 0x9E..tmd + 0xA0].copy_from_slice(&3u16.to_be_bytes());
        cia[tmd + 0xA0..tmd + 0xA2].copy_from_slice(&3u16.to_be_bytes());
        for (record, (index, size)) in [(7u16, first_size), (12, second_size), (3, cx.len())]
            .into_iter()
            .enumerate()
        {
            let at = records_at + record * 0x30;
            cia[at + 4..at + 6].copy_from_slice(&index.to_be_bytes());
            cia[at + 8..at + 16].copy_from_slice(&(size as u64).to_be_bytes());
        }
        cia[boot_at..].copy_from_slice(&cx);
        cia[content_at..content_at + first_size].fill(0x71);
        cia[content_at + 0x40..boot_at].fill(0x76);
        for (ordinal, (start, len)) in [
            (content_at, first_size),
            (content_at + 0x40, second_size),
            (boot_at, cx.len()),
        ]
        .into_iter()
        .enumerate()
        {
            let digest = relift_stage::sha256(&cia[start..start + len]);
            let record = records_at + ordinal * 0x30;
            cia[record..record + 4]
                .copy_from_slice(&(0xF00D_0000 + u32::try_from(ordinal)?).to_be_bytes());
            cia[record + 0x10..record + 0x30].copy_from_slice(&digest);
        }

        let input = kind_of(&cia).ok_or("CIA header was not detected")?;
        assert_eq!(&units(input, &cia)?.units[0].text.bytes, &text);

        let mut versioned = cia.clone();
        versioned[tmd + 0x40] = 1;
        versioned[tmd + 0x44..tmd + 0x4C].copy_from_slice(&0x0102_0304_0506_0708u64.to_be_bytes());
        versioned[tmd + 0x54..tmd + 0x58].copy_from_slice(&0x1122_3344u32.to_be_bytes());
        versioned[tmd + 0x58..tmd + 0x5A].copy_from_slice(&0x5060u16.to_be_bytes());
        versioned[tmd + 0x5E..tmd + 0x62].copy_from_slice(&0x7080u32.to_le_bytes());
        versioned[tmd + 0x66] = 0x90;
        versioned[tmd + 0x5A..tmd + 0x5E].copy_from_slice(&0x1020u32.to_le_bytes());
        versioned[tmd + 0x9C..tmd + 0x9E].copy_from_slice(&0x1234u16.to_be_bytes());
        let info = tmd + 0xC4;
        versioned[info + 2..info + 4].copy_from_slice(&2u16.to_be_bytes());
        versioned[info + 0x24..info + 0x28].copy_from_slice(&[0, 2, 0, 1]);
        let first_records = relift_stage::sha256(&versioned[records_at..records_at + 0x60]);
        let last_record = relift_stage::sha256(&versioned[records_at + 0x60..records_at + 0x90]);
        versioned[info + 4..info + 0x24].copy_from_slice(&first_records);
        versioned[info + 0x28..info + 0x48].copy_from_slice(&last_record);
        let infos = relift_stage::sha256(&versioned[info..records_at]);
        versioned[tmd + 0xA4..tmd + 0xC4].copy_from_slice(&infos);
        let mut title_output = Vec::new();
        {
            let mut reporter = relift_progress::Reporter::new(
                &mut title_output,
                Box::new(relift_progress::ManualClock::new()),
                relift_progress::Mode::Plain,
                false,
                100,
                relift_progress::Verbosity::Verbose,
            );
            assert_eq!(&units(input, &versioned)?.units[0].text.bytes, &text);
            report_cia(&mut reporter, &cia::parse(&versioned)?);
        }
        let title_output = String::from_utf8(title_output)?;
        assert!(title_output.contains("metadata format 1, system version 0102030405060708, type 11223344, group 5060, private save data 28800 bytes, SRL flag 90"));
        assert_eq!(
            title_output.lines().next().unwrap_or("").trim(),
            "CIA title metadata: version 4660, save data 4128 bytes, 3 content records, 2 content groups"
        );

        assert_eq!(
            cia::parse(&versioned)?
                .title
                .ok_or("missing title metadata")?
                .groups_verified,
            Some(true)
        );
        for (offset, value) in [
            (tmd + 0xA4, infos[0] ^ 1),
            (info + 4, first_records[0] ^ 1),
            (info + 0x24, 0xff),
        ] {
            let mut damaged = versioned.clone();
            damaged[offset] = value;
            if offset >= info {
                let digest = relift_stage::sha256(&damaged[info..records_at]);
                damaged[tmd + 0xA4..tmd + 0xC4].copy_from_slice(&digest);
            }
            assert_eq!(&units(input, &damaged)?.units[0].text.bytes, &text);
            assert_eq!(
                cia::parse(&damaged)?
                    .title
                    .ok_or("missing title metadata")?
                    .groups_verified,
                Some(false)
            );
        }

        let mut sixteen = cia.clone();
        sixteen.drain(content_at + first_size..content_at + 0x40);
        sixteen[0x18..0x20].copy_from_slice(&((total - 0x10) as u64).to_le_bytes());
        assert_eq!(&units(input, &sixteen)?.units[0].text.bytes, &text);

        let rejects = |bytes: &[u8], reason: &str| -> Result<(), BoxError> {
            let Err(err) = units(input, bytes) else {
                return Err(format!("import must refuse {reason}").into());
            };
            assert!(err.to_string().contains(reason), "expected {reason}: {err}");
            Ok(())
        };
        rejects(
            &cia[..cia.len() - 1],
            "CIA content section exceeds file bounds",
        )?;
        cia[0x20] |= 0x40;
        rejects(&cia, "CIA bitmap index 0x0001 has no TMD record")?;
        cia[0x20] &= !0x40;
        let mut sparse = cia.clone();
        sparse[0x21] = 0;
        sparse.drain(content_at + 0x40..boot_at);
        sparse[0x18..0x20].copy_from_slice(&((total - second_size) as u64).to_le_bytes());
        assert_eq!(&units(input, &sparse)?.units[0].text.bytes, &text);
        let member_details = |image: &[u8]| -> Result<String, BoxError> {
            let mut output = Vec::new();
            {
                let mut out = relift_progress::Reporter::new(
                    &mut output,
                    Box::new(relift_progress::ManualClock::new()),
                    relift_progress::Mode::Plain,
                    false,
                    100,
                    relift_progress::Verbosity::Verbose,
                );
                report_cia(&mut out, &cia::parse(image)?);
            }
            Ok(String::from_utf8(output)?)
        };
        let listed = member_details(&cia)?;
        let shifted = member_details(&sixteen)?;
        let omitted = member_details(&sparse)?;
        let first = "CIA content 7: ID f00d0000, 48 bytes, checksum matches.";
        let second = "CIA content 12: ID f00d0001, 64 bytes, checksum matches.";
        let mut damaged = cia.clone();
        damaged[content_at + 0x40] ^= 1;
        assert_eq!(&units(input, &damaged)?.units[0].text.bytes, &text);
        let damaged = member_details(&damaged)?;
        assert!(
            listed.contains(first)
                && listed.contains(second)
                && shifted.contains(first)
                && shifted.contains(second)
                && omitted.contains(first)
                && !omitted.contains("CIA content 12:")
                && damaged
                    .contains("CIA content 12: ID f00d0001, 64 bytes, checksum does not match."),
            "Full: {listed}\nShifted: {shifted}\nOmitted: {omitted}\nDamaged: {damaged}"
        );
        let mut omission = Vec::new();
        let mut present = Vec::new();
        for (archive, output) in [(&cia, &mut present), (&sparse, &mut omission)] {
            let mut out = relift_progress::Reporter::new(
                output,
                Box::new(relift_progress::ManualClock::new()),
                relift_progress::Mode::Plain,
                false,
                100,
                relift_progress::Verbosity::Normal,
            );
            report_cia(&mut out, &cia::parse(archive)?);
        }
        assert!(present.is_empty());
        sparse[0x20] &= !0x10;
        let Err(absent_boot) = units(input, &sparse) else {
            return Err("import must refuse an absent boot program".into());
        };
        assert_eq!(
            (
                String::from_utf8(omission)?.trim(),
                absent_boot.to_string().as_str()
            ),
            (
                "The CIA omits 1 listed content item.",
                "The CIA does not contain its boot program."
            )
        );

        let boot_size_at = records_at + 2 * 0x30 + 8;
        cia[boot_size_at..boot_size_at + 8].copy_from_slice(&((total + 1) as u64).to_be_bytes());
        rejects(&cia, "CIA content ranges exceed the declared section")?;
        cia[boot_size_at..boot_size_at + 8].copy_from_slice(&(cx.len() as u64).to_be_bytes());
        cia[ticket_title] ^= 1;
        rejects(&cia, "CIA ticket and title metadata disagree on title ID")?;
        cia[ticket_title] ^= 1;

        let mut with_meta = cia.clone();
        let meta_at = with_meta.len().next_multiple_of(0x40);
        let icon = relift_3ds_formats::synth::smdh(&Default::default());
        let meta_size = 0x400 + icon.len();
        with_meta[0x14..0x18].copy_from_slice(&u32::try_from(meta_size)?.to_le_bytes());
        with_meta.resize(meta_at + meta_size, 0);
        with_meta[meta_at..meta_at + 8].copy_from_slice(&0x0004_0030_0000_8802u64.to_le_bytes());
        with_meta[meta_at + 0x300..meta_at + 0x304].copy_from_slice(&2u32.to_le_bytes());
        with_meta[meta_at + 0x400..].copy_from_slice(&icon);
        assert_eq!(&units(input, &with_meta)?.units[0].text.bytes, &text);
        let meta = cia::parse(&with_meta)?.meta.ok_or("missing CIA footer")?;
        assert_eq!(meta.dependencies[0], 0x0004_0030_0000_8802);
        assert!(meta.dependencies[1..].iter().all(|&id| id == 0));
        assert_eq!(meta.core_version, 2);
        assert_eq!(meta.icon, Some(relift_3ds_formats::Smdh::parse(&icon)?));
        let mut no_icon = with_meta[..meta_at + 0x400].to_vec();
        no_icon[0x14..0x18].copy_from_slice(&0x400u32.to_le_bytes());
        assert_eq!(&units(input, &no_icon)?.units[0].text.bytes, &text);
        assert!(cia::parse(&no_icon)?.meta.is_some_and(|m| m.icon.is_none()));
        let mut invalid_icon = with_meta.clone();
        invalid_icon[meta_at + 0x400] ^= 1;
        let mut odd_size = with_meta.clone();
        odd_size.push(0);
        odd_size[0x14..0x18].copy_from_slice(&u32::try_from(meta_size + 1)?.to_le_bytes());
        let mut short_footer = with_meta[..meta_at + 0x300].to_vec();
        short_footer[0x14..0x18].copy_from_slice(&0x300u32.to_le_bytes());
        let errors_expected = "The CIA's info section is damaged or incomplete.";
        let malformed = [
            invalid_icon.as_slice(),
            odd_size.as_slice(),
            short_footer.as_slice(),
            &with_meta[..with_meta.len() - 1],
        ];
        let mismatches: Vec<_> = malformed
            .into_iter()
            .enumerate()
            .filter_map(|(case, bytes)| match units(input, bytes) {
                Ok(_) => Some(format!("case {case}: unexpectedly imported")),
                Err(err) if err.to_string() != errors_expected => {
                    Some(format!("case {case}: {err}"))
                }
                Err(_) => None,
            })
            .collect();
        assert!(mismatches.is_empty(), "{}", mismatches.join("\n"));

        cia[records_at + 7] = 1;
        rejects(&cia, "encrypted CIA content 0x0007")?;
        Ok(())
    }

    #[test]
    fn a_simple_plain_cia_imports_a_single_bounded_program() -> Result<(), BoxError> {
        use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch, words};

        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let cx = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            ..Default::default()
        });
        let content_at = 0x2040;
        let mut archive = vec![0; content_at];
        archive[..4].copy_from_slice(&0x2020u32.to_le_bytes());
        archive[6..8].copy_from_slice(&0xffu16.to_le_bytes());
        archive[0x18..0x20].copy_from_slice(&u64::try_from(cx.len())?.to_le_bytes());
        archive.extend_from_slice(&cx);
        let input = kind_of(&archive).ok_or("Simple CIA was not detected")?;
        assert_eq!(input, Input::Cia);
        assert_eq!(&units(input, &archive)?.units[0].text.bytes, &text);
        archive.pop();
        let Err(error) = units(input, &archive) else {
            return Err("Simple CIA accepted a truncated program".into());
        };
        assert!(
            error
                .to_string()
                .contains("CIA content section exceeds file bounds")
        );
        Ok(())
    }

    #[test]
    fn a_plain_cci_imports_only_its_bounded_executable_partition() -> Result<(), BoxError> {
        use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch, words};

        let text = words(&[0xE12F_FF1E]);
        let mut code = vec![0; 0x2100];
        code[..text.len()].copy_from_slice(&text);
        let inner = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            ..Default::default()
        });
        let units_count = u32::try_from(inner.len().div_ceil(0x400))?;
        let mut cci = vec![0; 0x4000];
        cci[0x100..0x104].copy_from_slice(b"NCSD");
        cci[0x104..0x108].copy_from_slice(&(16 + units_count + 10).to_le_bytes());
        cci[0x108..0x110].copy_from_slice(&inner[0x108..0x110]);
        cci[0x110] = 1;
        cci[0x120..0x124].copy_from_slice(&16u32.to_le_bytes());
        cci[0x124..0x128].copy_from_slice(&units_count.to_le_bytes());
        cci[0x18C] = 1;
        cci[0x18D] = 1;
        cci[0x18E] = 1;
        cci[0x190..0x198].copy_from_slice(&inner[0x108..0x110]);
        cci.extend_from_slice(&inner);
        cci.resize(0x4000 + usize::try_from(units_count)? * 0x400, 0);
        let input = kind_of(&cci).ok_or("NCSD magic was not detected")?;
        let card = cci_partition(&cci)?;
        assert_eq!(card.media_unit, 0x400);
        assert_eq!(card.media_id.to_le_bytes(), inner[0x108..0x110]);
        let imported = units(input, &cci)?;
        assert_eq!(&imported.units[0].text.bytes, &text);

        let mut companion = cci.clone();
        let start = companion.len();
        companion.extend_from_slice(&ncch(&NcchSpec {
            exheader: None,
            extra: vec![("sample".to_owned(), vec![0x39; 32])],
            romfs: Vec::new(),
            ..Default::default()
        }));
        companion.resize(companion.len().next_multiple_of(0x400), 0);
        let length = companion.len() - start;
        companion[0x112] = 1;
        companion[0x11A] = 0x47;
        companion[0x180..0x184].copy_from_slice(&0x288u32.to_le_bytes());
        companion[0x184..0x188].copy_from_slice(&0x200u32.to_le_bytes());
        companion[0x130..0x134].copy_from_slice(&u32::try_from(start / 0x400)?.to_le_bytes());
        companion[0x134..0x138].copy_from_slice(&u32::try_from(length / 0x400)?.to_le_bytes());
        companion[0x1A0..0x1A8].copy_from_slice(&0x0123_4567_89AB_CDEFu64.to_le_bytes());
        assert_eq!(&units(input, &companion)?.units[0].text.bytes, &text);
        let card = cci_partition(&companion)?;
        let mut report = Vec::new();
        {
            let mut out = relift_progress::Reporter::new(
                &mut report,
                Box::new(relift_progress::ManualClock::new()),
                relift_progress::Mode::Plain,
                false,
                100,
                relift_progress::Verbosity::Verbose,
            );
            report_cci(&mut out, &card);
        }
        let report = String::from_utf8(report)?;
        let media_size = (16 + u64::from(units_count) + 10) * 0x400;
        assert!(
            report.contains(&format!("CCI card type 1, declared media size {media_size} bytes, additional header size 648, sector zero offset 512"))
                && report.contains(&format!("CCI partition 2: filesystem 1, ID 0123456789abcdef, offset {start}, length {length}, type tag 47"))
                && !report.contains("CCI partition 1:"),
            "{report}"
        );

        let mut clipped_companion = companion;
        clipped_companion.pop();
        let error =
            units(input, &clipped_companion).expect_err("a secondary extent must fit the file");
        assert!(
            error
                .to_string()
                .contains("partition is outside the card image")
        );

        let mut mismatched = cci.clone();
        mismatched[0x190] ^= 1;
        let repacked = units(input, &mismatched)?;
        assert_eq!(&repacked.units[0].text.bytes, &text);
        let card = cci_partition(&mismatched)?;
        assert_eq!(card.partition_id, card.ncch_id ^ 1);

        let mut bad_units = cci.clone();
        bad_units[0x18E] = 23;
        let err = units(input, &bad_units).expect_err("media units must fit the documented width");
        assert!(err.to_string().contains("invalid NCSD media unit"), "{err}");

        let mut bad_type = cci.clone();
        bad_type[0x110] = 3;
        let err = units(input, &bad_type).expect_err("firmware is not executable content");
        assert!(
            err.to_string().contains("partition zero filesystem"),
            "{err}"
        );

        let mut clipped = cci.clone();
        clipped[0x124..0x128].copy_from_slice(&(units_count - 1).to_le_bytes());
        assert!(units(input, &clipped).is_err());

        let mut overlap = cci.clone();
        let first = overlap[0x120..0x128].to_vec();
        overlap[0x111] = 1;
        overlap[0x128..0x130].copy_from_slice(&first);
        assert!(units(input, &overlap).is_err());

        cci[0x4000 + 0x18F] = 0;
        let err = units(input, &cci).expect_err("encrypted execution must be refused");
        assert!(err.to_string().contains("encrypted"), "{err}");
        Ok(())
    }

    #[test]
    fn save_identity_survives_a_project_move() -> Result<(), BoxError> {
        let root = std::env::temp_dir().join(format!("relift-3ds-save-{}", std::process::id()));
        let before = root.join("before");
        let after = root.join("after");
        std::fs::create_dir_all(&before)?;
        let bytes = relift_3ds_formats::synth::x3dsx(&relift_3ds_formats::synth::X3dsxSpec {
            code: vec![0xE12F_FF1E],
            ..Default::default()
        });
        relift_cache::write_if_changed(&before.join("game.3dsx"), &bytes)?;
        let first = save_identity(Input::X3dsx, &std::fs::read(before.join("game.3dsx"))?)?;
        std::fs::rename(&before, &after)?;
        let second = save_identity(Input::X3dsx, &std::fs::read(after.join("game.3dsx"))?)?;
        std::fs::remove_dir_all(&root)?;
        assert_eq!(first, second);
        assert_eq!(first, relift_3ds::program::sha256_hex(&bytes));
        Ok(())
    }

    #[test]
    fn save_identity_prefers_nonzero_ncch_program_id() -> Result<(), BoxError> {
        let mut image =
            relift_3ds_formats::synth::ncch(&relift_3ds_formats::synth::NcchSpec::default());
        assert_eq!(save_identity(Input::Cxi, &image)?, "0004000000123400");
        image[0x118..0x120].fill(0);
        assert_eq!(
            save_identity(Input::Cxi, &image)?,
            relift_3ds::program::sha256_hex(&image)
        );
        Ok(())
    }

    fn test_font() -> (Vec<u8>, Vec<u32>) {
        let mut f = relift_3ds_formats::sysfont::build(relift_3ds_formats::sysfont::GLYPHS)
            .expect("the glyph source builds");
        f.line_feed = 21;
        f.layout()
    }

    fn game(text: &str) -> toml::Value {
        let mut game = toml::from_str::<toml::Table>(text).expect("toml")["game"].clone();
        game.as_table_mut()
            .expect("game table")
            .insert("guest".into(), "3ds".into());
        game
    }

    #[test]
    fn without_game_font_relifts_own_font_is_served() {
        let dir = std::env::temp_dir().join(format!("relift-3ds-font-none-{}", std::process::id()));
        assert!(
            read_font(None, &game("[game]\nguest = \"3ds\"\n"), &dir)
                .expect("no font is fine")
                .is_none()
        );
        assert!(!dir.join("font.bin").exists());
    }

    #[test]
    fn a_bound_font_does_not_require_a_manifest_path() {
        let root =
            std::env::temp_dir().join(format!("relift-3ds-font-bound-{}", std::process::id()));
        std::fs::create_dir_all(&root).expect("scratch dir");
        let path = root.join("bound-font.bin");
        let (bytes, ptrs) = test_font();
        let dump = relift_3ds_formats::synth::shared_font_block(
            &bytes,
            &ptrs,
            2,
            relift_3ds_formats::shared_font::CONSOLE_BASE,
        );
        relift_cache::write_if_changed(&path, &dump).expect("font fixture");
        let game = game("[game]\nguest = \"3ds\"\n");
        let result =
            read_font(Some(&path), &game, &root.join("import")).expect("valid system file");
        std::fs::remove_dir_all(&root).expect("cleanup");
        assert_eq!(result.expect("bound font").font.bytes, bytes);
    }

    #[test]
    fn a_named_font_is_read_staged_and_pinned() {
        let root = std::env::temp_dir().join(format!("relift-3ds-font-pin-{}", std::process::id()));
        let (bytes, ptrs) = test_font();
        let dump = relift_3ds_formats::synth::shared_font_block(
            &bytes,
            &ptrs,
            2,
            relift_3ds_formats::shared_font::CONSOLE_BASE,
        );
        let file = root.join("my font.bin");
        let dir = root.join("import");
        std::fs::create_dir_all(&root).expect("dir");
        relift_cache::write_if_changed(&file, &dump).expect("write");
        let named = format!("[game]\nfont = {}\n", quote(&file.display().to_string()));
        let f = read_font(None, &game(&named), &dir)
            .expect("reads")
            .expect("a font");
        assert_eq!(f.font.bytes, bytes);
        assert_eq!(f.font.pointers, ptrs);
        assert_eq!(f.font.region, 2);
        let sha = relift_stage::hex(&relift_stage::sha256(&dump));
        assert_eq!(f.record.as_deref(), Some(sha.as_str()));
        assert_eq!(std::fs::read(dir.join("font.bin")).expect("staged"), dump);

        let manifest = root.join("relift.toml");
        relift_cache::write_if_changed(&manifest, named.as_bytes()).expect("write");
        record_font_sha(&manifest, &sha).expect("record");
        let pinned = std::fs::read_to_string(&manifest).expect("read");
        assert!(
            pinned.contains(&format!("font_sha256 = \"{sha}\"")),
            "{pinned}"
        );
        let f = read_font(None, &game(&pinned), &dir)
            .expect("pinned")
            .expect("font");
        assert!(f.record.is_none());

        std::fs::remove_file(&file).expect("remove");
        let f = read_font(None, &game(&pinned), &dir)
            .expect("the staged copy")
            .expect("font");
        assert_eq!(f.font.bytes, bytes);

        let other = relift_3ds_formats::synth::shared_font_block(&bytes, &ptrs, 3, 0x1800_0000);
        relift_cache::write_if_changed(&file, &other).expect("write");
        let err = read_font(None, &game(&pinned), &dir)
            .err()
            .expect("a mismatch")
            .to_string();
        assert!(err.contains("does not match game.font_sha256"), "{err}");

        relift_cache::write_if_changed(&file, b"just some bytes, no font here at all")
            .expect("write");
        let err = read_font(None, &game(&named), &dir)
            .err()
            .expect("refused")
            .to_string();
        assert!(err.contains("is not a 3DS shared font"), "{err}");
        assert_eq!(
            std::fs::read(dir.join("font.bin")).expect("valid staged copy"),
            dump
        );
        let err = read_font(None, &game("[game]\nfont = \"\"\n"), &dir)
            .err()
            .expect("refused")
            .to_string();
        assert!(err.contains("game.font must be"), "{err}");
        let bad_pin = format!("{named}font_sha256 = \"abc\"\n");
        let err = read_font(None, &game(&bad_pin), &dir)
            .err()
            .expect("refused")
            .to_string();
        assert!(err.contains("64 hex digits"), "{err}");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn program_c_hands_the_runtime_the_users_font() {
        let font = relift_3ds::program::UserFont {
            size: 0x4000,
            pointers: vec![0x24, 0x28],
            region: 2,
        };
        let lifted = relift_3ds::program::Lifted {
            units: Vec::new(),
            instructions: 0,
            unlifted: Vec::new(),
        };
        let with = relift_3ds::program::program_c(
            ("t", "project-id"),
            &lifted,
            &[],
            0x100000,
            0x4000,
            0x30,
            None,
            None,
            Some(&font),
            None,
            None,
        );
        assert!(
            with.contains("rl_3ds_user_font, 0x4000u, font_pointers, 2u, 2u"),
            "{with}"
        );
        assert!(with.contains("\"project-id\", units,"), "{with}");
        assert!(with.contains(", &font, NULL };"), "{with}");
        let without = relift_3ds::program::program_c(
            ("t", "project-id"),
            &lifted,
            &[],
            0x100000,
            0x4000,
            0x30,
            None,
            None,
            None,
            None,
            None,
        );
        assert!(
            without.contains(", NULL, rl_3ds_uploads, NULL, NULL };"),
            "{without}"
        );
        assert!(!without.contains("rl_3ds_user_font"));
    }

    #[test]
    fn a_synthetic_3dsx_imports_to_one_unit() {
        let x = relift_3ds_formats::synth::x3dsx(&relift_3ds_formats::synth::X3dsxSpec {
            code: vec![0xE3A0_0000, 0xEF00_0003],
            ..Default::default()
        });
        let p = units(Input::X3dsx, &x).expect("reads");
        assert_eq!(p.units.len(), 1);
        assert_eq!(p.units[0].text.base, 0x0010_0000);
    }
}
