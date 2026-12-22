//! The console's shared system fonts from the player's own system data.
//!
//! `relift import --system-data <dir>` takes a folder of decrypted font
//! system data titles as switch-tools exports them from the player's
//! console: one folder per title id (`0100000000000810` to
//! `0100000000000814`) holding the title's romfs as `romfs.img`, a romfs map
//! or an extracted `romfs/` tree. Each `.bfttf` is decoded into
//! `fonts/<type>.ttf` in the import, `<type>` the `SharedFontType`, which the
//! runtime's pl:u serves (`RELIFT_FONTS`). relift ships no console fonts.
//!
//! For the types the player has not imported, `relift build` makes the open
//! fallback (relift-switch-fonts) into `fonts/` beside the build: Noto Sans
//! CJK, fetched once into `<cache>/sdk/fonts/<tag>/` and accepted only with
//! its pinned SHA-256, cut to each type's standard character set. pl:u serves
//! it where the player's own font is missing. The program finds the folder by
//! its own location (`fonts` beside it, `../share/relift/fonts` in an
//! AppImage, `../Resources/fonts` in a macOS bundle, an Android APK's assets);
//! `RELIFT_FONTS_FALLBACK` only overrides it.

use std::path::{Path, PathBuf};

use relift_switch_fonts::{Charset, Source};
use relift_switch_formats::bfttf::{self, FontType};
use relift_switch_formats::romfs::Romfs;
use relift_switch_formats::romfs_image;

use crate::import::BoxError;

/// The folder in the import.
pub const DIR: &str = "fonts";

/// The decoded fonts of `import`, if any.
#[must_use]
pub fn dir(import: &Path) -> Option<PathBuf> {
    let d = import.join(DIR);
    d.is_dir().then_some(d)
}

/// The bytes of `name` in the romfs of title folder `title`, if it has one.
fn read_font(title: &Path, name: &str) -> Result<Option<Vec<u8>>, BoxError> {
    let tree = title.join("romfs").join(name);
    if tree.is_file() {
        return Ok(Some(std::fs::read(tree)?));
    }
    let Some(found) = romfs_image::find(title) else {
        return Ok(None);
    };
    let romfs = Romfs::open(romfs_image::open(found.path())?)?;
    let Some(f) = romfs.files().iter().find(|f| f.path == name) else {
        return Ok(None);
    };
    let mut out = Vec::with_capacity(usize::try_from(f.size).unwrap_or(0));
    romfs.copy_file(f, &mut out)?;
    Ok(Some(out))
}

/// Decodes every shared font `system_data` holds into `out`, replacing what
/// was there; returns the types found and the types missing.
///
/// # Errors
///
/// A romfs or font is malformed, or a file cannot be read or written.
pub fn import(system_data: &Path, out: &Path) -> Result<(Vec<FontType>, Vec<FontType>), BoxError> {
    if !system_data.is_dir() {
        return Err(format!("--system-data: {} is not a folder", system_data.display()).into());
    }
    if out.exists() {
        std::fs::remove_dir_all(out)?;
    }
    let (mut found, mut missing) = (Vec::new(), Vec::new());
    for t in FontType::ALL {
        let (title, name) = t.source();
        let folder = system_data.join(format!("{title:016x}"));
        match read_font(&folder, name)? {
            Some(file) => {
                let font = bfttf::decode(&file)
                    .map_err(|e| format!("{}: {e}", folder.join(name).display()))?;
                std::fs::create_dir_all(out)?;
                relift_cache::write_if_changed(&out.join(format!("{}.ttf", t.index())), &font)?;
                found.push(t);
            }
            None => missing.push(t),
        }
    }
    Ok((found, missing))
}

