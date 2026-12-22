//! `relift push`: copies a project's game data onto a phone where the app
//! built by `relift build --target <t>` reads it, and checks every file
//! against the current local files. The data is one plain
//! RomFS image per romfs (`romfs.img`, `dlc/<title id>/<index>/romfs.img`;
//! crate::gamedata), written beside the build first when the import holds
//! the romfs as a map or a tree, so a game with hundreds of thousands of
//! romfs files is a handful of copies.
//!
//! - iOS: into the app's Documents with `xcrun devicectl`. Matching sizes
//!   are verified by hashing a copy read back from the device.
//! - Android: into the app's external files folder with `adb push`, checked
//!   with `stat` and `sha256sum` on the device. `adb push` makes its folders
//!   the shell's, mode 2770, which the app cannot enter, so every folder
//!   under the data that the app does not own is opened to all (`a+rx`; the
//!   files are already readable by all) and checked again.
//!
//! The app separately checks the data against its packaged manifest at start.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_switch_formats::romfs_image::{self, Found, IMAGE_NAME};

use crate::datamanifest::Entry;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;
use relift_progress::Line;

const ROUNDS: usize = 3;

fn to_copy<'a>(
    dev: &dyn Device,
    entries: &'a [Entry],
) -> Result<Vec<(&'a Entry, Option<u64>)>, BoxError> {
    let have = dev.sizes()?;
    let mut bad = Vec::new();
    for e in entries {
        let got = have.get(&e.name).copied();
        if got != Some(e.size)
            || (!e.sha256.is_empty() && !dev.sha256(&e.name)?.eq_ignore_ascii_case(&e.sha256))
        {
            bad.push((e, got));
        }
    }
    Ok(bad)
}

