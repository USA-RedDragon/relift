use crate::{import::BoxError, settings::Settings};
use serde_json::{Value, json};

fn supported_setting(key: &str) -> bool {
    matches!(key, "cache-dir" | "runtime-dir" | "jobs" | "toolchain")
}

fn schema() -> Result<Value, BoxError> {
    let mut doc: Value =
        serde_json::from_str(&configulator::Configulator::<Settings>::json_schema())?;
    if let Some(fields) = doc["properties"].as_object_mut() {
        fields.retain(|key, _| supported_setting(key));
        if let Some(tools) = fields["toolchain"]["properties"].as_object_mut() {
            tools.retain(|key, _| matches!(key.as_str(), "clang" | "ninja" | "zig"));
        }
    }
    doc["x-relift-product"] = json!("library");
    doc["x-relift-products"] = json!(["static", "shared"]);
    doc["x-relift-targets"] = json!([{"id":"host", "available":super::Target::select(&[], &[]).is_ok()}, {"id":"windows-x64"},{"id":"macos-arm64"},{"id":"wasm32-wasip1"}]);
    Ok(doc)
}

use crate::resources::access::executable;
use std::path::{Path, PathBuf};

pub(super) fn tool(setting: &Path, name: &str) -> Option<PathBuf> {
    let managed = crate::build::managed_tool(name);
    let tool = if setting.as_os_str().is_empty() {
        managed.as_deref().unwrap_or(Path::new(name))
    } else {
        setting
    };
    if tool.components().count() > 1 {
        return executable(tool)
            .then(|| std::path::absolute(tool).ok())
            .flatten();
    }
    let mut file = tool.as_os_str().to_owned();
    if cfg!(windows) && tool.extension().is_none() {
        file.push(".exe");
    }
    std::env::split_paths(&std::env::var_os("PATH")?)
        .map(|d| d.join(&file))
        .find(|p| executable(p))
        .and_then(|p| std::path::absolute(p).ok())
}

pub(super) fn compiler(settings: &Settings) -> Option<(PathBuf, bool)> {
    let t = &settings.toolchain;
    if t.clang.as_os_str().is_empty()
        && let Some(zig) = tool(&t.zig, "zig")
    {
        return Some((zig, true));
    }
    tool(&t.clang, "clang").map(|p| (p, false))
}

pub(super) fn resources(
    settings: &Settings,
    projects: &std::collections::BTreeMap<String, super::Project>,
    source: Option<&std::path::Path>,
) -> Result<(), BoxError> {
    use crate::build;
    use std::{collections::BTreeMap, path::Path};
    let found = |path: &Path, name| tool(path, name).is_some();
    let runtime = if settings.runtime_dir.as_os_str().is_empty() {
        build::checkout_runtime().is_some() || !build::RUNTIME_PACK.is_empty()
    } else {
        settings.runtime_dir.join("core").is_dir()
    };
    let tools = BTreeMap::from([
        (
            "C compiler",
            if cfg!(target_os = "linux") {
                compiler(settings).is_some()
            } else {
                found(&settings.toolchain.zig, "zig")
            },
        ),
        ("relift runtime", runtime),
    ]);
    let base = std::env::current_dir()?.join("build/library");
    let outputs = projects
        .keys()
        .map(|name| base.join(name))
        .collect::<Vec<_>>();
    let bytes = match source {
        Some(path) => Some(path.metadata()?.len()),
        None => projects.values().try_fold(0_u64, |total, project| {
            total.checked_add(project.root.metadata().ok()?.len())
        }),
    };
    let shard_bytes = projects
        .values()
        .map(|project| {
            if project.guest == "windows" {
                relift_emit::SHARD_BYTES
            } else {
                super::SHARD_BYTES
            }
        })
        .max()
        .unwrap_or(super::SHARD_BYTES);
    let output_json = serde_json::to_value(&outputs)
        .map_err(|err| format!("library resources: cannot serialize `outputs` as JSON: {err}"))?;
    let logs = outputs
        .iter()
        .map(|path| path.join("obj/.ninja_log"))
        .collect::<Vec<_>>();
    let log_json = serde_json::to_value(logs)
        .map_err(|err| format!("library resources: cannot serialize `logs` as JSON: {err}"))?;
    let data = json!({
        "product": "library",
        "build_supported": super::Target::select(&[], &[]).is_ok(),
        "appimage_supported": false, "cache_namespace": null,
        "tools": tools,
        "optional_tools": {"Clang": found(&settings.toolchain.clang,"clang"), "Ninja": found(&settings.toolchain.ninja, "ninja")},
        "available_bytes": relift_build::available_memory(),
        "cpus": relift_build::job_count(0), "jobs": settings.jobs,
        "job_bytes": relift_build::compile_memory(u64::try_from(shard_bytes)?),
        "source_bytes": bytes,
        "work": null,
        "logs": log_json,
        "outputs": output_json,
    });
    println!("{data}");
    Ok(())
}

fn sample(doc: &Value) -> Result<toml::Value, BoxError> {
    let Some(properties) = doc.get("properties").and_then(Value::as_object) else {
        return Ok(serde_json::from_value(
            doc.get("default").cloned().unwrap_or(json!("")),
        )?);
    };
    let fields = properties
        .iter()
        .map(|(key, field)| Ok((key.clone(), sample(field)?)))
        .collect::<Result<toml::Table, BoxError>>()?;
    Ok(toml::Value::Table(fields))
}

pub(super) fn describe(json: bool) -> Result<(), BoxError> {
    let doc = schema()?;
    let text = if json {
        serde_json::to_string_pretty(&doc)?
    } else {
        toml::to_string_pretty(&sample(&doc)?)?
    };
    println!("{text}");
    Ok(())
}