/// The source and character set of `t`'s fallback, if relift makes one.
#[must_use]
pub fn fallback_of(t: FontType) -> Option<(Source, Charset)> {
    match t {
        FontType::Standard => Some((relift_switch_fonts::NOTO_JP, Charset::Japanese)),
        FontType::ChineseSimplified => Some((relift_switch_fonts::NOTO_SC, Charset::Gb2312)),
        FontType::ChineseSimplifiedExt => Some((relift_switch_fonts::NOTO_SC, Charset::Empty)),
        FontType::ChineseTraditional => Some((relift_switch_fonts::NOTO_TC, Charset::Big5)),
        FontType::Korean => Some((relift_switch_fonts::NOTO_KR, Charset::KsX1001)),
        FontType::NintendoExt => None,
    }
}

/// The player's own relift cache (`$XDG_CACHE_HOME/relift`, else
/// `~/.cache/relift`, `%LOCALAPPDATA%/relift/cache` on Windows), where a
/// build with another cache folder (a test's) also finds a font source
/// already fetched.
fn shared_cache() -> Option<PathBuf> {
    if let Some(x) = std::env::var_os("XDG_CACHE_HOME").filter(|v| !v.is_empty()) {
        return Some(PathBuf::from(x).join("relift"));
    }
    if let Some(l) = std::env::var_os("LOCALAPPDATA").filter(|v| !v.is_empty()) {
        return Some(PathBuf::from(l).join("relift").join("cache"));
    }
    std::env::var_os("HOME")
        .filter(|v| !v.is_empty())
        .map(|h| PathBuf::from(h).join(".cache").join("relift"))
}

/// Where `source` is kept in the cache.
#[must_use]
pub fn source_path(cache_root: &Path, source: &Source) -> PathBuf {
    cache_root
        .join("sdk")
        .join("fonts")
        .join(relift_switch_fonts::NOTO_TAG)
        .join(source.name)
}

