//! Packaging checks against the sources and include paths of one build at a time.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use crate::build::{RUNTIME_PACK, mirror_runtime};
use crate::layers::{Layers, includes};

struct Scratch(PathBuf);

impl Scratch {
    fn new(tag: &str) -> Self {
        let path =
            std::env::temp_dir().join(format!("relift-includes-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&path);
        std::fs::create_dir_all(&path).unwrap();
        Self(path)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn staged_sources(dir: &Path) -> Vec<PathBuf> {
    let mut files = Vec::new();
    let mut dirs = vec![dir.to_path_buf()];
    while let Some(dir) = dirs.pop() {
        for entry in std::fs::read_dir(dir).unwrap() {
            let entry = entry.unwrap();
            let ty = entry.file_type().unwrap();
            let path = entry.path();
            if ty.is_dir() {
                dirs.push(path);
            } else if ty.is_file() && crate::runtime_pack::native_source(&path) {
                files.push(path);
            } else {
                assert!(!ty.is_symlink(), "staged symlink: {}", path.display());
            }
        }
    }
    files
}

/// The headers Mbed TLS includes only when an alternative implementation is
/// configured (MBEDTLS_*_ALT, which the DS runtime's config leaves off).
const NDS_MBEDTLS_EXTERNAL: &[(&str, &str)] = &[
    (
        "third_party/mbedtls/include/mbedtls/platform.h",
        "platform_alt.h",
    ),
    ("third_party/mbedtls/include/mbedtls/sha1.h", "sha1_alt.h"),
    (
        "third_party/mbedtls/include/mbedtls/threading.h",
        "threading_alt.h",
    ),
];

/// External quoted includes are exact `(includer, spelling)` pairs, not
/// catch-all prefixes. libvpx supplies its upstream headers under sdk/libvpx;
/// shader-table translation adds the optional gpus/xlate/include root.
const SWITCH_EXTERNAL: &[(&str, &str)] = &[
    ("guests/switch/nvn/nvn_xlate.c", "rlx.h"),
    ("host/vpx/vp9_rtcd.h", "vp9/common/vp9_common.h"),
    ("host/vpx/vp9_rtcd.h", "vp9/common/vp9_enums.h"),
    ("host/vpx/vp9_rtcd.h", "vp9/common/vp9_filter.h"),
    ("host/vpx/vp9_rtcd.h", "vp9/encoder/vp9_temporal_filter.h"),
    ("host/vpx/vp9_rtcd.h", "vpx/vpx_integer.h"),
    ("host/vpx/vpx_dsp_rtcd.h", "vpx/vpx_integer.h"),
    ("host/vpx/vpx_dsp_rtcd.h", "vpx_dsp/vpx_dsp_common.h"),
    ("host/vpx/vpx_dsp_rtcd.h", "vpx_dsp/vpx_filter.h"),
];

fn missing_quoted(
    root: &Path,
    files: impl IntoIterator<Item = PathBuf>,
    search_roots: &[&str],
    external: &[(&str, &str)],
) -> BTreeSet<(PathBuf, String)> {
    let root = root.canonicalize().unwrap();
    let dirs: Vec<_> = search_roots.iter().map(|r| root.join(r)).collect();
    let mut work: Vec<_> = files.into_iter().collect();
    let mut seen = BTreeSet::new();
    let mut missing = BTreeSet::new();
    assert!(!work.is_empty(), "no sources from {}", root.display());
    while let Some(path) = work.pop() {
        let path = path
            .canonicalize()
            .unwrap_or_else(|error| panic!("{}: {error}", path.display()));
        let rel = path.strip_prefix(&root).unwrap();
        if !seen.insert(path.clone()) {
            continue;
        }
        for (name, quoted) in includes(&std::fs::read(&path).unwrap()) {
            let parent = path.parent().filter(|_| quoted);
            let found = parent
                .into_iter()
                .chain(dirs.iter().map(PathBuf::as_path))
                .find_map(|dir| {
                    let candidate = dir.join(&name);
                    candidate
                        .is_file()
                        .then(|| candidate.canonicalize().unwrap())
                        .filter(|file| file.starts_with(&root))
                });
            if let Some(file) = found {
                work.push(file);
            } else if quoted
                && !external
                    .iter()
                    .any(|(from, to)| rel == Path::new(from) && name == *to)
            {
                missing.insert((rel.to_path_buf(), name));
            }
        }
    }
    missing
}

fn native_includes(guest: &str, platform: &str, layers: &Layers, switch: bool) {
    let tmp = Scratch::new(&format!("{guest}-{platform}"));
    let root = tmp.0.join("runtime");
    let stale = root.join("host/wasm/gb.c");
    std::fs::create_dir_all(stale.parent().unwrap()).unwrap();
    relift_cache::write_if_changed(&stale, b"#include \"not-in-this-stage.h\"\n").unwrap();
    mirror_runtime(
        Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../runtime")),
        &root,
        layers.mirror,
    )
    .unwrap();
    assert!(!stale.exists());
    let mut dirs = layers.rt_inc.to_vec();
    if switch {
        dirs.extend(crate::runtime_link::VK_INCLUDE);
    }
    let external = if switch { SWITCH_EXTERNAL } else { &[] };
    let files = staged_sources(&root);
    let missing = missing_quoted(&root, files.clone(), &dirs, external);
    assert!(
        missing.is_empty(),
        "{guest} {platform}: unresolved quoted includes: {missing:#?}"
    );
    if switch && platform == "linux" {
        let rec = "guests/switch/nvn/nvn_rec.c";
        std::fs::remove_file(root.join("guests/switch/nvn/nvn_rec_diff.inc")).unwrap();
        let files = files
            .into_iter()
            .filter(|path| !path.ends_with("nvn_rec_diff.inc"));
        let missing = missing_quoted(&root, files, &dirs, external);
        assert!(missing.contains(&(PathBuf::from(rec), "nvn_rec_diff.inc".into())));
    }
}

fn staged_layers(stage: &relift_stage::Layers) -> Layers {
    Layers {
        mirror: stage.mirror,
        rt_inc: stage.rt_inc,
        ..Layers::BASE
    }
}

#[test]
fn each_native_stage_has_its_quoted_includes() {
    for platform in ["linux", "windows", "macos", "android"] {
        native_includes(
            "switch",
            platform,
            &crate::switch::build::SWITCH_LAYERS,
            true,
        );
        native_includes(
            "gb",
            platform,
            &staged_layers(&relift_gb_stage::GB_LAYERS),
            false,
        );
    }
}

#[test]
fn each_browser_host_resolves_quoted_includes_from_its_packed_inputs() {
    let tmp = Scratch::new("wasi");
    let packed = tmp.0.join("packed");
    crate::runtime_pack::unpack(RUNTIME_PACK, &packed).unwrap();
    let root = packed.join("runtime");
    let gb =
        crate::wasm_c::console_sources(&root).chain(relift_gb_stage::wasi_platform_sources(&root));
    let missing = missing_quoted(&root, gb, relift_gb_stage::WASI_INCLUDE, &[]);
    assert!(missing.is_empty(), "gb: {missing:#?}");
    let nds = &relift_nds_stage::WASI_RUNTIME;
    for (name, plan, shared) in [
        ("gba", &relift_gba_stage::WASI_RUNTIME, true),
        ("n64", &relift_n64_stage::WASI_RUNTIME, true),
        ("nds", nds, false),
        (
            "linux",
            crate::guests::by_key("linux")
                .and_then(crate::guests::Guest::wasi_runtime)
                .unwrap(),
            false,
        ),
    ] {
        let mut files = plan.files(&root).unwrap();
        if shared {
            files.extend(crate::wasm_c::browser_shared(&root));
        }
        let external = if name == "nds" {
            NDS_MBEDTLS_EXTERNAL
        } else {
            &[]
        };
        let missing = missing_quoted(&root, files, plan.include, external);
        assert!(missing.is_empty(), "{name}: {missing:#?}");
    }
}
