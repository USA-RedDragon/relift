//! The Linux release output: an AppImage of the game that runs on a
//! mainstream distribution with nothing installed beyond glibc and the
//! system's graphics stack.
//!
//! `relift build` makes the program as before, then lays out an AppDir
//! (`AppRun`, the desktop file, the icon, `usr/bin/<game>`, the shared
//! libraries it needs under `usr/lib`, the self-description, the licenses
//! of what is bundled, and the romfs and DLC images a Switch game reads) and
//! gives it to `appimagetool`, which adds the type 2 runtime and a squashfs
//! image.
//!
//! Never bundled, always the system's: glibc, the Vulkan loader and the GPU
//! drivers, X11, Wayland, the audio servers (SDL3 loads those itself when it
//! runs). Saves, settings and the Switch SD card go to the per-user folder,
//! never into the AppImage.

use std::path::{Path, PathBuf};

use relift_info::Info;
use relift_progress::{Line, Paint};

use crate::elfdeps;
use crate::import::BoxError;
use crate::settings::Settings;
use crate::ui::Ui;

mod inspect;

pub(crate) use inspect::read_info;

/// Where the self-description sits inside the AppImage.
pub const INFO_PATH: &str = "usr/share/relift/info.json";

const APPIMAGE_RUNTIME_NOTICES: &[u8] =
    include_bytes!("../licenses/appimage-runtime/appimage-runtime-NOTICES.txt");

/// Libraries that always come from the system: the C library family, the
/// compiler runtimes, the graphics stack and the display servers' clients.
const SYSTEM: &[&str] = &[
    "ld-linux",
    "ld64.so",
    "libc.so",
    "libm.so",
    "libdl.so",
    "libpthread.so",
    "librt.so",
    "libutil.so",
    "libresolv.so",
    "libnsl.so",
    "libcrypt.so",
    "libanl.so",
    "libgcc_s.so",
    "libstdc++.so",
    "libvulkan.so",
    "libGL.so",
    "libGLX.so",
    "libGLdispatch.so",
    "libOpenGL.so",
    "libEGL.so",
    "libGLESv2.so",
    "libdrm.so",
    "libgbm.so",
    "libX11.so",
    "libXext.so",
    "libxcb.so",
    "libwayland-client.so",
    "libwayland-cursor.so",
    "libwayland-egl.so",
    "libasound.so",
    "libpulse.so",
    "libpipewire-0.3.so",
    "libudev.so",
    "libdbus-1.so",
];

/// A bundled library the licenses file can name: file name prefix,
/// component, SPDX license, home page, and the directories where a
/// distribution keeps its license texts.
struct Known {
    prefix: &'static str,
    component: &'static str,
    license: &'static str,
    url: &'static str,
    texts: &'static [&'static str],
}

const KNOWN: &[Known] = &[
    Known {
        prefix: "libSDL3",
        component: "SDL3",
        license: "Zlib",
        url: "https://libsdl.org",
        texts: &[
            "/usr/share/licenses/sdl3",
            "/usr/share/doc/libsdl3-0",
            "/usr/share/doc/libsdl3",
        ],
    },
    Known {
        prefix: "libopus",
        component: "Opus",
        license: "BSD-3-Clause",
        url: "https://opus-codec.org",
        texts: &[
            "/usr/share/licenses/opus",
            "/usr/share/doc/libopus0",
            "/usr/share/doc/libopus",
        ],
    },
];

/// What `relift build` asks of packaging.
pub struct Request<'a> {
    /// The project name.
    pub name: &'a str,
    /// The built program.
    pub exe: &'a Path,
    pub(crate) screenfx_llvm: bool,
    /// The import directory of a Switch game, whose romfs and DLC go into
    /// the AppImage as plain images (crate::gamedata).
    pub import: Option<&'a Path>,
    /// The build's shader tables and program pack
    /// (crate::switch::shaders::packaged), which go into the
    /// AppImage beside the data.
    pub shaders: &'a [PathBuf],
    /// The build's fallback fonts (crate::switch::fonts::packaged), which go into
    /// `usr/share/relift/fonts`, where the program finds them from its own
    /// location.
    pub fonts: Option<&'a Path>,
}

/// When to build the AppImage.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Policy {
    /// When `appimagetool` is found; say so when it is not.
    Auto,
    /// Always: no `appimagetool` is an error.
    Always,
    /// Never.
    Never,
}

impl Policy {
    /// The setting's value.
    ///
    /// # Errors
    ///
    /// The value is none of `auto`, `always`, `never`.
    pub fn parse(s: &str) -> Result<Policy, String> {
        match s {
            "auto" => Ok(Policy::Auto),
            "always" => Ok(Policy::Always),
            "never" => Ok(Policy::Never),
            other => Err(format!(
                "package.appimage: {other:?} is not auto, always or never"
            )),
        }
    }
}

pub(crate) use crate::progname::slug;

