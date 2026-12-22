//! Host-independent Mach-O linking and macOS bundle entry point.

use super::{BoxError, Path, Target};
use crate::ios::IosBuild;

/// LLVM 23 cannot parse the additional arm64e.x1 slice in iOS 27.
/// Shadow only the affected link stubs, never modify the user's SDK.
pub(crate) fn flags(cache: &Path, sdk: &Path, target: Target) -> Result<Vec<String>, BoxError> {
    let mut flags = vec!["-fuse-ld=lld".into()];
    if target.sdk != "iphoneos" {
        return Ok(flags);
    }
    let lib = sdk.join("usr/lib");
    let needle = ", arm64e.x1-ios";
    if !std::fs::read_to_string(lib.join("libSystem.tbd"))?.contains(needle) {
        return Ok(flags);
    }
    let id = relift_switch_formats::sha256(sdk.as_os_str().as_encoded_bytes());
    let dir = cache
        .join("apple")
        .join(format!("tapi-{}", relift_switch_formats::hex(&id)));
    let frameworks = sdk.join("System/Library/Frameworks");
    let mut files = Vec::new();
    for entry in std::fs::read_dir(&lib)? {
        let path = entry?.path();
        if path.extension().is_some_and(|s| s == "tbd") && path.is_file() {
            files.push(path);
        }
    }
    for entry in std::fs::read_dir(&frameworks)? {
        let path = entry?.path();
        if let Some(name) = path.file_stem().and_then(|s| s.to_str()) {
            let stub = path.join(format!("{name}.tbd"));
            if stub.is_file() {
                files.push(stub);
            }
        }
    }
    for src in files {
        let dst = dir.join(src.strip_prefix(sdk)?);
        std::fs::create_dir_all(dst.parent().ok_or("no stub parent")?)?;
        let text = std::fs::read_to_string(&src)?.replace(needle, "");
        relift_cache::write_if_changed(&dst, text.as_bytes())?;
    }
    flags.push(format!("-L{}", dir.join("usr/lib").display()));
    flags.push(format!(
        "-F{}",
        dir.join("System/Library/Frameworks").display()
    ));
    Ok(flags)
}

/// rcodesign needs a Mach-O main executable. Run the same script as the
/// native bundle, with the executable as $0 and the user's arguments intact.
pub(crate) fn launcher(build: &IosBuild, path: &Path, scratch: &Path) -> Result<(), BoxError> {
    let source = scratch.join("launcher.c");
    let script = std::fs::read(path)?;
    let bytes = script
        .iter()
        .map(u8::to_string)
        .collect::<Vec<_>>()
        .join(",");
    let code = format!(
        r#"#include <unistd.h>
#include <stdlib.h>
#include <mach-o/dyld.h>
static char script[] = {{{bytes},0}};
int main(int argc, char **argv) {{
    uint32_t n = 0;
    _NSGetExecutablePath(NULL, &n);
    char *path = malloc(n);
    char **args = calloc((size_t)argc + 4, sizeof(char *));
    if (!path || !args || _NSGetExecutablePath(path, &n)) return 1;
    args[0] = "/bin/sh"; args[1] = "-c"; args[2] = script; args[3] = path;
    for (int i = 1; i < argc; ++i) args[i+3] = argv[i];
    execv(args[0], args);
    return 1;
}}
"#
    );
    relift_cache::write_if_changed(&source, code.as_bytes())?;
    let cc = build.cc()?;
    let output = relift_proc::command(&cc[0])
        .args(&cc[1..])
        .args(&build.xcode.link)
        .arg(&source)
        .arg("-o")
        .arg(path)
        .output()?;
    if !output.status.success() {
        return Err(format!(
            "macOS launcher: {}",
            String::from_utf8_lossy(&output.stderr)
        )
        .into());
    }
    Ok(())
}
