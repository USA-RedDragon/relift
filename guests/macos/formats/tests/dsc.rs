//! The arm64e shared cache of the Mac (macOS 26.4.1, 25E253), read from a
//! copy named by `RELIFT_MAC_DSC` (the main file's path). The cache is
//! Apple's and is never committed, so the test passes without it; the
//! facts were read on the Mac with `dyld_info` and the cache's `.map` file.

use relift_macos_formats::dsc::Cache;

fn cache() -> Option<Cache> {
    let p = std::env::var_os("RELIFT_MAC_DSC")?;
    Some(Cache::open(std::path::Path::new(&p)).expect("opens"))
}

#[test]
fn the_cache_lists_its_files_images_and_dyld() {
    let Some(c) = cache() else { return };
    assert_eq!(c.arch, "arm64e");
    assert_eq!(c.files.len(), 13);
    assert_eq!(c.images.len(), 3643);
    assert_eq!(c.images[0].path, "/usr/lib/libobjc.A.dylib");
    assert_eq!(c.base, 0x1_8000_0000);
    assert_eq!(c.dyld, (0x1_8011_4000, 0x1_8011_89c0));
    let ls = c.find("/usr/lib/libSystem.B.dylib").expect("libSystem");
    let m = c.image(ls.addr).expect("parses");
    assert_eq!(m.object.machine, relift_objfile::Machine::Aarch64);
    assert_eq!(m.arch_name(), "arm64e");
    assert_eq!(
        m.install_name.as_deref(),
        Some("/usr/lib/libSystem.B.dylib")
    );
    assert!(
        m.dylibs
            .iter()
            .any(|d| d.name == "/usr/lib/system/libsystem_c.dylib")
    );
    let dyld = c.image(c.dyld.0).expect("dyld parses");
    assert!(dyld.object.is_code(c.dyld.1));
    assert!(!dyld.function_starts.is_empty());
}

#[test]
fn the_closure_of_libsystem_is_what_a_command_line_tool_loads() {
    let Some(c) = cache() else { return };
    let all = c.closure(&["/usr/lib/libSystem.B.dylib"]).expect("closure");
    let names: Vec<&str> = all.iter().map(|i| i.path.as_str()).collect();
    assert_eq!(names[0], "/usr/lib/libSystem.B.dylib");
    for want in [
        "/usr/lib/system/libsystem_c.dylib",
        "/usr/lib/system/libsystem_kernel.dylib",
        "/usr/lib/system/libsystem_malloc.dylib",
        "/usr/lib/system/libdyld.dylib",
        "/usr/lib/libobjc.A.dylib",
    ] {
        assert!(names.contains(&want), "{want} in {names:?}");
    }
}

#[test]
fn slide_info_decodes_plain_and_signed_pointers() {
    let Some(c) = cache() else { return };
    let ls = c
        .find("/usr/lib/system/libsystem_c.dylib")
        .expect("libsystem_c");
    let m = c.image(ls.addr).expect("parses");
    let data: Vec<_> = m
        .segment_commands
        .iter()
        .filter(|s| s.name.starts_with("__DATA") || s.name.starts_with("__AUTH"))
        .collect();
    assert!(!data.is_empty());
    let (lo, hi) = (
        data.iter().map(|s| s.vmaddr).min().unwrap_or(0),
        data.iter().map(|s| s.vmaddr + s.vmsize).max().unwrap_or(0),
    );
    let r = c.rebases(lo, hi).expect("rebases");
    assert!(r.iter().any(|r| r.auth.is_some()));
    assert!(r.iter().any(|r| r.auth.is_none()));
    assert!(
        r.iter()
            .all(|r| c.mapping_at(r.target & ((1 << 56) - 1)).is_some()
                || r.target & ((1 << 56) - 1) == 0)
    );
}