pub(crate) fn display_name(info: &Info, fallback: &str) -> String {
    let pick = info.identity.title(&[]).unwrap_or(fallback);
    let clean: String = pick.chars().filter(|c| !c.is_control()).collect();
    let clean = clean.trim();
    if clean.is_empty() {
        fallback.to_string()
    } else {
        clean.to_string()
    }
}

fn is_system(soname: &str) -> bool {
    SYSTEM.iter().any(|p| soname.starts_with(p))
}

pub(crate) fn default_search() -> Vec<PathBuf> {
    let multiarch = format!("{}-linux-gnu", std::env::consts::ARCH);
    [
        "/lib64".to_string(),
        "/usr/lib64".to_string(),
        format!("/lib/{multiarch}"),
        format!("/usr/lib/{multiarch}"),
        "/usr/lib".to_string(),
        "/lib".to_string(),
        "/usr/local/lib".to_string(),
    ]
    .into_iter()
    .map(PathBuf::from)
    .collect()
}

/// A shared library to bundle: the name the loader asks for and the file.
#[derive(Debug, PartialEq, Eq)]
pub struct Bundled {
    pub soname: String,
    pub path: PathBuf,
}

/// The libraries `exe` needs that the system cannot be relied on to have,
/// transitively, found along the search path of each file, then
/// `LD_LIBRARY_PATH`, then the standard directories.
///
/// # Errors
///
/// A file is not a readable ELF file, or a needed library is nowhere.
pub fn resolve(exe: &Path, extra: &[PathBuf]) -> Result<Vec<Bundled>, BoxError> {
    let mut found: Vec<Bundled> = Vec::new();
    let mut todo = vec![exe.to_path_buf()];
    let mut seen = std::collections::BTreeSet::new();
    while let Some(file) = todo.pop() {
        let bytes = std::fs::read(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        let deps = elfdeps::read(&bytes).map_err(|e| format!("{}: {e}", file.display()))?;
        let mut dirs: Vec<PathBuf> = deps.search.iter().map(PathBuf::from).collect();
        dirs.extend(extra.iter().cloned());
        dirs.extend(default_search());
        for need in deps.needed {
            if is_system(&need) || !seen.insert(need.clone()) {
                continue;
            }
            let path = dirs
                .iter()
                .map(|d| d.join(&need))
                .find(|p| p.is_file())
                .ok_or_else(|| {
                    format!(
                        "{} needs {need}, which is not installed here; install it, or point the build at it with LD_LIBRARY_PATH",
                        file.display()
                    )
                })?;
            let real = std::fs::canonicalize(&path)?;
            todo.push(real.clone());
            found.push(Bundled {
                soname: need,
                path: real,
            });
        }
    }
    found.sort_by(|a, b| a.soname.cmp(&b.soname));
    Ok(found)
}

/// The `AppRun` script: puts the bundled libraries on the loader's path,
/// points the program at the per-user folder for saves and at the shipped
/// data, and starts it with the user's arguments.
#[must_use]
pub fn app_run(
    slug: &str,
    platform: &str,
    has_romfs: bool,
    has_dlc: bool,
    has_shaders: bool,
) -> String {
    let q = crate::paths::shell_quote(slug);
    let mut s = String::from("#!/bin/sh\n");
    s.push_str("HERE=$(dirname \"$(readlink -f \"$0\")\")\n");
    s.push_str("export LD_LIBRARY_PATH=\"$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}\"\n");
    s.push_str(&format!(
        "case \"${{1:-}}\" in --relift-info) exec \"$HERE/usr/bin/\"{q} \"$@\" ;; esac\n"
    ));
    s.push_str(&format!(
        "DATA=\"${{XDG_DATA_HOME:-${{HOME:-.}}/.local/share}}/\"{q}\n"
    ));
    let mut args = String::new();
    match platform {
        "switch" => {
            s.push_str("mkdir -p \"$DATA/save\" \"$DATA/sdmc\"\n");
            s.push_str(": \"${RELIFT_SAVE:=$DATA/save}\"\n");
            s.push_str(": \"${RELIFT_SDMC:=$DATA/sdmc}\"\n");
            s.push_str("export RELIFT_SAVE RELIFT_SDMC\n");
            s.push_str(": \"${RELIFT_NVN_SHADERS:=$DATA/shaders}\"\nexport RELIFT_NVN_SHADERS\n");
        }
        "gba" => {
            s.push_str("mkdir -p \"$DATA/save\"\n");
            s.push_str(": \"${RELIFT_SAVE:=$DATA/save}\"\n");
            s.push_str("export RELIFT_SAVE\n");
        }
        "gb" | "gbc" => {
            s.push_str("mkdir -p \"$DATA\"\n");
            args.push_str(&format!(" --save \"$DATA/\"{q}\".sav\""));
        }
        _ => {}
    }
    if has_romfs {
        s.push_str(
            ": \"${RELIFT_ROMFS:=$HERE/usr/share/relift/romfs.img}\"\nexport RELIFT_ROMFS\n",
        );
    }
    if has_dlc {
        s.push_str(": \"${RELIFT_DLC:=$HERE/usr/share/relift/dlc}\"\nexport RELIFT_DLC\n");
    }
    if has_shaders {
        s.push_str(
            ": \"${RELIFT_NVN_TABLES:=$HERE/usr/share/relift/shaders}\"\nexport RELIFT_NVN_TABLES\n",
        );
    }
    s.push_str(&format!("exec \"$HERE/usr/bin/\"{q}{args} \"$@\"\n"));
    s
}

/// The `.desktop` file.
#[must_use]
pub fn desktop_file(slug: &str, name: &str, platform: &str, game: bool) -> String {
    let comment = match platform {
        "switch" => "Nintendo Switch game",
        "gb" => "Game Boy game",
        "gbc" => "Game Boy Color game",
        "gba" => "Game Boy Advance game",
        "nds" => "Nintendo DS game",
        "sms" => "Master System game",
        "ngp" => "Neo Geo Pocket game",
        "ngpc" => "Neo Geo Pocket Color game",
        "gg" => "Game Gear game",
        "sg1000" => "SG-1000 game",
        "cv" => "ColecoVision game",
        "msx1" => "MSX game",
        "linux" => "Program",
        _ => "Game",
    };
    let categories = if game { "Game;" } else { "Utility;" };
    format!(
        "[Desktop Entry]\nType=Application\nName={name}\nComment={comment}, built with relift\nExec={slug}\nIcon={slug}\nCategories={categories}\nTerminal=false\n"
    )
}

fn licenses_file(name: &str, bundled: &[Bundled], switch: bool) -> String {
    let mut s = format!(
        "{name}\n\nThis AppImage holds a program built with relift and these third-party components.\nThe source program's code and data remain subject to their rights holders' terms.\n\n- relift-owned runtime code: MIT (the text is in relift-LICENSE); incorporated components retain their own licenses. Recompilation does not grant rights to the guest code or data\n- AppImage type 2 runtime ({}), the start of this file: runtime-owned code is MIT; statically linked dependencies retain their own licenses (including libfuse LGPL terms). See appimage-runtime-NOTICES.txt for full texts, corresponding source and relinking instructions.\n",
        crate::appimage_runtime::TAG
    );
    s.push_str("- FXAA 3.11 (NVIDIA, Timothy Lottes), ported into the runtime's anti-aliasing option: BSD-3-Clause (the text is in fxaa-LICENSE)\n");
    s.push_str("- CMAA2 (Filip Strugar, Intel, GameTechDev/CMAA2), ported into the runtime's anti-aliasing option: Apache-2.0, https://github.com/GameTechDev/CMAA2 (the text is in cmaa2-LICENSE)\n");
    s.push_str("- SMAA (Jorge Jimenez et al., iryoku/smaa), compiled into the runtime's anti-aliasing option: MIT, https://github.com/iryoku/smaa (the text is in smaa-LICENSE)\n");
    s.push_str("- AMD FidelityFX Super Resolution 1 (GPUOpen-Effects/FidelityFX-FSR), compiled into the runtime's upscaler option: MIT, https://github.com/GPUOpen-Effects/FidelityFX-FSR (the text is in fsr1-LICENSE)\n");
    s.push_str("- NVIDIA Image Scaling (NVIDIAGameWorks/NVIDIAImageScaling), compiled into the runtime's upscaler option: MIT, https://github.com/NVIDIAGameWorks/NVIDIAImageScaling (the text is in nis-LICENSE)\n");
    s.push_str("- Snapdragon Game Super Resolution 1 (SnapdragonGameStudios/snapdragon-gsr), ported into the runtime's upscaler option: BSD-3-Clause, https://github.com/SnapdragonGameStudios/snapdragon-gsr (the text is in sgsr-LICENSE)\n");
    s.push_str("- RenderDoc in-application API header (Baldur Karlsson), compiled into the runtime's capture trigger: MIT, https://github.com/baldurk/renderdoc (the text is in renderdoc-LICENSE)\n");
    s.push_str("- AMD FidelityFX Super Resolution 2 (GPUOpen-Effects/FidelityFX-FSR2), compiled into the runtime's upscaler option: MIT, https://github.com/GPUOpen-Effects/FidelityFX-FSR2 (the text is in fsr2-LICENSE)\n");
    s.push_str("- AMD FidelityFX FSR 3 upscaler (GPUOpen-LibrariesAndSDKs/FidelityFX-SDK), compiled into the runtime's upscaler option: MIT, https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK (the text is in fsr3-LICENSE)\n");
    if switch {
        s.push_str("- Zstandard decoder (zstd v1.5.7), compiled into the program: BSD-3-Clause, https://github.com/facebook/zstd (the text is in zstd-LICENSE)\n");
        s.push_str(&format!("- dav1d AV1 decoder ({}, VideoLAN), compiled into the program when its source was available: BSD-2-Clause, https://code.videolan.org/videolan/dav1d (the text is in dav1d-LICENSE)\n", crate::runtime_link::DAV1D_VERSION));
    }
    for b in bundled {
        match KNOWN.iter().find(|k| b.soname.starts_with(k.prefix)) {
            Some(k) => s.push_str(&format!(
                "- {} ({}): {}, {}\n",
                k.component, b.soname, k.license, k.url
            )),
            None => s.push_str(&format!(
                "- {} (from {}): license not known to relift; see the package that provides it\n",
                b.soname,
                b.path.display()
            )),
        }
    }
    s.push_str("\nNot bundled, always the system's: the C library, the Vulkan loader, the GPU drivers, X11, Wayland and the audio servers.\n");
    s
}

fn write_licenses(
    root: &Path,
    slug: &str,
    name: &str,
    bundled: &[Bundled],
    switch: bool,
    screenfx_llvm: bool,
    exe: &Path,
) -> Result<(), BoxError> {
    let dir = root.join("usr/share/licenses").join(slug);
    std::fs::create_dir_all(&dir)?;
    relift_cache::write_if_changed(
        &dir.join("BUNDLED.txt"),
        licenses_file(name, bundled, switch).as_bytes(),
    )?;
    crate::runtime_notices::stage_dir_from_program(&dir, screenfx_llvm, exe)?;
    relift_cache::write_if_changed(
        &dir.join("type2-runtime-LICENSE"),
        crate::appimage_runtime::LICENSE.as_bytes(),
    )?;
    relift_cache::write_if_changed(
        &dir.join("appimage-runtime-NOTICES.txt"),
        APPIMAGE_RUNTIME_NOTICES,
    )?;
    for b in bundled {
        let Some(k) = KNOWN.iter().find(|k| b.soname.starts_with(k.prefix)) else {
            continue;
        };
        let Some(src) = k.texts.iter().map(Path::new).find(|d| d.is_dir()) else {
            continue;
        };
        for e in std::fs::read_dir(src)?.flatten() {
            let n = e.file_name().to_string_lossy().to_lowercase();
            if e.path().is_file()
                && ["license", "copying", "copyright", "notice"]
                    .iter()
                    .any(|w| n.contains(w))
            {
                relift_cache::write_if_changed(
                    &dir.join(format!("{}-{}", k.component, n)),
                    &std::fs::read(e.path())?,
                )?;
            }
        }
    }
    Ok(())
}

/// What a packaged build says about itself.
#[derive(Debug)]
pub struct Packaged {
    pub path: PathBuf,
    pub bundled: Vec<Bundled>,
    pub glibc: Option<(u32, u32)>,
}

fn arch() -> &'static str {
    std::env::consts::ARCH
}

