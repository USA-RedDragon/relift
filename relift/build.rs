//! Bakes the hash of the lifting sources into the binary
//! (`RELIFT_LIFT_HASH`), so the analysis and emit caches are keyed on what
//! decides their content and not on the whole executable, and packs the C
//! runtime and run-time code engine sources into `$OUT_DIR/runtime.pack`
//! (`runtime_pack.rs`), so relift can build without a source checkout.

#[path = "lift_hash.rs"]
mod lift_hash;
#[path = "src/runtime_pack.rs"]
#[allow(dead_code, reason = "build.rs uses only the writer")]
mod runtime_pack;

use std::path::Path;

// Workspace members inherited by the standalone cpus/rtcode crate. Cargo
// resolves both optional CPU frontends for its lock, even for an ARM64 build.
const ENGINE_MEMBERS: &[&str] = &[
    "core/guest",
    "core/ir",
    "core/native",
    "core/rtables",
    "core/rtcode",
    "cpus/arm64",
    "cpus/x86",
    "cpus/x86/rt",
    "cpus/x86/templates/*",
];

fn pack_workspace(root: &Path) -> Result<Vec<u8>, Box<dyn std::error::Error>> {
    let manifest: toml::Table = std::fs::read_to_string(root.join("Cargo.toml"))?.parse()?;
    let mut workspace = manifest["workspace"].as_table().expect("workspace").clone();
    workspace.insert(
        "members".into(),
        toml::Value::Array(ENGINE_MEMBERS.iter().map(|p| (*p).into()).collect()),
    );
    workspace.insert(
        "exclude".into(),
        toml::Value::Array(vec!["cpus/rtcode".into()]),
    );
    workspace
        .get_mut("dependencies")
        .and_then(toml::Value::as_table_mut)
        .expect("workspace dependencies")
        .retain(|_, dependency| {
            dependency
                .get("path")
                .and_then(toml::Value::as_str)
                .is_none_or(|path| {
                    ENGINE_MEMBERS.iter().any(|member| {
                        member
                            .strip_suffix('*')
                            .map_or(path == *member, |prefix| path.starts_with(prefix))
                    })
                })
        });
    // No root patches, profiles, other workspace members, or registry cache.
    let workspace = toml::Table::from_iter([("workspace".into(), workspace.into())]);
    let mut inputs = vec![
        "runtime".to_string(),
        "LICENSE".into(),
        "cpus/rtcode/Cargo.toml".into(),
        "cpus/rtcode/Cargo.lock".into(),
        "cpus/rtcode/src".into(),
        // The unchanged manifest declares this explicit Cargo target.
        "cpus/rtcode/tests/x86.rs".into(),
        "cpus/arm64/NOTICE-AARCHMRS".into(),
        "cpus/arm64/NOTICE-sail-arm".into(),
        "cpus/x86/NOTICE-sail-x86".into(),
    ];
    for member in ENGINE_MEMBERS {
        if let Some(dir) = member.strip_suffix("/*") {
            inputs.push(dir.into());
        } else {
            inputs.push(format!("{member}/Cargo.toml"));
            inputs.push(format!("{member}/src"));
        }
    }
    println!("cargo:rerun-if-changed=../Cargo.toml");
    for path in &inputs {
        println!("cargo:rerun-if-changed=../{path}");
    }
    let extra = vec![(
        "Cargo.toml".into(),
        toml::to_string(&workspace)?.into_bytes(),
    )];
    Ok(runtime_pack::pack(root, &inputs, extra)?)
}

fn main() {
    let manifest = std::env::var_os("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR");
    let root = Path::new(&manifest)
        .parent()
        .expect("the relift crate sits in the workspace");
    println!("cargo:rerun-if-changed=lift_hash.rs");
    for c in lift_hash::CRATES
        .iter()
        .chain(lift_hash::GLUE)
        .chain(lift_hash::GLUE_FILES)
        .chain(lift_hash::LINUX_GLUE_FILES)
    {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let h = lift_hash::hash(root).expect("the lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH={hex}");
    for c in lift_hash::GC_CRATES {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let gc = lift_hash::gc_hash(root).expect("the GameCube lifting sources can be read");
    let gc_hex: String = gc.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_GC={hex}{gc_hex}");
    let out =
        Path::new(&std::env::var_os("OUT_DIR").expect("cargo sets OUT_DIR")).join("runtime.pack");
    println!("cargo:rerun-if-changed=src/runtime_pack.rs");
    let pack = pack_workspace(root).expect("the runtime sources can be packed");
    relift_cache::write_if_changed(&out, &pack).expect("the runtime pack can be written");
    let h = lift_hash::linux_hash(root).expect("the Linux lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_LINUX={hex}");
    for c in lift_hash::switch_crates(root).expect("the Switch crates can be listed") {
        println!("cargo:rerun-if-changed=../{c}");
    }
    let h = lift_hash::switch_hash(root).expect("the Switch lifting sources can be read");
    let hex: String = h.iter().map(|b| format!("{b:02x}")).collect();
    println!("cargo:rustc-env=RELIFT_LIFT_HASH_SWITCH={hex}");
}
