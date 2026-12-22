//! Project files of a bundled mod. Generated hook C lives outside the
//! project, so #line alone cannot make its quoted includes work.
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use super::{bundled::ModSource, cpus::HookCpu, hash_files, hooks};
use crate::import::BoxError;

fn resolve(root: &Path, dir: &Path, file: &str) -> Result<PathBuf, BoxError> {
    if !Path::new(file).is_relative() || file.contains(['\n', '\r', '"']) {
        return Err(format!("expected a project-relative file: {file:?}").into());
    }
    let path = dir
        .join(file)
        .canonicalize()
        .map_err(|e| format!("{file}: {e}"))?;
    if !path.starts_with(root) || !path.is_file() {
        return Err(format!("{file}: not a file inside the project").into());
    }
    Ok(path)
}

fn quoted(line: &str) -> Option<&str> {
    line.trim_start()
        .strip_prefix('#')?
        .trim_start()
        .strip_prefix("include")?
        .trim_start()
        .strip_prefix('"')?
        .split_once('"')
        .map(|(name, _)| name)
}

/// Rewrite only the direct includes: clang resolves nested ones relative to
/// the header itself. Track the whole closure in the generated C cache key.
fn headers(
    root: &Path,
    path: &Path,
    c: &str,
    files: &mut BTreeMap<String, Vec<u8>>,
) -> Result<String, BoxError> {
    let mut out = String::new();
    let mut pending = Vec::new();
    for line in c.split_inclusive('\n') {
        if let Some(name) = quoted(line) {
            let header = resolve(root, path.parent().unwrap_or(root), name)?;
            let absolute = header.to_str().ok_or("non-UTF8 header path")?;
            let absolute = absolute
                .strip_prefix(r"\\?\")
                .unwrap_or(absolute)
                .replace(std::path::MAIN_SEPARATOR, "/");
            out.push_str(&line.replacen(&format!("\"{name}\""), &format!("\"{absolute}\""), 1));
            pending.push(header);
        } else {
            out.push_str(line);
        }
    }
    let mut deps = BTreeMap::new();
    while let Some(header) = pending.pop() {
        let key = format!("header/{}", header.strip_prefix(root)?.display())
            .replace(std::path::MAIN_SEPARATOR, "/");
        if deps.contains_key(&key) {
            continue;
        }
        let text = std::fs::read_to_string(&header)?;
        for name in text.lines().filter_map(quoted) {
            pending.push(resolve(root, header.parent().unwrap_or(root), name)?);
        }
        deps.insert(key, text.into_bytes());
    }
    if !deps.is_empty() {
        out.push_str(&format!("\n/* project headers: {} */\n", hash_files(&deps)));
        files.extend(deps);
    }
    Ok(out)
}

pub(super) fn read(
    dir: &Path,
    primary: String,
    extra: Vec<String>,
    cpu: &HookCpu,
    patch: &str,
) -> Result<(ModSource, Vec<ModSource>, String), BoxError> {
    let root = dir.canonicalize()?;
    let mut seen = BTreeSet::new();
    let mut files = BTreeMap::from([("patch".to_owned(), patch.as_bytes().to_vec())]);
    let mut load = |file: String| -> Result<ModSource, BoxError> {
        let path = resolve(&root, &root, &file)?;
        if !seen.insert(path.clone()) {
            return Err(format!("duplicate source {file}").into());
        }
        let text = std::fs::read_to_string(&path).map_err(|e| format!("source {file}: {e}"))?;
        let mut scanned = hooks::scan(&file, &text, cpu)?;
        scanned.c = headers(&root, &path, &scanned.c, &mut files)?;
        files.insert(file.clone(), text.as_bytes().to_vec());
        Ok(ModSource {
            file,
            text,
            scanned,
        })
    };
    let main = load(primary)?;
    let mut helpers = Vec::new();
    for file in extra {
        if !file.ends_with(".c") {
            return Err(format!("sources: {file} is not a .c file").into());
        }
        let unit = load(file)?;
        if !unit.scanned.hooks.is_empty() {
            return Err(format!("{}: declare hooks in source, not sources", unit.file).into());
        }
        helpers.push(unit);
    }
    Ok((main, helpers, hash_files(&files)))
}
