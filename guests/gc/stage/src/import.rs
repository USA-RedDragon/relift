//! Cache the logical GameCube ISO without buffering the entire disc.
use std::fs;
use std::io::{self, Read, Seek, Write};
use std::path::Path;

use relift_gc_formats::disc;
use relift_progress::{Line, Paint, duration};
use relift_stage::{BoxError, Toolkit, Ui};

/// Probe by signature rather than the extension shared by other consoles.
#[must_use]
pub fn is_disc(path: &Path) -> bool {
    disc::is_disc(path)
}

/// Stream the logical disc through the cache so an unchanged image keeps its mtime.
fn copy_disc(mut source: impl Read + Seek, out: &Path) -> io::Result<()> {
    source.rewind()?;
    let mut file = relift_cache::StreamWriter::new(&out.join("disc.iso"))?;
    let mut buf = vec![0; 1 << 16];
    loop {
        let n = source.read(&mut buf)?;
        if n == 0 {
            break;
        }
        file.write_all(&buf[..n])?;
    }
    file.finish()?;
    Ok(())
}

const COEFFICIENTS: &str = "dsp_coef.bin";
const COEFFICIENT_BYTES: usize = 4096;

fn coefficient_bytes(path: &Path) -> io::Result<Vec<u8>> {
    let mut bytes = Vec::with_capacity(COEFFICIENT_BYTES + 1);
    fs::File::open(path)?
        .take((COEFFICIENT_BYTES + 1) as u64)
        .read_to_end(&mut bytes)?;
    Ok(bytes)
}

fn validated_coefficients(path: &Path) -> Result<Vec<u8>, BoxError> {
    let bytes = coefficient_bytes(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if bytes.len() != COEFFICIENT_BYTES {
        return Err(format!(
            "{}: AX coefficient table must have 4096 bytes",
            path.display()
        )
        .into());
    }
    for phase in bytes[..3 * 128 * 8].as_chunks::<8>().0 {
        let sum: i32 = phase
            .as_chunks::<2>()
            .0
            .iter()
            .map(|&tap| i32::from(i16::from_be_bytes(tap)))
            .sum();
        if !(0x4000..=0xc000).contains(&sum) {
            return Err(format!("{}: AX coefficient phase is out of range", path.display()).into());
        }
    }
    Ok(bytes)
}

/// Import a disc into the project's cache and identify it in `relift.toml`.
///
/// # Errors
/// The disc is unreadable, invalid or mismatched with the project's pin,
/// or the cache or manifest cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    import_with_system_data(tk, path, None, ui)
}

/// [`import`] with the Wii DSP coefficient table of the folder `system`
/// gives (and whether a different table may be replaced).
///
/// # Errors
///
/// As [`import`], or the table is missing, malformed, or differs from the
/// imported one without `replace`.
pub fn import_with_system_data(
    tk: &mut dyn Toolkit,
    path: &Path,
    system: Option<(&Path, bool)>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let mut source = disc::open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let boot = disc::boot(&mut source).map_err(|e| format!("{}: {e}", path.display()))?;
    if system.is_some() && !boot.wii {
        return Err("--system-data is only for Wii DSP coefficient tables on this guest".into());
    }
    let manifest = Path::new("relift.toml");
    let pin = if manifest.try_exists()? {
        tk.merged(manifest)?
    } else {
        toml::Table::new()
    };
    tk.check_pin(&pin, "gc", (&boot.title_id, u32::from(boot.version)))?;
    let out = tk.import_dir_of(pin.get("game").and_then(toml::Value::as_table))?;
    fs::create_dir_all(&out)?;
    let coefficient_path = out.join(COEFFICIENTS);
    let coefficients = if let Some((directory, replace)) = system {
        let bytes = validated_coefficients(&directory.join(COEFFICIENTS))?;
        let lock = relift_cache::lock_file(&out.join("dsp_coef.lock"))?;
        match coefficient_bytes(&coefficient_path) {
            Ok(old) if old != bytes && !replace => {
                return Err(format!(
                    "{} already contains a different table; use --replace-system-data to replace it",
                    coefficient_path.display()
                )
                .into());
            }
            Ok(_) => {}
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => return Err(format!("{}: {e}", coefficient_path.display()).into()),
        }
        Some((bytes, lock))
    } else {
        None
    };
    copy_disc(source, &out)?;
    relift_cache::write_if_changed(&out.join("main.dol"), &boot.dol)?;
    relift_cache::write_if_changed(&out.join("apploader.img"), &boot.apploader)?;
    if let Some((bytes, _lock)) = coefficients {
        relift_cache::write_if_changed(&coefficient_path, &bytes)?;
        let digest = relift_stage::hex(&relift_stage::sha256(&bytes));
        relift_cache::write_if_changed(
            &out.join("dsp_coef.sha256"),
            format!("{digest}  {COEFFICIENTS}\n").as_bytes(),
        )?;
        ui.note(
            &Line::new()
                .text("Wii AX coefficient table is structurally screened, not authenticated."),
        );
    }
    let model = if boot.wii { "model = \"wii\"\n" } else { "" };
    let console = if boot.wii { "Wii" } else { "GameCube" };
    let text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"gc\"\n{model}title = {}\ntitle_id = {}\nversion = {}\nimport_dir = {}\n",
        toml::Value::String(boot.title.clone()),
        toml::Value::String(boot.title_id),
        boot.version,
        toml::Value::String(tk.import_dir_value(&out)?),
    );
    let wrote = tk.write_stub(manifest, &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {} ({console}), into {}{}, {}",
        boot.title,
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}