/// Lays out the AppDir of `req` under `dir` and returns what it bundled.
///
/// # Errors
///
/// A needed library is missing, or a file cannot be written.
pub fn layout(req: &Request, info: &Info, dir: &Path) -> Result<Packaged, BoxError> {
    let slug = slug(req.name);
    let name = display_name(info, req.name);
    let platform = info.identity.platform.as_str();
    let _ = std::fs::remove_dir_all(dir);
    let bin = dir.join("usr/bin");
    let lib = dir.join("usr/lib");
    std::fs::create_dir_all(&bin)?;
    std::fs::create_dir_all(&lib)?;
    let exe_dest = bin.join(&slug);
    let host = req.exe.parent().ok_or("the program has no folder")?;
    crate::mods::data::package(host, &bin)?;
    relift_cache::write_if_changed(&exe_dest, &std::fs::read(req.exe)?)?;
    let ld: Vec<PathBuf> = std::env::var_os("LD_LIBRARY_PATH")
        .map(|p| std::env::split_paths(&p).collect())
        .unwrap_or_default();
    let bundled = resolve(req.exe, &ld)?;
    let mut glibc = elfdeps::read(&std::fs::read(req.exe)?)?.glibc;
    for b in &bundled {
        relift_cache::write_if_changed(&lib.join(&b.soname), &std::fs::read(&b.path)?)?;
        glibc = glibc.max(elfdeps::read(&std::fs::read(&b.path)?)?.glibc);
    }
    let share = dir.join("usr/share/relift");
    std::fs::create_dir_all(&share)?;
    let (romfs, dlc) = match req.import {
        Some(i) => crate::gamedata::write_images(i, &share, false)?,
        None => (false, false),
    };
    let has_shaders = !req.shaders.is_empty();
    crate::switch::shaders::install(req.shaders, &share.join("shaders"))?;
    if let Some(f) = req.fonts {
        crate::switch::fonts::install(f, &share.join("fonts"))?;
    }
    relift_cache::write_if_changed(&dir.join(INFO_PATH), &info.to_bytes())?;
    write_licenses(
        dir,
        &slug,
        &name,
        &bundled,
        platform == "switch",
        req.screenfx_llvm,
        req.exe,
    )?;
    let run = dir.join("AppRun");
    relift_cache::write_if_changed(
        &run,
        app_run(&slug, platform, romfs, dlc, has_shaders).as_bytes(),
    )?;
    relift_cache::write_if_changed(
        &dir.join(format!("{slug}.desktop")),
        desktop_file(&slug, &name, platform, info.identity.is_game()).as_bytes(),
    )?;
    let png = crate::icon::png(info.identity.icon.as_ref(), &name);
    relift_cache::write_if_changed(&dir.join(format!("{slug}.png")), &png)?;
    relift_cache::write_if_changed(&dir.join(".DirIcon"), &png)?;
    stage_modes(dir, &run, &exe_dest)?;
    Ok(Packaged {
        path: PathBuf::new(),
        bundled,
        glibc,
    })
}