/// The SHA-256 (hex) of the file at `path`, read in blocks.
fn sha256_file(path: &Path) -> std::io::Result<String> {
    use sha2::Digest as _;
    use std::io::Read as _;
    let mut f = std::fs::File::open(path)?;
    let mut h = sha2::Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    Ok(h.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

/// A phone the data goes to.
trait Device {
    fn copy(&self, local: &Path, remote: &str) -> Result<(), BoxError>;
    /// Every file under the data folders, by manifest name, with its size.
    fn sizes(&self) -> Result<BTreeMap<String, u64>, BoxError>;
    fn sha256(&self, remote: &str) -> Result<String, BoxError> {
        Err(format!("cannot verify the bytes of {remote}").into())
    }
    /// Makes the copied data readable by the app; the folders it still
    /// cannot read, by manifest name.
    fn open_up(&self) -> Result<Vec<String>, BoxError> {
        Ok(Vec::new())
    }
    /// The `shaders/device.json` the app wrote at its last start (the
    /// capabilities its shader table must be made for), when the device
    /// lets a push read it.
    fn device_caps(&self) -> Option<Vec<u8>> {
        None
    }
}

struct Readback(PathBuf);

impl Drop for Readback {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

impl Readback {
    fn new(work: &Path) -> std::io::Result<Self> {
        let pid = std::process::id();
        for n in 0..100 {
            let path = work.join(format!(".push-readback-{pid}-{n}"));
            match crate::paths::private_dir(&path) {
                Ok(()) => return Ok(Self(path)),
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
        Err(std::io::Error::new(
            std::io::ErrorKind::AlreadyExists,
            "could not allocate a push readback directory",
        ))
    }
}

struct Ios {
    device: String,
    bundle: String,
    work: PathBuf,
}

impl Ios {
    fn base(&self) -> Vec<String> {
        [
            "--device",
            &self.device,
            "--domain-type",
            "appDataContainer",
            "--domain-identifier",
            &self.bundle,
        ]
        .map(String::from)
        .into()
    }
}

fn run(cmd: &mut std::process::Command, what: &str) -> Result<std::process::Output, BoxError> {
    let out = cmd.output().map_err(|e| format!("{what}: {e}"))?;
    if !out.status.success() {
        let err = String::from_utf8_lossy(&out.stderr);
        let tail: String = err
            .chars()
            .rev()
            .take(600)
            .collect::<String>()
            .chars()
            .rev()
            .collect();
        return Err(format!("{what} failed: {tail}").into());
    }
    Ok(out)
}

fn walk_json<'a>(v: &'a serde_json::Value, out: &mut Vec<&'a serde_json::Value>) {
    match v {
        serde_json::Value::Object(m) => {
            out.push(v);
            for x in m.values() {
                walk_json(x, out);
            }
        }
        serde_json::Value::Array(a) => {
            for x in a {
                walk_json(x, out);
            }
        }
        _ => {}
    }
}

/// The files of a `devicectl device info files --json-output` listing of
/// `Documents/<root>`, named `<root>/<path>` (`<path>` for an empty root).
fn ios_listing(json: &str, root: &str) -> Result<BTreeMap<String, u64>, BoxError> {
    let v: serde_json::Value = serde_json::from_str(json)?;
    let mut all = Vec::new();
    walk_json(&v, &mut all);
    let mut out = BTreeMap::new();
    for o in all {
        let (Some(rel), Some(dir), Some(size)) = (
            o.get("relativePath").and_then(|x| x.as_str()),
            o.pointer("/resources/isDirectory")
                .and_then(serde_json::Value::as_bool),
            o.pointer("/metadata/size")
                .and_then(serde_json::Value::as_u64),
        ) else {
            continue;
        };
        if !dir {
            let name = if root.is_empty() {
                rel.to_string()
            } else {
                format!("{root}/{rel}")
            };
            out.insert(name, size);
        }
    }
    Ok(out)
}

impl Device for Ios {
    fn copy(&self, local: &Path, remote: &str) -> Result<(), BoxError> {
        run(
            relift_proc::command("xcrun")
                .args(["devicectl", "device", "copy", "to"])
                .args(self.base())
                .arg("--source")
                .arg(local)
                .args(["--destination", &format!("Documents/{remote}")]),
            "devicectl copy",
        )?;
        Ok(())
    }

    fn sizes(&self) -> Result<BTreeMap<String, u64>, BoxError> {
        let mut out = BTreeMap::new();
        let scratch = Readback::new(&self.work)?;
        for (root, sub) in [
            ("", "Documents"),
            ("dlc", "Documents/dlc"),
            ("shaders", "Documents/shaders"),
        ] {
            let json = scratch.0.join(format!(
                "push-{}.json",
                if root.is_empty() { "top" } else { root }
            ));
            let _ = relift_proc::command("xcrun")
                .args(["devicectl", "device", "info", "files"])
                .args(self.base())
                .args(["--subdirectory", sub, "--json-output"])
                .arg(&json)
                .output();
            if let Ok(text) = std::fs::read_to_string(&json) {
                out.extend(
                    ios_listing(&text, root)?
                        .into_iter()
                        .filter(|(n, _)| is_data_name(n)),
                );
            }
        }
        Ok(out)
    }

    fn sha256(&self, remote: &str) -> Result<String, BoxError> {
        let scratch = Readback::new(&self.work)?;
        let received = scratch.0.join("received");
        run(
            relift_proc::command("xcrun")
                .args(["devicectl", "device", "copy", "from"])
                .args(self.base())
                .args(["--source", &format!("Documents/{remote}"), "--destination"])
                .arg(&received),
            "devicectl copy from",
        )?;
        Ok(sha256_file(&received)?)
    }
}

struct Android {
    adb: PathBuf,
    serial: String,
    dir: String,
    package: String,
}

impl Android {
    fn adb(&self) -> std::process::Command {
        let mut c = relift_proc::command(&self.adb);
        c.args(["-s", &self.serial]);
        c
    }
}

/// The `<size> <path>` lines `stat -c '%s %n'` prints, named relative to `dir`.
fn android_listing(text: &str, dir: &str) -> BTreeMap<String, u64> {
    let prefix = format!("{}/", dir.trim_end_matches('/'));
    text.lines()
        .filter_map(|l| {
            let (size, path) = l.split_once(' ')?;
            Some((path.strip_prefix(&prefix)?.to_string(), size.parse().ok()?))
        })
        .collect()
}

fn pipeline_records(data: &[u8]) -> Option<(usize, &[u8])> {
    let (header, records) = data.split_at_checked(128)?;
    if !header.starts_with(b"RLPLK003") {
        return None;
    }
    let size = u32::from_le_bytes(header[120..124].try_into().ok()?) as usize;
    let count = u32::from_le_bytes(header[124..128].try_into().ok()?) as usize;
    (size > 0 && (1..1 << 20).contains(&count) && size.checked_mul(count) == Some(records.len()))
        .then_some((size, records))
}

fn merge_pipelines(previous: &[u8], recorded: &[u8]) -> Option<Vec<u8>> {
    let (size, current) = pipeline_records(recorded)?;
    let earlier = pipeline_records(previous)
        .filter(|(n, _)| *n == size)
        .map_or(&[][..], |(_, data)| data);
    let mut seen = std::collections::HashSet::new();
    let mut output = recorded[..128].to_vec();
    for record in earlier.chunks_exact(size).chain(current.chunks_exact(size)) {
        if seen.insert(record) {
            if seen.len() >= 1 << 20 {
                return None;
            }
            output.extend_from_slice(record);
        }
    }
    output[124..128].copy_from_slice(&u32::try_from(seen.len()).ok()?.to_le_bytes());
    Some(output)
}

impl Android {
    fn keep_pipelines(&self, dir: &Path) -> Result<(), BoxError> {
        let cache = "files/.local/share/relift/pipeline-cache";
        let read = |cmd: &str, path: &str| {
            self.adb()
                .args(["exec-out", "run-as", &self.package, cmd, path])
                .output()
                .ok()
                .filter(|o| o.status.success())
                .map(|o| o.stdout)
        };
        let Some(list) = read("ls", cache) else {
            return Ok(());
        };
        for uuid in String::from_utf8_lossy(&list)
            .split_ascii_whitespace()
            .filter(|id| crate::switch::shaders::pipeline_uuid(id))
        {
            let Some(data) = read("cat", &format!("{cache}/{uuid}/pipeline-keys.bin")) else {
                continue;
            };
            let path = dir.join(format!("pipelines-{uuid}.bin"));
            let old = match std::fs::read(&path) {
                Ok(bytes) => bytes,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => Vec::new(),
                Err(e) => return Err(e.into()),
            };
            if let Some(merged) = merge_pipelines(&old, &data) {
                std::fs::create_dir_all(dir)?;
                relift_cache::write_if_changed(&path, &merged)?;
            }
        }
        Ok(())
    }
}

impl Device for Android {
    fn copy(&self, local: &Path, remote: &str) -> Result<(), BoxError> {
        let dst = format!("{}/{remote}", self.dir);
        let parent = dst.rsplit_once('/').map_or(dst.as_str(), |(p, _)| p);
        let mkdir = format!("mkdir -p {}", crate::paths::shell_quote(parent));
        run(self.adb().args(["shell", &mkdir]), "adb shell mkdir")?;
        run(self.adb().arg("push").arg(local).arg(&dst), "adb push")?;
        Ok(())
    }

    fn sizes(&self) -> Result<BTreeMap<String, u64>, BoxError> {
        let out = run(
            self.adb()
                .args(["shell", &android_sizes_command(&self.dir)]),
            "adb shell stat",
        )?;
        Ok(android_listing(
            &String::from_utf8_lossy(&out.stdout),
            &self.dir,
        ))
    }

    fn sha256(&self, remote: &str) -> Result<String, BoxError> {
        let command = format!(
            "sha256sum < {}",
            crate::paths::shell_quote(&format!("{}/{remote}", self.dir))
        );
        let out = run(self.adb().args(["shell", &command]), "adb shell sha256sum")?;
        let digest = std::str::from_utf8(&out.stdout)?
            .split_ascii_whitespace()
            .next()
            .filter(|s| s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit()))
            .ok_or_else(|| format!("adb shell sha256sum: no digest for {remote}"))?;
        Ok(digest.to_string())
    }

    fn open_up(&self) -> Result<Vec<String>, BoxError> {
        run(
            self.adb()
                .args(["shell", &android_open_command(&self.dir, &self.package)]),
            "adb shell chmod",
        )?;
        let out = run(
            self.adb()
                .args(["shell", &android_closed_command(&self.dir, &self.package)]),
            "adb shell find",
        )?;
        Ok(android_names(
            &String::from_utf8_lossy(&out.stdout),
            &self.dir,
        ))
    }

    fn device_caps(&self) -> Option<Vec<u8>> {
        let out = self
            .adb()
            .args([
                "exec-out",
                "run-as",
                &self.package,
                "cat",
                "files/shaders/device.json",
            ])
            .output()
            .ok()?;
        (out.status.success() && out.stdout.starts_with(b"{")).then_some(out.stdout)
    }
}

/// The paths of `text`, one per line, named relative to `dir`.
fn android_names(text: &str, dir: &str) -> Vec<String> {
    let prefix = format!("{}/", dir.trim_end_matches('/'));
    text.lines()
        .filter_map(|l| l.strip_prefix(&prefix).map(String::from))
        .collect()
}

/// Whether `name` (relative to the data folder) is game data a push checks:
/// the game's image, a file under `dlc/` or a shader table under `shaders/`.
fn is_data_name(name: &str) -> bool {
    name == IMAGE_NAME || name.starts_with("dlc/") || name.starts_with("shaders/")
}

/// The data under `dir`, for a device shell `for` list.
fn android_roots(dir: &str) -> String {
    format!("'{dir}'/{IMAGE_NAME} '{dir}'/dlc '{dir}'/shaders")
}

/// The device command that prints `<size> <path>` for every data file: one
/// `find` streams the names to `xargs`, which runs `stat` on as many as fit
/// in one argument list at a time.
fn android_sizes_command(dir: &str) -> String {
    format!(
        "for r in {}; do [ -e \"$r\" ] || continue; find \"$r\" -type f -print0 | xargs -0 -r stat -c '%s %n' || exit 1; done",
        android_roots(dir)
    )
}

/// The shell words that set `u` and `g` to the user and group the app
/// `package` keeps its external files under: its user from the package
/// manager (the folder `dir` itself may be root's, when a push made it
/// before the app's first start), else the owner of `dir`; the group of the
/// app's own folder above `dir`, which the system made.
fn android_owner(dir: &str, package: &str) -> String {
    format!(
        "u=$(pm list packages -U '{package}' | sed -n 's/^package:{package} uid:\\([0-9]*\\).*/\\1/p' | head -n 1); \
         [ -n \"$u\" ] || u=$(stat -c %u '{dir}') || exit 1; g=$(stat -c %g '{dir}/..') || exit 1"
    )
}

/// The device command that gives the app `package` its data: as root (a
/// rooted device's adbd), `dir` and every data file and folder another user
/// owns are handed to the app's user and group (see [`android_owner`]), as
/// the app cannot enter a folder root made there even when it is open to
/// all; otherwise every data folder the app does not own and that is not
/// yet open is opened to all.
fn android_open_command(dir: &str, package: &str) -> String {
    format!(
        "{}; if [ \"$(id -u)\" = 0 ] && [ \"$(stat -c %u '{dir}')\" != \"$u\" ]; then chown \"$u:$g\" '{dir}' || exit 1; fi; for r in {}; do [ -e \"$r\" ] || continue; if [ \"$(id -u)\" = 0 ]; then find \"$r\" ! -user \"$u\" -print0 | xargs -0 -r chown \"$u:$g\" || exit 1; fi; [ -d \"$r\" ] || continue; find \"$r\" -type d ! -user \"$u\" ! -perm -005 -print0 | xargs -0 -r chmod a+rx || exit 1; done",
        android_owner(dir, package),
        android_roots(dir)
    )
}

/// The device command that prints the data the app still cannot use: as
/// root, anything another user owns; otherwise folders owned by another
/// user and closed to others.
fn android_closed_command(dir: &str, package: &str) -> String {
    format!(
        "{}; for r in {}; do [ -e \"$r\" ] || continue; if [ \"$(id -u)\" = 0 ]; then find \"$r\" ! -user \"$u\" || exit 1; elif [ -d \"$r\" ]; then find \"$r\" -type d ! -user \"$u\" ! -perm -005 || exit 1; fi; done",
        android_owner(dir, package),
        android_roots(dir)
    )
}

fn first_bad(bad: &[(&Entry, Option<u64>)]) -> String {
    match bad.first() {
        Some((e, None)) => format!("{} is missing", e.name),
        Some((e, Some(s))) if *s == e.size => format!("{} checksum mismatch (SHA-256)", e.name),
        Some((e, Some(s))) => format!("{} is {s} bytes, expected {}", e.name, e.size),
        None => String::new(),
    }
}

/// Opens the data on `dev` to the app, failing on a folder it still cannot
/// enter.
fn opened(dev: &dyn Device) -> Result<(), BoxError> {
    let closed = dev.open_up()?;
    match closed.first() {
        None => Ok(()),
        Some(first) => Err(format!(
            "{} data folders stay closed to the app after chmod; first: {first}",
            closed.len()
        )
        .into()),
    }
}

/// The local file of every entry: the import's own plain image
/// where it has one, else the image written into `<work>/data` from the
/// map or tree (only where it changed).
fn local_images(
    import: &Path,
    work: &Path,
    ui: &mut Ui,
) -> Result<BTreeMap<String, PathBuf>, BoxError> {
    let mut out = BTreeMap::new();
    for u in crate::gamedata::units(import)? {
        let name = u.image_name();
        let path = match &u.found {
            Found::Image(p) => p.clone(),
            _ => {
                let dst = work.join("data").join(&name);
                ui.note(&Line::new().text(format!(
                    "writing {} from {}",
                    dst.display(),
                    u.found.path().display()
                )));
                romfs_image::flatten(u.found.path(), &dst, &mut |_| {})
                    .map_err(|e| format!("{}: {e}", u.found.path().display()))?;
                dst
            }
        };
        out.insert(name, path);
    }
    Ok(out)
}

/// Adds the build's shader tables and its program pack to what a push
/// copies, as `shaders/<file>`; the app reads them from there, and makes its
/// own tables from the pack when the pushed ones do not fit its device. Their hash is of the
/// file's content; the app's manifest does not list these files.
fn add_shader_tables(
    out: &Path,
    target: &str,
    entries: &mut Vec<Entry>,
    local: &mut BTreeMap<String, PathBuf>,
) -> Result<(), BoxError> {
    let pack = out
        .join(crate::switch::shaders::DIR)
        .join(relift_gpu_table::PACK);
    let pack = pack.is_file().then_some(pack);
    let mut tables = crate::switch::shaders::tables_for(out, Some(target));
    if tables.is_empty() {
        tables = crate::switch::shaders::pipeline_lists(&crate::switch::shaders::target_dir(
            out, target,
        ));
    }
    for f in tables.into_iter().chain(pack) {
        let Some(file) = f.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let name = format!("shaders/{file}");
        entries.push(Entry {
            name: name.clone(),
            size: std::fs::metadata(&f)?.len(),
            sha256: sha256_file(&f)?,
        });
        local.insert(name, f);
    }
    Ok(())
}

fn push_to(
    dev: &dyn Device,
    local: &BTreeMap<String, PathBuf>,
    entries: &[Entry],
    ui: &mut Ui,
) -> Result<(), BoxError> {
    for round in 0..ROUNDS {
        let bad = to_copy(dev, entries)?;
        if bad.is_empty() {
            return opened(dev);
        }
        ui.note(&Line::new().text(format!(
            "push round {}: copying {} of {} files",
            round + 1,
            bad.len(),
            entries.len()
        )));
        for (e, _) in &bad {
            let src = local
                .get(&e.name)
                .ok_or_else(|| format!("{}: no local file to copy", e.name))?;
            dev.copy(src, &e.name)?;
        }
    }
    let bad = to_copy(dev, entries)?;
    if bad.is_empty() {
        return opened(dev);
    }
    Err(format!(
        "{} of {} files still differ after {ROUNDS} copies; first: {}",
        bad.len(),
        entries.len(),
        first_bad(&bad)
    )
    .into())
}

/// Pushes the project's game data to `target`'s app on `device` (default:
/// the one connected device).
///
/// # Errors
///
/// No data, no device, a failed copy or data that still differs from the
/// manifest after the copies.
pub fn run_push(
    settings: &Settings,
    target: &str,
    device: Option<&str>,
    ui: &mut Ui,
) -> Result<(), BoxError> {
    let import = crate::build::import_dir(settings)?;
    let (name, out) = crate::build::project_out(settings)?;
    let work = out.join(target);
    std::fs::create_dir_all(&work)?;
    let row = ui.row("");
    ui.begin(row, "push");
    let mut local = local_images(&import, &work, ui)?;
    if local.is_empty() {
        return Err(format!("{}: no romfs or dlc to push", import.display()).into());
    }
    let mut entries = Vec::with_capacity(local.len());
    for (name, path) in &local {
        entries.push(Entry {
            name: name.clone(),
            size: std::fs::metadata(path)?.len(),
            sha256: sha256_file(path)?,
        });
    }
    let what = match crate::cross::target(target)? {
        Some(crate::cross::Target::Ios(t)) if t.sdk != "macosx" => {
            let bundle = if settings.package.ios_id.is_empty() {
                crate::ios::default_bundle_id(&name)
            } else {
                settings.package.ios_id.clone()
            };
            let device = match device {
                Some(d) => d.to_string(),
                None => ios_device(&work)?,
            };
            let dev = Ios {
                device,
                bundle: bundle.clone(),
                work: work.clone(),
            };
            add_shader_tables(&out, target, &mut entries, &mut local)?;
            push_to(&dev, &local, &entries, ui)?;
            format!("{bundle} Documents")
        }
        Some(crate::cross::Target::Android(_)) => {
            let package = if settings.package.android_id.is_empty() {
                crate::android::default_package(&name)
            } else {
                settings.package.android_id.clone()
            };
            let dir = format!("/sdcard/Android/data/{package}/files");
            let adb = adb(settings);
            let serial = android_serial(&adb, device)?;
            let dev = Android {
                adb,
                serial,
                dir: dir.clone(),
                package,
            };
            dev.keep_pipelines(&crate::switch::shaders::target_dir(&out, target))?;
            add_shader_tables(&out, target, &mut entries, &mut local)?;
            push_to(&dev, &local, &entries, ui)?;
            if !crate::switch::shaders::tables(&out).is_empty()
                && let Some(note) = fetch_caps(&dev, &out, target)?
            {
                ui.note(&Line::new().paint(relift_progress::Paint::Yellow, note));
            }
            dir
        }
        Some(crate::cross::Target::Ios(_)) | None => {
            return Err("relift push needs --target ios-arm64 or android-arm64".into());
        }
    };
    let bytes: u64 = entries.iter().map(|e| e.size).sum();
    ui.done(
        row,
        Line::new().text(format!(
            "{} files, {} MiB in {what}, sizes and SHA-256 digests match local files",
            entries.len(),
            bytes >> 20
        )),
    );
    Ok(())
}

/// Keeps the capabilities the app on `dev` wrote as the device file of
/// `target`'s shader table (crate::switch::shaders::target_dir) when they are new or
/// changed (another driver, an update), and says that a build is due; also
/// says when the app has neither a table nor the program pack to make one,
/// and the device cannot tell.
fn fetch_caps(dev: &dyn Device, out: &Path, target: &str) -> Result<Option<String>, BoxError> {
    let want = crate::switch::shaders::target_dir(out, target).join("device.json");
    let have = std::fs::read(&want).ok();
    let table = !crate::switch::shaders::tables_for(out, Some(target)).is_empty()
        || out
            .join(crate::switch::shaders::DIR)
            .join(relift_gpu_table::PACK)
            .is_file();
    match dev.device_caps() {
        Some(caps) if have.as_deref() != Some(caps.as_slice()) => {
            if let Some(d) = want.parent() {
                std::fs::create_dir_all(d)?;
            }
            relift_cache::write_if_changed(&want, &caps)?;
            Ok(Some(format!(
                "the app's device capabilities are now {}; the app makes its shader tables for them \
                 itself at its next start (or build again and push to ship them made)",
                want.display()
            )))
        }
        Some(_) => Ok(None),
        None if table => Ok(None),
        None => Ok(Some(format!(
            "no shader table for {target}: start the app once (it writes its shaders/device.json), then \
             push again to fetch it, or copy it to {}",
            want.display()
        ))),
    }
}

fn adb(settings: &Settings) -> PathBuf {
    let sdk = &settings.toolchain.android_sdk;
    let p = sdk.join("platform-tools").join("adb");
    if !sdk.as_os_str().is_empty() && p.is_file() {
        return p;
    }
    std::env::var_os("ANDROID_HOME")
        .map(|h| PathBuf::from(h).join("platform-tools").join("adb"))
        .filter(|p| p.is_file())
        .unwrap_or_else(|| PathBuf::from("adb"))
}

/// Resolve once so routing cannot change mid-push if connected devices change.
fn android_serial(adb: &Path, device: Option<&str>) -> Result<String, BoxError> {
    let mut cmd = relift_proc::command(adb);
    if let Some(device) = device {
        cmd.args(["-s", device]);
    }
    let out = run(cmd.arg("get-serialno"), "adb get-serialno")?;
    let serial = std::str::from_utf8(&out.stdout)?.trim();
    if serial.is_empty() || serial == "unknown" {
        return Err("adb get-serialno: no connected device".into());
    }
    Ok(serial.to_string())
}

/// The identifier of the one connected iOS device.
fn ios_device(work: &Path) -> Result<String, BoxError> {
    let scratch = Readback::new(work)?;
    let json = scratch.0.join("devices.json");
    run(
        relift_proc::command("xcrun")
            .args(["devicectl", "list", "devices", "--json-output"])
            .arg(&json),
        "devicectl list devices",
    )?;
    let v: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(&json)?)?;
    let ids: Vec<String> = v
        .pointer("/result/devices")
        .and_then(serde_json::Value::as_array)
        .into_iter()
        .flatten()
        .filter(|d| {
            d.pointer("/connectionProperties/tunnelState")
                .and_then(serde_json::Value::as_str)
                .is_some_and(|s| s != "unavailable")
        })
        .filter_map(|d| {
            d.get("identifier")
                .and_then(serde_json::Value::as_str)
                .map(String::from)
        })
        .collect();
    match ids.as_slice() {
        [one] => Ok(one.clone()),
        [] => Err("no iOS device connected (xcrun devicectl list devices)".into()),
        _ => Err(format!(
            "{} iOS devices connected: pick one with --device",
            ids.len()
        )
        .into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(target_os = "linux")]
    #[test]
    fn android_copies_and_hashes_the_literal_manifest_path() {
        use std::os::unix::fs::PermissionsExt as _;
        let scratch = Readback::new(&std::env::temp_dir()).unwrap();
        let adb = scratch.0.join("fake-adb");
        relift_cache::write_if_changed(
            &adb,
            br#"#!/bin/sh
set -eu
[ "$1" = -s ] && [ "$2" = selected ] || exit 1
case "$3" in
  shell) [ "$#" = 4 ]; exec /bin/sh -c "$4" ;;
  push) [ "$#" = 5 ]; exec cp "$4" "$5" ;;
  *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        std::fs::set_permissions(&adb, std::fs::Permissions::from_mode(0o700)).unwrap();
        let dev = Android {
            adb,
            serial: "selected".into(),
            dir: scratch.0.display().to_string(),
            package: "test.app".into(),
        };
        let src = scratch.0.join("different-local-name");
        relift_cache::write_if_changed(&src, b"phone data").unwrap();
        let name = "data's folder/remote table";
        dev.copy(&src, name).unwrap();
        assert_eq!(dev.sha256(name).unwrap(), sha256_file(&src).unwrap());
    }

    #[test]
    fn pipeline_list_ships_without_a_table() {
        let out = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join(format!("../target/push-list-{}", std::process::id()));
        let dir = crate::switch::shaders::target_dir(&out, "android-arm64");
        let _ = std::fs::remove_dir_all(&out);
        std::fs::create_dir_all(&dir).unwrap();
        let mut entries = Vec::new();
        let mut local = BTreeMap::new();
        add_shader_tables(&out, "android-arm64", &mut entries, &mut local).unwrap();
        assert!(entries.is_empty());
        let file = "pipelines-0123456789abcdef0123456789abcdef.bin";
        relift_cache::write_if_changed(&dir.join(file), b"RLPLK003").unwrap();
        add_shader_tables(&out, "android-arm64", &mut entries, &mut local).unwrap();
        assert_eq!(local.get(&format!("shaders/{file}")), Some(&dir.join(file)));
        assert_eq!(entries.len(), 1);
        assert_eq!(entries[0].size, 8);
        std::fs::remove_dir_all(out).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn pipeline_recordings_extend_only_the_matching_driver_list() {
        use std::os::unix::fs::PermissionsExt;
        let out = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join(format!("../target/push-cache-{}", std::process::id()));
        let dir = crate::switch::shaders::target_dir(&out, "android-arm64");
        let _ = std::fs::remove_dir_all(&out);
        std::fs::create_dir_all(&dir).unwrap();
        let uuid = "0123456789abcdef0123456789abcdef";
        let other = "00000000000000000000000000000000";
        let path = dir.join(format!("pipelines-{uuid}.bin"));
        let adb = out.join("adb");
        let script = format!(
            "#!/bin/sh\ncase \"$*\" in\n'-s selected exec-out run-as example.app ls files/.local/share/relift/pipeline-cache') echo {uuid} {other} ../bad;;\n'-s selected exec-out run-as example.app cat files/.local/share/relift/pipeline-cache/{uuid}/pipeline-keys.bin') cat \"${{0%/*}}/recorded\";;\n*) exit 1;;\nesac\n"
        );
        relift_cache::write_if_changed(&adb, script.as_bytes()).unwrap();
        std::fs::set_permissions(&adb, std::fs::Permissions::from_mode(0o755)).unwrap();
        let dev = Android {
            adb,
            serial: "selected".into(),
            dir: String::new(),
            package: "example.app".into(),
        };
        let keys = |records: &[u8]| {
            let mut data = b"RLPLK003".to_vec();
            data.resize(120, 0);
            data.extend(4u32.to_le_bytes());
            data.extend(u32::try_from(records.len() / 4).unwrap().to_le_bytes());
            data.extend(records);
            data
        };
        let mut odd = keys(b"aaaabbbb");
        odd[120..124].copy_from_slice(&8u32.to_le_bytes());
        assert!(merge_pipelines(&[], &odd).is_none());
        assert!(merge_pipelines(&[], &keys(b"abc")).is_none());
        let recorded = out.join("recorded");
        relift_cache::write_if_changed(&recorded, b"bad").unwrap();
        dev.keep_pipelines(&dir).unwrap();
        assert!(!path.exists());
        relift_cache::write_if_changed(&recorded, &keys(b"aaaabbbb")).unwrap();
        dev.keep_pipelines(&dir).unwrap();
        assert_eq!(std::fs::read(&path).unwrap(), keys(b"aaaabbbb"));
        relift_cache::write_if_changed(&recorded, &keys(b"bbbbcccc")).unwrap();
        dev.keep_pipelines(&dir).unwrap();
        dev.keep_pipelines(&dir).unwrap();
        assert_eq!(std::fs::read(&path).unwrap(), keys(b"aaaabbbbcccc"));
        assert!(!dir.join(format!("pipelines-{other}.bin")).exists());
        std::fs::remove_dir_all(out).unwrap();
    }

    #[test]
    fn ios_listing_keeps_files_named_under_their_root() {
        let j = r#"{"result":{"files":[
            {"relativePath":"as","resources":{"isDirectory":true},"metadata":{"size":96}},
            {"relativePath":"as/boot.asb","resources":{"isDirectory":false},"metadata":{"size":30864}}]}}"#;
        let m = ios_listing(j, "dlc").unwrap();
        assert_eq!(m.len(), 1);
        assert_eq!(m["dlc/as/boot.asb"], 30864);
        let top = r#"{"result":{"files":[
            {"relativePath":"romfs.img","resources":{"isDirectory":false},"metadata":{"size":7}}]}}"#;
        assert_eq!(ios_listing(top, "").unwrap()["romfs.img"], 7);
        assert!(is_data_name("romfs.img") && is_data_name("dlc/01/0/romfs.img"));
        assert!(is_data_name("shaders/table.rlspv"));
        assert!(!is_data_name("save/x"));
    }

    #[test]
    fn android_listing_strips_the_data_folder() {
        let m = android_listing(
            "3 /sdcard/x/files/romfs/a\n2 /elsewhere/b\n",
            "/sdcard/x/files",
        );
        assert_eq!(m.len(), 1);
        assert_eq!(m["romfs/a"], 3);
    }

    #[test]
    fn android_sizes_stream_names_through_xargs() {
        let cmd = android_sizes_command("/sdcard/x/files");
        assert!(!cmd.contains("-exec"), "{cmd}");
        assert!(cmd.contains("-print0 | xargs -0 -r stat"), "{cmd}");
    }

    /// The device's `stat -c` and `xargs -r` are toybox's, which GNU's match;
    /// the BSD tools of macOS lack them.
    #[cfg(target_os = "linux")]
    #[test]
    fn android_sizes_list_every_file_of_a_large_tree() {
        let d = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("target")
            .join(format!("relift-push-sizes-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("dlc/a b")).unwrap();
        for i in 0..3000 {
            relift_cache::write_if_changed(&d.join(format!("dlc/a b/file {i:05}")), b"xy").unwrap();
        }
        relift_cache::write_if_changed(&d.join("romfs.img"), b"xyz").unwrap();
        relift_cache::write_if_changed(&d.join("other"), b"o").unwrap();
        let dir = d.to_str().unwrap();
        let out = relift_proc::command("sh")
            .arg("-c")
            .arg(android_sizes_command(dir))
            .output()
            .unwrap();
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
        let m = android_listing(&String::from_utf8_lossy(&out.stdout), dir);
        assert_eq!(m.len(), 3001);
        assert_eq!(m["dlc/a b/file 02999"], 2);
        assert_eq!(m["romfs.img"], 3);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn android_open_up_only_touches_folders_the_app_does_not_own() {
        for cmd in [
            android_open_command("/sdcard/x/files", "dev.x"),
            android_closed_command("/sdcard/x/files", "dev.x"),
        ] {
            assert!(
                cmd.starts_with("u=$(pm list packages -U 'dev.x' | sed -n 's/^package:dev.x uid:"),
                "the app's user comes from the package manager: {cmd}"
            );
            assert!(
                cmd.contains("[ -n \"$u\" ] || u=$(stat -c %u '/sdcard/x/files')"),
                "{cmd}"
            );
            assert!(
                cmd.contains("g=$(stat -c %g '/sdcard/x/files/..')"),
                "{cmd}"
            );
            assert!(cmd.contains("-type d ! -user \"$u\" ! -perm -005"), "{cmd}");
            assert!(!cmd.contains("-exec"), "{cmd}");
        }
        assert!(android_open_command("/d", "p").contains("xargs -0 -r chmod a+rx"));
        let open = android_open_command("/d", "p");
        assert!(
            open.contains("[ \"$(stat -c %u '/d')\" != \"$u\" ]; then chown \"$u:$g\" '/d'"),
            "a files folder a push made before the app's first start is handed over too: {open}"
        );
        let root = open
            .find("if [ \"$(id -u)\" = 0 ]")
            .expect("a root shell hands the data over");
        let chown = open
            .find("! -user \"$u\" -print0 | xargs -0 -r chown \"$u:$g\"")
            .unwrap();
        assert!(
            root < chown && chown < open.find("chmod a+rx").unwrap(),
            "{open}"
        );
        assert!(open.contains("g=$(stat -c %g '/d/..')"), "{open}");
        let closed = android_closed_command("/d", "p");
        assert!(
            closed.contains("if [ \"$(id -u)\" = 0 ]; then find \"$r\" ! -user \"$u\" ||"),
            "as root anything another user owns is closed to the app: {closed}"
        );
        assert_eq!(
            android_names("/sdcard/x/files/romfs/a\n/elsewhere/b\n", "/sdcard/x/files"),
            ["romfs/a"]
        );
    }

    struct Caps(Option<Vec<u8>>);

    impl Device for Caps {
        fn copy(&self, _: &Path, _: &str) -> Result<(), BoxError> {
            Ok(())
        }
        fn sizes(&self) -> Result<BTreeMap<String, u64>, BoxError> {
            Ok(BTreeMap::new())
        }
        fn device_caps(&self) -> Option<Vec<u8>> {
            self.0.clone()
        }
    }

    #[test]
    fn a_push_keeps_the_apps_device_capabilities_for_the_targets_table() {
        let out = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("target")
            .join(format!("relift-push-caps-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&out);
        let t = "android-arm64";
        let want = crate::switch::shaders::target_dir(&out, t).join("device.json");
        let none = fetch_caps(&Caps(None), &out, t).unwrap().unwrap();
        assert!(none.contains("no shader table for android-arm64"), "{none}");
        let a = Caps(Some(b"{\"a\": 1}".to_vec()));
        let note = fetch_caps(&a, &out, t).unwrap().unwrap();
        assert!(note.contains("build again"), "{note}");
        assert_eq!(std::fs::read(&want).unwrap(), b"{\"a\": 1}");
        assert!(
            fetch_caps(&a, &out, t).unwrap().is_none(),
            "the same capabilities need no build"
        );
        let b = Caps(Some(b"{\"b\": 2}".to_vec()));
        assert!(
            fetch_caps(&b, &out, t).unwrap().is_some(),
            "another driver's need a build"
        );
        assert_eq!(std::fs::read(&want).unwrap(), b"{\"b\": 2}");
        std::fs::remove_dir_all(&out).unwrap();
    }

    struct Fake {
        files: BTreeMap<String, u64>,
        closed: Vec<String>,
        opened: std::cell::Cell<usize>,
        copied: std::cell::RefCell<Vec<(PathBuf, String)>>,
    }

    impl Device for Fake {
        fn copy(&self, local: &Path, remote: &str) -> Result<(), BoxError> {
            self.copied
                .borrow_mut()
                .push((local.to_path_buf(), remote.to_string()));
            Ok(())
        }
        fn sizes(&self) -> Result<BTreeMap<String, u64>, BoxError> {
            Ok(self.files.clone())
        }
        fn open_up(&self) -> Result<Vec<String>, BoxError> {
            self.opened.set(self.opened.get() + 1);
            Ok(self.closed.clone())
        }
    }

    #[test]
    fn a_push_whose_files_match_still_opens_the_folders_and_fails_on_closed_ones() {
        let entries = [Entry {
            name: "romfs.img".into(),
            size: 3,
            sha256: String::new(),
        }];
        let mut ui = relift_progress::Reporter::new(
            std::io::stderr(),
            Box::new(relift_progress::ManualClock::new()),
            relift_progress::Mode::Plain,
            false,
            80,
            relift_progress::Verbosity::Quiet,
        );
        let ok = Fake {
            files: [("romfs.img".to_string(), 3)].into(),
            closed: Vec::new(),
            opened: 0.into(),
            copied: Vec::new().into(),
        };
        let local = BTreeMap::new();
        push_to(&ok, &local, &entries, &mut ui).unwrap();
        assert_eq!(ok.opened.get(), 1);
        assert!(ok.copied.borrow().is_empty());
        let closed = Fake {
            closed: vec!["dlc".into()],
            ..ok
        };
        let e = push_to(&closed, &local, &entries, &mut ui).unwrap_err();
        assert!(e.to_string().contains("first: dlc"), "{e}");
    }

    #[test]
    fn a_push_copies_each_image_that_differs_and_names_what_stays_wrong() {
        let entries = [
            Entry {
                name: "dlc/01/0/romfs.img".into(),
                size: 2,
                sha256: String::new(),
            },
            Entry {
                name: "romfs.img".into(),
                size: 3,
                sha256: String::new(),
            },
        ];
        let mut ui = relift_progress::Reporter::new(
            std::io::stderr(),
            Box::new(relift_progress::ManualClock::new()),
            relift_progress::Mode::Plain,
            false,
            80,
            relift_progress::Verbosity::Quiet,
        );
        let dev = Fake {
            files: [("dlc/01/0/romfs.img".to_string(), 2)].into(),
            closed: Vec::new(),
            opened: 0.into(),
            copied: Vec::new().into(),
        };
        let local: BTreeMap<String, PathBuf> = [
            ("romfs.img".to_string(), PathBuf::from("/w/romfs.img")),
            ("dlc/01/0/romfs.img".to_string(), PathBuf::from("/w/d.img")),
        ]
        .into();
        let e = push_to(&dev, &local, &entries, &mut ui).unwrap_err();
        assert!(e.to_string().contains("romfs.img is missing"), "{e}");
        let copied = dev.copied.borrow();
        assert_eq!(copied.len(), ROUNDS);
        assert!(
            copied
                .iter()
                .all(|(l, r)| l == Path::new("/w/romfs.img") && r == "romfs.img")
        );
    }

    #[test]
    fn a_files_hash_is_its_content_sha256() {
        let p = std::env::temp_dir().join(format!("relift-push-hash-{}", std::process::id()));
        relift_cache::write_if_changed(&p, b"abc").unwrap();
        assert_eq!(
            sha256_file(&p).unwrap(),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        std::fs::remove_file(&p).unwrap();
    }
}