/// The bytes of `source`: the cached file when it matches its pinned hash,
/// else fetched, checked and moved into place in one rename.
fn fetch(cache_root: &Path, source: &Source) -> Result<Vec<u8>, BoxError> {
    let dest = source_path(cache_root, source);
    if !crate::appimage_runtime::matches(&dest, source.sha256)
        && let Some(shared) = shared_cache().filter(|s| s != cache_root)
    {
        let theirs = source_path(&shared, source);
        if crate::appimage_runtime::matches(&theirs, source.sha256) {
            return Ok(std::fs::read(theirs)?);
        }
    }
    if !crate::appimage_runtime::matches(&dest, source.sha256) {
        let dir = dest.parent().ok_or("the font cache has no folder")?;
        std::fs::create_dir_all(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        let part = dir.join(format!(".part-{}", crate::appimage_runtime::unique()));
        let got = crate::appimage_runtime::download(source.url, &part).and_then(|()| {
            if crate::appimage_runtime::matches(&part, source.sha256) {
                std::fs::rename(&part, &dest).map_err(|e| e.to_string())
            } else {
                Err(format!(
                    "it does not have the pinned SHA-256 {}",
                    source.sha256
                ))
            }
        });
        let _ = std::fs::remove_file(&part);
        got.map_err(|e| {
            format!(
                "{} is not in the cache and could not be fetched from {}: {e}\n\
                 Download it on a machine with network access and put it at {} (SHA-256 {})",
                source.name,
                source.url,
                dest.display(),
                source.sha256
            )
        })?;
    }
    Ok(std::fs::read(&dest)?)
}

const FALLBACK_FORMAT: u32 = 2;
const STAMP_PREFIX: &str = "relift-switch-fonts ";

fn stamp() -> String {
    let mut s = format!("{STAMP_PREFIX}v{FALLBACK_FORMAT}\n");
    for src in relift_switch_fonts::SOURCES {
        s.push_str(src.sha256);
        s.push('\n');
    }
    s
}

fn stamp_matches(record: &str, wanted: &str) -> bool {
    if record == wanted {
        return true;
    }
    if FALLBACK_FORMAT != 1 {
        return false;
    }
    let Some((legacy, hashes)) = record
        .strip_prefix(STAMP_PREFIX)
        .and_then(|s| s.split_once('\n'))
    else {
        return false;
    };
    let mut numbers = legacy.split('.');
    (0..3).all(|_| {
        numbers
            .next()
            .is_some_and(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
    }) && numbers.next().is_none()
        && wanted
            .split_once('\n')
            .is_some_and(|(_, current)| hashes == current)
}

fn fresh_stamp(path: &Path, wanted: &str) -> bool {
    std::fs::read_to_string(path).is_ok_and(|record| stamp_matches(&record, wanted))
}

fn cache_write_error(path: &Path, error: std::io::Error) -> std::io::Error {
    std::io::Error::new(
        error.kind(),
        format!("cannot update font cache at {}: {error}", path.display()),
    )
}

fn remove_stale(path: &Path) -> std::io::Result<()> {
    match std::fs::remove_file(path) {
        Ok(()) => Ok(()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(cache_write_error(path, e)),
    }
}

fn make_font(
    cache_root: &Path,
    t: FontType,
    source: &Source,
    charset: Charset,
    table: &str,
) -> Result<Vec<u8>, BoxError> {
    relift_switch_fonts::instance(
        &fetch(cache_root, source)?,
        &charset.code_points(table),
        relift_switch_fonts::WEIGHT,
    )
    .map_err(|e| format!("the {} fallback font from {}: {e}", t.name(), source.name).into())
}

/// Makes the fallback of each type in `types` into `out`, unless the one
/// there has the same format and source hashes; returns the types made or kept.
///
/// # Errors
///
/// A source cannot be fetched or read, or a font cannot be made or written.
pub fn fallback(
    cache_root: &Path,
    out: &Path,
    types: &[FontType],
) -> Result<Vec<FontType>, BoxError> {
    let stamp_file = out.join("fallback.stamp");
    let wanted: Vec<(FontType, Source, Charset)> = types
        .iter()
        .filter_map(|&t| fallback_of(t).map(|(s, c)| (t, s, c)))
        .collect();
    let path = |t: FontType| out.join(format!("{}.ttf", t.index()));
    let expected = stamp();
    let fresh = fresh_stamp(&stamp_file, &expected);
    if wanted.is_empty() {
        return Ok(Vec::new());
    }
    if fresh && wanted.iter().all(|(t, _, _)| path(*t).is_file()) {
        crate::runtime_notices::stage_font_dir(out)?;
        return Ok(wanted.iter().map(|w| w.0).collect());
    }
    std::fs::create_dir_all(out).map_err(|e| cache_write_error(out, e))?;
    if !fresh {
        remove_stale(&stamp_file)?;
    }
    let table = String::from_utf8(fetch(cache_root, &relift_switch_fonts::JIS_X_0213)?)?;
    let mut made = Vec::new();
    for (t, source, charset) in wanted {
        let font = make_font(cache_root, t, &source, charset, &table)?;
        let dest = path(t);
        relift_cache::write_if_changed(&dest, &font).map_err(|e| cache_write_error(&dest, e))?;
        made.push(t);
    }
    crate::runtime_notices::stage_font_dir(out)?;
    relift_cache::write_if_changed(&stamp_file, expected.as_bytes())
        .map_err(|e| cache_write_error(&stamp_file, e))?;
    Ok(made)
}

/// The font the runtime's own screens draw with (the settings screen, the
/// pause sheet, the compile screen, the text entry panel), in every guest's
/// build: the standard type's open fallback (Noto Sans CJK JP cut to JIS X
/// 0213, which holds Latin with its accents, kana and kanji), made once into
/// `<cache>/sdk/fonts/<tag>/ui/` and copied to `<dir>/fonts/0.ttf`, where the
/// program finds it beside itself and a package takes it. Games show their
/// names from their own data, which can be Japanese or accented, so every
/// build carries it; without it the screens fall back to a stroke font that
/// draws only ASCII.
///
/// # Errors
///
/// The source cannot be fetched or the font cannot be made or copied.
pub fn menu_font(cache_root: &Path, dir: &Path) -> Result<PathBuf, BoxError> {
    let ui = |root: &Path| {
        root.join("sdk")
            .join("fonts")
            .join(relift_switch_fonts::NOTO_TAG)
            .join("ui")
    };
    let standard = FontType::Standard;
    let name = format!("{}.ttf", standard.index());
    let wanted = stamp();
    let local = ui(cache_root);
    let shared = shared_cache().filter(|s| s != cache_root).map(|s| ui(&s));
    let caches = std::iter::once(&local).chain(shared.as_ref());
    let ready = caches
        .clone()
        .find(|d| fresh_stamp(&d.join("fallback.stamp"), &wanted) && d.join(&name).is_file());
    let font = if let Some(d) = ready {
        std::fs::read(d.join(&name))?
    } else {
        let mut made = None;
        for d in caches {
            match fallback(cache_root, d, &[standard]) {
                Ok(_) => {
                    made = Some(d);
                    break;
                }
                Err(e)
                    if e.downcast_ref::<std::io::Error>().is_some_and(|e| {
                        matches!(
                            e.kind(),
                            std::io::ErrorKind::PermissionDenied
                                | std::io::ErrorKind::ReadOnlyFilesystem
                        )
                    }) => {}
                Err(e) => return Err(e),
            }
        }
        if let Some(d) = made {
            std::fs::read(d.join(&name))?
        } else {
            let table = String::from_utf8(fetch(cache_root, &relift_switch_fonts::JIS_X_0213)?)?;
            let (source, charset) =
                fallback_of(standard).ok_or("the standard fallback has no source")?;
            make_font(cache_root, standard, &source, charset, &table)?
        }
    };
    let out = dir.join(DIR);
    crate::runtime_notices::stage_font_dir(&out)?;
    let font_path = out.join(name);
    relift_cache::write_if_changed(&font_path, &font)
        .map_err(|e| format!("{}: {e}", font_path.display()))?;
    Ok(out)
}

/// The fallback fonts of the build in `out` that a package carries: its
/// `fonts` folder, when the build made any `.ttf` there.
#[must_use]
pub fn packaged(out: &Path) -> Option<PathBuf> {
    let d = out.join(DIR);
    let has = std::fs::read_dir(&d)
        .ok()?
        .flatten()
        .any(|e| e.path().extension().is_some_and(|x| x == "ttf"));
    has.then_some(d)
}

/// The `.ttf` files of `from`, by file name, sorted.
///
/// # Errors
///
/// A folder or a file cannot be read.
pub fn files(from: &Path) -> std::io::Result<Vec<(String, Vec<u8>)>> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(from)? {
        let p = e?.path();
        if p.extension().is_some_and(|x| x == "ttf")
            && let Some(name) = p.file_name()
        {
            out.push((name.to_string_lossy().into_owned(), std::fs::read(&p)?));
        }
    }
    out.sort();
    Ok(out)
}

/// Copies the `.ttf` files of `from` into `to`, which is made. The program
/// finds them there by its own location (`rl_asset_load` in the runtime),
/// without a variable.
///
/// # Errors
///
/// A folder cannot be made or a file cannot be copied.
pub fn install(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(to)?;
    for (name, bytes) in files(from)? {
        relift_cache::write_if_changed(&to.join(name), &bytes)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("relift-fonts-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).expect("mkdir");
        d
    }

    #[test]
    fn decodes_each_font_from_its_title_folder() {
        let tmp = scratch("decode");
        let sd = tmp.join("sd");
        let std_title = sd.join("0100000000000811");
        std::fs::create_dir_all(&std_title).unwrap();
        let font = b"\x00\x01\x00\x00 a standard font".to_vec();
        let image = relift_switch_formats::romfs::build(&[(
            "nintendo_udsg-r_std_003.bfttf",
            &bfttf::encode(&font, 0x1234_5678),
        )]);
        relift_cache::write_if_changed(&std_title.join(romfs_image::IMAGE_NAME), &image).unwrap();
        let ext = sd.join("0100000000000810").join("romfs");
        std::fs::create_dir_all(&ext).unwrap();
        relift_cache::write_if_changed(
            &ext.join("nintendo_ext_003.bfttf"),
            &bfttf::encode(b"ext", 7),
        )
        .unwrap();

        let out = tmp.join("import").join(DIR);
        let (found, missing) = import(&sd, &out).unwrap();
        assert_eq!(found, vec![FontType::Standard, FontType::NintendoExt]);
        assert_eq!(missing.len(), 4);
        assert_eq!(std::fs::read(out.join("0.ttf")).unwrap(), font);
        assert_eq!(std::fs::read(out.join("5.ttf")).unwrap(), b"ext");
        assert_eq!(dir(&tmp.join("import")), Some(out));
        std::fs::remove_dir_all(&tmp).expect("cleanup");
    }

    #[test]
    fn every_type_but_the_extension_has_a_fallback() {
        for t in FontType::ALL {
            assert_eq!(
                fallback_of(t).is_some(),
                t != FontType::NintendoExt,
                "{}",
                t.name()
            );
        }
        let p = source_path(Path::new("/c"), &relift_switch_fonts::NOTO_KR);
        assert_eq!(
            p,
            Path::new("/c/sdk/fonts")
                .join(relift_switch_fonts::NOTO_TAG)
                .join("NotoSansKR-VF.ttf")
        );
    }

    #[test]
    fn a_fallback_made_from_the_same_sources_is_kept_without_fetching() {
        let tmp = scratch("kept");
        let out = tmp.join("fonts");
        assert!(
            fallback(&tmp, &out, &[FontType::NintendoExt])
                .unwrap()
                .is_empty()
        );
        std::fs::create_dir_all(&out).unwrap();
        relift_cache::write_if_changed(&out.join("4.ttf"), b"made before").unwrap();
        relift_cache::write_if_changed(&out.join("fallback.stamp"), stamp().as_bytes()).unwrap();
        assert_eq!(
            fallback(&tmp, &out, &[FontType::Korean, FontType::NintendoExt]).unwrap(),
            vec![FontType::Korean]
        );
        assert_eq!(std::fs::read(out.join("4.ttf")).unwrap(), b"made before");
        assert!(!tmp.join("sdk").exists());
        assert_canonical_ofl(&out);
        std::fs::remove_dir_all(&tmp).expect("cleanup");
    }

    fn assert_canonical_ofl(out: &Path) {
        let actual = std::fs::read(out.join("NotoCJK-LICENSE")).expect("missing font OFL sidecar");
        assert!(actual == include_bytes!("../../../runtime/assets/settings/NotoCJK-LICENSE"));
    }

    #[test]
    fn standalone_menu_font_repairs_receipts_on_reuse() {
        let tmp = scratch("standalone-menu");
        let standard = include_bytes!("../../../runtime/assets/settings/0.ttf");
        let cache = tmp
            .join("sdk/fonts")
            .join(relift_switch_fonts::NOTO_TAG)
            .join("ui");
        std::fs::create_dir_all(&cache).unwrap();
        relift_cache::write_if_changed(&cache.join("0.ttf"), standard).unwrap();
        relift_cache::write_if_changed(&cache.join("fallback.stamp"), stamp().as_bytes()).unwrap();
        let build = tmp.join("standalone");
        let out = menu_font(&tmp, &build).unwrap();
        assert_eq!(out, build.join(DIR));
        assert!(std::fs::read(out.join("0.ttf")).unwrap() == standard);
        assert_canonical_ofl(&out);
        let receipt = out.join("GAME-FONT-NOTICES");
        assert!(
            std::fs::read(&receipt).unwrap()
                == include_bytes!("../../../runtime/assets/settings/GAME-FONT-NOTICES")
        );

        std::fs::remove_file(&receipt).unwrap();
        relift_cache::write_if_changed(&out.join("NotoCJK-LICENSE"), b"stale").unwrap();
        assert_eq!(menu_font(&tmp, &build).unwrap(), out);
        assert!(std::fs::read(out.join("0.ttf")).unwrap() == standard);
        assert_canonical_ofl(&out);
        assert!(
            std::fs::read(receipt).unwrap()
                == include_bytes!("../../../runtime/assets/settings/GAME-FONT-NOTICES")
        );
        let mut files: Vec<_> = std::fs::read_dir(&out)
            .unwrap()
            .map(|f| f.unwrap().file_name().into_string().unwrap())
            .collect();
        files.sort();
        assert_eq!(files, ["0.ttf", "GAME-FONT-NOTICES", "NotoCJK-LICENSE"]);
        assert!(!build.join("licenses").exists());
        std::fs::remove_dir_all(&tmp).expect("cleanup");
    }

    #[test]
    fn stamps_from_before_name_preservation_are_stale() {
        let wanted = stamp();
        let (header, hashes) = wanted.split_once('\n').unwrap();
        for stale in ["relift-switch-fonts v1", "relift-switch-fonts 0.1.0"] {
            assert!(!stamp_matches(&format!("{stale}\n{hashes}"), &wanted));
        }
        assert_eq!(header, "relift-switch-fonts v2");
        assert!(stamp_matches(&wanted, &wanted));
    }

    #[cfg(unix)]
    #[test]
    fn matching_read_only_cache_needs_no_writes() {
        use std::os::unix::fs::PermissionsExt;

        let tmp = scratch("read-only-fresh");
        let out = tmp.join("fonts");
        std::fs::create_dir(&out).unwrap();
        let file = out.join("fallback.stamp");
        let wanted = stamp();
        relift_cache::write_if_changed(&out.join("4.ttf"), b"made before").unwrap();
        relift_cache::write_if_changed(&file, wanted.as_bytes()).unwrap();
        relift_cache::write_if_changed(
            &out.join("GAME-FONT-NOTICES"),
            include_bytes!("../../../runtime/assets/settings/GAME-FONT-NOTICES"),
        )
        .unwrap();
        relift_cache::write_if_changed(
            &out.join("NotoCJK-LICENSE"),
            include_bytes!("../../../runtime/assets/settings/NotoCJK-LICENSE"),
        )
        .unwrap();
        std::fs::set_permissions(&out, std::fs::Permissions::from_mode(0o555)).unwrap();
        let result = fallback(&tmp, &out, &[FontType::Korean]);
        std::fs::set_permissions(&out, std::fs::Permissions::from_mode(0o755)).unwrap();
        assert_eq!(result.unwrap(), vec![FontType::Korean]);
        assert_eq!(std::fs::read(out.join("4.ttf")).unwrap(), b"made before");
        assert_eq!(std::fs::read_to_string(&file).unwrap(), wanted);
        assert!(!tmp.join("sdk").exists());
        std::fs::remove_dir_all(&tmp).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn refuses_to_overwrite_a_stale_read_only_stamp_with_its_path() {
        use std::os::unix::fs::PermissionsExt;

        let tmp = scratch("read-only-stale");
        let out = tmp.join("fonts");
        std::fs::create_dir(&out).unwrap();
        let stamp_file = out.join("fallback.stamp");
        let stale = stamp().replacen(relift_switch_fonts::NOTO_JP.sha256, &"0".repeat(64), 1);
        relift_cache::write_if_changed(&stamp_file, stale.as_bytes()).unwrap();
        std::fs::set_permissions(&out, std::fs::Permissions::from_mode(0o555)).unwrap();
        if std::fs::create_dir(out.join("permission-probe")).is_ok() {
            std::fs::remove_dir_all(&tmp).unwrap();
            return;
        }
        let result = fallback(&tmp, &out, &[FontType::Standard]);
        std::fs::set_permissions(&out, std::fs::Permissions::from_mode(0o755)).unwrap();
        assert_eq!(std::fs::read_to_string(&stamp_file).unwrap(), stale);
        let err = result.unwrap_err();
        assert!(
            err.to_string().contains(stamp_file.to_str().unwrap()),
            "{err}"
        );
        std::fs::remove_dir_all(&tmp).unwrap();
    }

    #[test]
    fn refuses_a_missing_folder() {
        let tmp = scratch("missing");
        assert!(import(&tmp.join("none"), &tmp.join("out")).is_err());
        std::fs::remove_dir_all(&tmp).expect("cleanup");
    }
}