/// Set the image's modes only on fresh AppDir entries, never on the build
/// folder or its inputs. A private umask must still apply outside the image.
#[cfg(unix)]
fn stage_modes(path: &Path, run: &Path, exe: &Path) -> std::io::Result<()> {
    use std::os::unix::fs::MetadataExt;

    let meta = std::fs::symlink_metadata(path)?;
    if meta.is_dir() {
        for entry in std::fs::read_dir(path)? {
            stage_modes(&entry?.path(), run, exe)?;
        }
        set_mode(path, 0o755)
    } else if meta.is_file() && meta.nlink() == 1 {
        set_mode(
            path,
            if path == run || path == exe {
                0o755
            } else {
                0o644
            },
        )
    } else {
        Err(std::io::Error::other(format!(
            "{}: unexpected link or special file in AppDir",
            path.display()
        )))
    }
}

#[cfg(not(unix))]
fn stage_modes(_: &Path, _: &Path, _: &Path) -> std::io::Result<()> {
    Ok(())
}

#[cfg(unix)]
pub(crate) fn set_mode(p: &Path, mode: u32) -> std::io::Result<()> {
    use std::os::unix::fs::PermissionsExt;
    std::fs::set_permissions(p, std::fs::Permissions::from_mode(mode))
}

#[cfg(not(unix))]
pub(crate) fn set_mode(_: &Path, _: u32) -> std::io::Result<()> {
    Ok(())
}

/// The message for a machine without `appimagetool`.
#[must_use]
pub fn missing_tool() -> String {
    "no AppImage built: appimagetool is unavailable (set toolchain.appimagetool, allow the pinned download with RELIFT_APPIMAGETOOL_DOWNLOAD=1 on Linux x64 or ARM64, or set package.appimage=never)".into()
}

/// Packages the built program of `req` as `<project>.AppImage` beside it.
/// Returns `None` when packaging is off, not for this host, or the tool is
/// missing under the `auto` policy.
///
/// # Errors
///
/// The policy is `always` and the tool is missing, a library cannot be
/// found, or `appimagetool` fails.
pub fn package(
    settings: &Settings,
    req: &Request,
    ui: &mut Ui,
) -> Result<Option<Packaged>, BoxError> {
    let policy = Policy::parse(&settings.package.appimage)?;
    if policy == Policy::Never || !cfg!(target_os = "linux") {
        return Ok(None);
    }
    let cache = crate::import::cache_root(settings)?;
    let local_tool = crate::appimage_tool::find(&settings.toolchain.appimagetool, &cache);
    if local_tool.is_none() && !crate::appimage_tool::download_allowed() {
        if policy == Policy::Always {
            return Err(missing_tool().into());
        }
        ui.summary(&Line::new().paint(Paint::Yellow, missing_tool()));
        return Ok(None);
    }
    let image = std::fs::read(req.exe)?;
    let doc =
        relift_info::section::read(&image).map_err(|e| format!("{}: {e}", req.exe.display()))?;
    let info = Info::from_bytes(doc)?;
    let tool = match local_tool {
        Some(tool) => tool,
        None => match crate::appimage_tool::fetch(&cache) {
            Ok(tool) => tool,
            Err(e) if policy == Policy::Auto => {
                ui.summary(&Line::new().paint(Paint::Yellow, format!("no AppImage built: {e}")));
                return Ok(None);
            }
            Err(e) => return Err(e),
        },
    };
    let runtime = crate::appimage_runtime::ensure(&cache, arch())?;
    let out = req.exe.parent().ok_or("the program has no folder")?;
    let scratch = out
        .join("appimage")
        .join(format!("build-{}", crate::appimage_runtime::unique()));
    let processors = relift_build::job_count(settings.jobs).clamp(1, 8);
    let result = assemble(&tool, &runtime, req, &info, out, &scratch, processors);
    let _ = std::fs::remove_dir_all(&scratch);
    Ok(Some(result?))
}

/// Lays out and packs one AppImage inside `scratch`, a folder no other build
/// uses (the AppDir, the tool's `TMPDIR` and the unfinished image), then
/// renames the finished image over `<project>.AppImage` in one step.
/// `mksquashfs` gets as many threads as the build has jobs: left alone it
/// starts one set per CPU, and builds running at once exhaust the system's
/// threads (`FATAL ERROR: Failed to create thread`).
fn assemble(
    tool: &Path,
    runtime: &Path,
    req: &Request,
    info: &Info,
    out: &Path,
    scratch: &Path,
    processors: u32,
) -> Result<Packaged, BoxError> {
    let dir = scratch.join("AppDir");
    let tmp = scratch.join("tmp");
    std::fs::create_dir_all(&tmp)?;
    let mut packaged = layout(req, info, &dir)?;
    let slug = slug(req.name);
    let image = scratch.join(format!("{slug}.AppImage"));
    let output = relift_proc::command(tool)
        .args(["--no-appstream", "--comp", "zstd", "--runtime-file"])
        .arg(runtime)
        .args(["--mksquashfs-opt", "-processors", "--mksquashfs-opt"])
        .arg(processors.to_string())
        .arg(&dir)
        .arg(&image)
        .env("ARCH", arch())
        .env("APPIMAGE_EXTRACT_AND_RUN", "1")
        .env("TMPDIR", &tmp)
        .output()
        .map_err(|e| format!("{}: {e}", tool.display()))?;
    if !output.status.success() || !image.is_file() {
        let log = String::from_utf8_lossy(&output.stderr);
        let tail: Vec<&str> = log.lines().rev().take(12).collect();
        return Err(format!(
            "{} failed ({}):\n{}",
            tool.display(),
            output.status,
            tail.into_iter().rev().collect::<Vec<_>>().join("\n")
        )
        .into());
    }
    let target = out.join(format!("{slug}.AppImage"));
    std::fs::rename(&image, &target).map_err(|e| format!("{}: {e}", target.display()))?;
    packaged.path = target;
    Ok(packaged)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_policy_is_one_of_three_words() {
        assert_eq!(Policy::parse("auto"), Ok(Policy::Auto));
        assert_eq!(Policy::parse("always"), Ok(Policy::Always));
        assert_eq!(Policy::parse("never"), Ok(Policy::Never));
        assert!(Policy::parse("yes").is_err());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn packaging_runs_the_tool_without_fuse_and_with_the_pinned_stub() {
        let dir = std::env::temp_dir().join(crate::appimage_runtime::unique());
        std::fs::create_dir(&dir).unwrap();
        let tool = dir.join("appimagetool.AppImage");
        let stub = dir.join("stub");
        relift_cache::write_if_changed(&stub, b"fixture runtime").unwrap();
        relift_cache::write_if_changed(
            &tool,
            b"#!/bin/sh\nset -eu\ntest \"$APPIMAGE_EXTRACT_AND_RUN\" = 1\ntest \"$4\" = --runtime-file\nread -r stub < \"$5\" || :\ntest \"$stub\" = 'fixture runtime'\nprintf image > \"${11}\"\n",
        )
        .unwrap();
        set_mode(&tool, 0o755).unwrap();
        let exe = std::env::current_exe().unwrap();
        let req = Request {
            screenfx_llvm: false,
            name: "sample",
            exe: &exe,
            import: None,
            shaders: &[],
            fonts: None,
        };
        let result = assemble(
            &tool,
            &stub,
            &req,
            &Info::new("0"),
            &dir,
            &dir.join("work"),
            1,
        )
        .and_then(|built| Ok(std::fs::read(built.path)?));
        std::fs::remove_dir_all(dir).unwrap();
        assert_eq!(result.unwrap(), b"image");
    }

    #[test]
    fn the_title_is_the_default_language_then_the_first_present() {
        let mut i = Info::new("0");
        assert_eq!(display_name(&i, "proj"), "proj");
        i.identity.names.insert("default".into(), "D".into());
        assert_eq!(display_name(&i, "proj"), "D");
        i.identity.names.insert("French".into(), "F".into());
        i.identity.default_language = i.identity.first_language();
        assert_eq!(display_name(&i, "proj"), "F");
        i.identity
            .names
            .insert("AmericanEnglish".into(), "A\n".into());
        i.identity.default_language = i.identity.first_language();
        assert_eq!(display_name(&i, "proj"), "A");
    }

    #[test]
    fn system_libraries_are_not_bundled() {
        for s in [
            "libc.so.6",
            "libm.so.6",
            "ld-linux-x86-64.so.2",
            "libvulkan.so.1",
        ] {
            assert!(is_system(s), "{s}");
        }
        for s in ["libSDL3.so.0", "libopus.so.0"] {
            assert!(!is_system(s), "{s}");
        }
    }

    #[test]
    fn app_run_sets_the_per_user_folder_by_platform() {
        let sw = app_run("g", "switch", true, false, false);
        assert!(sw.contains("RELIFT_SAVE:=$DATA/save"));
        assert!(sw.contains("RELIFT_ROMFS:=$HERE/usr/share/relift/romfs.img"));
        assert!(!sw.contains("RELIFT_DLC"));
        assert!(sw.contains("RELIFT_NVN_SHADERS:=$DATA/shaders"));
        assert!(!sw.contains("RELIFT_NVN_TABLES"));
        let tables = app_run("g", "switch", true, false, true);
        assert!(tables.contains("RELIFT_NVN_TABLES:=$HERE/usr/share/relift/shaders"));
        let gb = app_run("g", "gbc", false, false, false);
        assert!(gb.contains("--save \"$DATA/\"'g'\".sav\""));
        assert!(gb.ends_with("\"$@\"\n"));
        assert!(gb.contains("--relift-info) exec"));
        let odd = app_run("it's", "gba", false, false, false);
        assert!(odd.contains("'it'\\''s'"));
    }

    #[test]
    fn the_desktop_file_names_the_icon_and_the_command() {
        let d = desktop_file("g", "Game", "gb", true);
        assert!(d.contains("Exec=g\n") && d.contains("Icon=g\n") && d.contains("Name=Game\n"));
        assert!(d.contains("Categories=Game;\n"));
        let ds = desktop_file("ds", "Sample", "nds", true);
        assert!(ds.contains("Comment=Nintendo DS game, built with relift\n"));
        let a = desktop_file("p", "Prog", "linux", false);
        assert!(a.contains("Categories=Utility;\n") && !a.contains("Game"));
    }

    #[test]
    fn the_licenses_file_names_known_and_unknown_libraries() {
        let b = [
            Bundled {
                soname: "libSDL3.so.0".into(),
                path: "/x/libSDL3.so.0".into(),
            },
            Bundled {
                soname: "libfoo.so.1".into(),
                path: "/x/libfoo.so.1".into(),
            },
        ];
        let t = licenses_file("G", &b, false);
        assert!(t.contains("SDL3 (libSDL3.so.0): Zlib"));
        assert!(!t.contains("Zstandard"));
        assert!(licenses_file("G", &b, true).contains("Zstandard decoder (zstd v1.5.7)"));
        assert!(t.contains("libfoo.so.1") && t.contains("not known"));
    }

    /// Two test processes of one target folder (a `cargo test` over the lib and over a second part of the
    /// same job) must not share the layout test's folder: six at once all pass.
    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    #[test]
    fn the_layout_test_runs_in_a_folder_of_its_own_per_process() {
        let exe = std::env::current_exe().unwrap();
        let mut children: Vec<_> = (0..6)
            .map(|_| {
                relift_proc::command(&exe)
                    .args(["--exact", "appimage::tests::the_layout_holds_the_program_the_launcher_files_and_the_description"])
                    .stdout(std::process::Stdio::null())
                    .stderr(std::process::Stdio::null())
                    .spawn()
                    .unwrap()
            })
            .collect();
        for child in &mut children {
            assert!(child.wait().unwrap().success());
        }
    }

    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    #[test]
    fn a_private_build_stages_a_readable_appdir() {
        let status = relift_proc::command("sh")
            .args(["-c", "umask 077; exec \"$@\"", "sh"])
            .arg(std::env::current_exe().unwrap())
            .args(["--exact", "appimage::tests::the_layout_holds_the_program_the_launcher_files_and_the_description"])
            .env("RELIFT_PRIVATE_LAYOUT", "1")
            .status()
            .unwrap();
        assert!(status.success());
    }

    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    #[test]
    fn appdir_forwards_the_builds_device_notices() {
        let root = std::env::temp_dir().join(format!(
            "relift-appimage-device-notices-{}",
            crate::appimage_runtime::unique()
        ));
        crate::paths::private_dir(&root).unwrap();
        let exe = root.join("test-game");
        let mut stub = [0; 64];
        stub[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
        relift_cache::write_if_changed(&exe, &stub).unwrap();
        let licenses = root.join("licenses");
        crate::runtime_notices::stage_dir(&licenses).unwrap();
        let file = licenses.join("runtime-NOTICES");
        let baseline = std::fs::read_to_string(&file).unwrap();
        let full = baseline.replace(
            "---- End of relift runtime notices ----\n",
            &format!(
                "{}License: MIT\n\nTarget: x86_64-unknown-linux-gnu\n\n---- End of relift runtime notices ----\n",
                crate::runtime_notices::DEVICE_SECTION
            ),
        );
        relift_cache::write_if_changed(&file, full.as_bytes()).unwrap();
        let req = Request {
            screenfx_llvm: false,
            name: "my game",
            exe: &exe,
            import: None,
            shaders: &[],
            fonts: None,
        };
        let out = root.join("AppDir");
        layout(&req, &Info::new("0"), &out).unwrap();
        let actual = std::fs::read(out.join("usr/share/licenses/my-game/runtime-NOTICES")).unwrap();
        std::fs::remove_dir_all(&root).unwrap();
        assert!(
            actual == full.as_bytes(),
            "AppDir dropped the device notices"
        );
    }

    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    #[test]
    fn the_layout_holds_the_program_the_launcher_files_and_the_description() {
        let root = std::env::temp_dir().join(format!(
            "relift-appimage-layout-{}",
            crate::appimage_runtime::unique()
        ));
        crate::paths::private_dir(&root).unwrap();
        let data = root.join("import");
        std::fs::create_dir_all(data.join("romfs")).unwrap();
        relift_cache::write_if_changed(&data.join("romfs/a.bin"), b"x").unwrap();
        let mut info = Info::new("0");
        info.identity.platform = "switch".into();
        info.identity
            .names
            .insert("default".into(), "My Game".into());
        let table = root.join("table.rlspv");
        relift_cache::write_if_changed(&table, b"RLSPV002\0\0\0\x01x").unwrap();
        let stamp = root.join(crate::switch::shaders::STAMP_FILE);
        relift_cache::write_if_changed(
            &stamp,
            format!("{}\n", crate::switch::shaders::STAMP).as_bytes(),
        )
        .unwrap();
        let shaders = [table, stamp];
        let fonts = root.join("fonts");
        std::fs::create_dir_all(&fonts).unwrap();
        relift_cache::write_if_changed(&fonts.join("4.ttf"), b"font").unwrap();
        let packaged = crate::switch::fonts::packaged(&root);
        let exe = root.join("test-game");
        let mut stub = [0; 64];
        stub[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
        relift_cache::write_if_changed(&exe, &stub).unwrap();
        let packs = root.join("data-mods");
        std::fs::create_dir_all(packs.join("music/romfs")).unwrap();
        relift_cache::write_if_changed(&packs.join("music/romfs/a"), b"song").unwrap();
        crate::mods::data::install(&packs, &root).unwrap();
        std::fs::create_dir(root.join("mods/personal")).unwrap();
        let req = Request {
            screenfx_llvm: true,
            name: "my game",
            exe: &exe,
            import: Some(&data),
            shaders: &shaders,
            fonts: packaged.as_deref(),
        };
        let out = root.join("AppDir");
        let p = layout(&req, &info, &out).unwrap();
        assert_eq!(
            std::fs::metadata(out.join("usr/bin/my-game"))
                .unwrap()
                .len(),
            64
        );
        if std::env::var_os("RELIFT_PRIVATE_LAYOUT").is_some() {
            use std::os::unix::fs::PermissionsExt;
            let mode = |p: &Path| std::fs::metadata(p).unwrap().permissions().mode() & 0o7777;
            let after = root.join("after");
            std::fs::create_dir(&after).unwrap();
            for private in [&root, &after, &fonts, &root.join("mods/personal")] {
                assert_eq!(mode(private), 0o700, "{}", private.display());
            }
            assert_eq!(mode(&exe), 0o600);
            assert_eq!(mode(&fonts.join("4.ttf")), 0o600);
            let mut dirs = vec![out.clone()];
            while let Some(dir) = dirs.pop() {
                assert_eq!(mode(&dir), 0o755, "{}", dir.display());
                for entry in std::fs::read_dir(dir).unwrap() {
                    let path = entry.unwrap().path();
                    if path.is_dir() {
                        dirs.push(path);
                    } else {
                        let executable =
                            path == out.join("AppRun") || path == out.join("usr/bin/my-game");
                        assert_eq!(
                            mode(&path),
                            if executable { 0o755 } else { 0o644 },
                            "{}",
                            path.display()
                        );
                    }
                }
            }
        }
        assert!(!out.join("usr/bin/mods/personal").exists());
        assert!(p.bundled.is_empty());
        for f in [
            "AppRun",
            "my-game.desktop",
            "my-game.png",
            ".DirIcon",
            "usr/bin/my-game",
            "usr/bin/mods/music/romfs/a",
            "usr/share/relift/romfs.img",
            "usr/share/relift/shaders/table.rlspv",
            "usr/share/relift/shaders/table.stamp",
            "usr/share/relift/fonts/4.ttf",
            "usr/share/licenses/my-game/BUNDLED.txt",
            "usr/share/licenses/my-game/type2-runtime-LICENSE",
            "usr/share/licenses/my-game/appimage-runtime-NOTICES.txt",
            INFO_PATH,
        ] {
            assert!(out.join(f).exists(), "{f}");
        }
        let licenses = out.join("usr/share/licenses/my-game");
        crate::runtime_notices::assert_staged_notices(true, |name| {
            std::fs::read(licenses.join(name)).ok()
        });
        assert!(
            std::fs::read_to_string(out.join("AppRun"))
                .unwrap()
                .contains("RELIFT_NVN_TABLES:=$HERE/usr/share/relift/shaders")
        );
        assert_eq!(std::fs::read(out.join(INFO_PATH)).unwrap(), info.to_bytes());
        let d = std::fs::read_to_string(out.join("my-game.desktop")).unwrap();
        assert!(d.contains("Name=My Game"));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    #[test]
    fn the_test_binary_needs_nothing_to_bundle() {
        let exe = std::env::current_exe().unwrap();
        assert!(resolve(&exe, &[]).unwrap().is_empty());
    }
}
