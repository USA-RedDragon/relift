use std::path::{Path, PathBuf};

use super::{
    SWITCH_ONLY, gb_settings, input_settings, nds_settings, runtime_settings, touch_pad_settings,
};

const HARNESS: &str = r#"#include <stdint.h>
#include <stdio.h>
#include "core.h"
#include <relift/settings.h>
DECLARE_PROTOTYPE
const rl_guest_desc *rl_core_guest(void) { return NULL; }
/* The harness links neither the warm-up screen nor the Switch render size list. */
_Bool rl_warmup_blocking(void) { return 0; }
size_t rl_switch_render_sizes(rl_render_size *out, size_t max) { (void)out; (void)max; return 0; }
/* Nor the frame counter, the mods, the menu, the PNG writer, text entry or the input recorder, which the input
   script and the ports call at run time. */
uint64_t rl_frame_count(void) { return 0; }
_Bool rl_mod_on(uint32_t index) { (void)index; return 0; }
uint32_t rl_mods_frame(void) { return 0; }
void rl_menu_view(uint32_t w, uint32_t h, float scale) { (void)w; (void)h; (void)scale; }
void rl_menu_open(int what, _Bool launcher) { (void)what; (void)launcher; }
void rl_menu_close(void) {}
void rl_menu_nav(int nav) { (void)nav; }
const uint8_t *rl_menu_pixels(uint32_t *w, uint32_t *h, int32_t dirty[4]) { *w = *h = 0; (void)dirty; return 0; }
_Bool rl_menu_window_shot(const char *path, uint32_t ms) { (void)path; (void)ms; return 0; }
_Bool rl_menu_window_shot_wanted(void) { return 0; }
_Bool rl_png_write_rgba(const char *p, uint32_t w, uint32_t h, const uint8_t *px, size_t s, _Bool pm)
{
    (void)p; (void)w; (void)h; (void)px; (void)s; (void)pm;
    return 0;
}
_Bool rl_text_entry_active(void) { return 0; }
void rl_input_record_frame(uint64_t frame) { (void)frame; }
/* Nor the weak-laptop preset or the pipeline list, whose action rows the runtime declaration starts. */
void rl_presets_start(void) {}
void rl_pipeline_list_start(void) {}
void rl_aa_register(void) {}
_Bool rl_post_integer(_Bool fit) { return !fit; }
_Bool rl_nfc_tap(const char *path) { (void)path; return 0; }
void rl_nfc_remove(void) {}
int main(void)
{
    static char b[1 << 20];
    DECLARE_CALL;
    rl_settings_schema_json(b, sizeof b);
    puts(b);
    return 0;
}
"#;

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../target/tmp")
        .join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn declared(
    name: &str,
    declare: &str,
    takes_defaults: bool,
    includes: &[&str],
    sources: &[&str],
) -> Option<Vec<serde_json::Value>> {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return None;
    };
    let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let dir = scratch(name);
    let src = dir.join("harness.c");
    let (params, args) = if takes_defaults {
        ("const char *const *", "NULL")
    } else {
        ("void", "")
    };
    let harness = HARNESS
        .replace("DECLARE_PROTOTYPE", &format!("void {declare}({params});"))
        .replace("DECLARE_CALL", &format!("{declare}({args})"));
    relift_cache::write_if_changed(&src, harness.as_bytes()).unwrap();
    let exe = dir.join(format!("harness{}", std::env::consts::EXE_SUFFIX));
    let mut cmd = relift_proc::command(&cc);
    cmd.args([
        "-std=c11",
        "-D_GNU_SOURCE",
        "-D_DARWIN_C_SOURCE",
        "-DRL_HAVE_SCREENFX=1",
    ]);
    if cfg!(target_arch = "x86_64") {
        cmd.arg("-mcx16");
    }
    for inc in ["core/include", "core"].iter().chain(includes) {
        cmd.arg(format!("-I{}", rt.join(inc).display()));
    }
    cmd.arg(&src);
    for f in [
        "core/settings.c",
        "core/log.c",
        "core/ports.c",
        "core/input.c",
        "core/input_script.c",
        "core/touchpad.c",
        "core/touchpad_layout.c",
        "core/touchpad_draw.c",
        "core/touchpad_font.c",
        "core/mouse.c",
        "core/appinfo.c",
    ]
    .iter()
    .chain(sources)
    {
        cmd.arg(rt.join(f));
    }
    cmd.arg("-o").arg(&exe).arg("-lpthread").arg("-lm");
    let out = cmd.output().expect("clang runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let run = relift_proc::command(&exe)
        .output()
        .expect("the harness runs");
    assert!(run.status.success());
    let mut c: Vec<serde_json::Value> = serde_json::from_slice(&run.stdout).unwrap();
    for s in &mut c {
        s.as_object_mut().unwrap().remove("env");
    }
    Some(c.into_iter().map(numbers_as_floats).collect())
}

fn assert_schema_parity(runtime: &[serde_json::Value], rust: &[serde_json::Value]) {
    fn keys(schema: &[serde_json::Value]) -> Vec<&str> {
        schema.iter().map(|s| s["key"].as_str().unwrap()).collect()
    }
    let runtime_keys = keys(runtime);
    let rust_keys = keys(rust);
    let c: std::collections::BTreeSet<_> = runtime_keys.iter().copied().collect();
    let r: std::collections::BTreeSet<_> = rust_keys.iter().copied().collect();
    let missing: Vec<_> = c.difference(&r).collect();
    let extra: Vec<_> = r.difference(&c).collect();
    assert!(
        missing.is_empty() && extra.is_empty(),
        "missing Rust settings: {missing:?}; Rust-only settings: {extra:?}"
    );
    assert_eq!(
        runtime_keys.len(),
        c.len(),
        "duplicate keys in the C registry"
    );
    assert_eq!(
        rust_keys.len(),
        r.len(),
        "duplicate keys in the Rust schema"
    );
    for (c, r) in runtime_keys.iter().zip(&rust_keys) {
        assert_eq!(c, r, "settings order differs: C has {c}, Rust has {r}");
    }
    let differences: Vec<_> = runtime
        .iter()
        .zip(rust)
        .filter(|(c, r)| c != r)
        .map(|(c, r)| format!("{}\nC: {c}\nRust: {r}", c["key"]))
        .collect();
    assert!(differences.is_empty(), "{}", differences.join("\n\n"));
}

fn as_json(settings: &[relift_info::Setting]) -> Vec<serde_json::Value> {
    settings
        .iter()
        .map(|s| numbers_as_floats(serde_json::to_value(s).unwrap()))
        .collect()
}

/// `v` with every number as a float, so a float setting's whole-number bounds, which C prints as `1` and serde as
/// `1.0`, compare equal.
fn numbers_as_floats(v: serde_json::Value) -> serde_json::Value {
    match v {
        serde_json::Value::Number(n) => n
            .as_f64()
            .and_then(serde_json::Number::from_f64)
            .map_or(serde_json::Value::Number(n), serde_json::Value::Number),
        serde_json::Value::Array(a) => a.into_iter().map(numbers_as_floats).collect(),
        serde_json::Value::Object(o) => o
            .into_iter()
            .map(|(k, x)| (k, numbers_as_floats(x)))
            .collect(),
        other => other,
    }
}

/// runtime_settings in the order the C declares them: rl_settings_declare_runtime declares the mouse and input
/// settings (input_settings) right after the core's own list, which ends with stats.trace.
fn core_settings() -> Vec<relift_info::Setting> {
    let mut rust = runtime_settings();
    let at = rust
        .iter()
        .position(|s| s.key == "stats.trace")
        .expect("the core list ends with stats.trace")
        + 1;
    rust.splice(at..at, input_settings());
    rust
}

#[test]
fn the_runtime_schema_in_c_equals_the_list_in_rust() {
    let Some(mut c) = declared(
        "settings-schema",
        "rl_switch_declare_settings",
        false,
        &[
            "cpus/arm64/include",
            "cpus/arm64",
            "gpuapi/vk",
            "guests/switch",
        ],
        &[
            "gpuapi/vk/vk_settings.c",
            "guests/switch/ports_gen.c",
            "guests/switch/settings.c",
            "guests/switch/touchpad.c",
            "cpus/arm64/pac.c",
        ],
    ) else {
        return;
    };
    let layout = c.len();
    c.retain(|s| {
        !s["key"]
            .as_str()
            .unwrap()
            .starts_with("input.touch_pad.layout.switch.")
    });
    assert!(c.len() < layout);
    let mut rust = core_settings();
    rust.extend(touch_pad_settings());
    for key in [
        "video.frame_cap",
        "text_entry.panel",
        "vk.keep_attachments",
        "vk.decode_bc",
        "nvn.memory",
        "kernel.layout",
    ] {
        let entry = rust.iter().find(|entry| entry.key == key).unwrap();
        assert_eq!(entry.ui.audience, relift_info::Audience::Debug, "{key}");
    }
    assert_schema_parity(&c, &as_json(&rust));
}

#[test]
fn the_game_boy_schema_in_c_equals_the_lists_in_rust() {
    let Some(c) = declared(
        "settings-schema-gb",
        "rl_gb_declare_settings",
        false,
        &["guests/gb/exact"],
        &["guests/gb/exact/settings.c"],
    ) else {
        return;
    };
    let mut rust = core_settings();
    rust.retain(|s| !SWITCH_ONLY.contains(&s.key.as_str()));
    rust.extend(gb_settings());
    assert_schema_parity(&c, &as_json(&rust));
}

#[test]
fn monochrome_screen_colors_match_the_launcher_schema() {
    let Some(c) = declared(
        "settings-schema-monochrome",
        "rl_settings_declare_monochrome",
        false,
        &[],
        &[],
    ) else {
        return;
    };
    let rust = relift_stage::monochrome_settings(&super::runtime_ui);
    assert_schema_parity(&c, &as_json(&rust));
}

#[test]
fn the_vectrex_schema_in_c_equals_the_lists_in_rust() {
    let Some(c) = declared(
        "settings-schema-vectrex",
        "vectrex_draw_declare_settings",
        false,
        &["guests/vectrex"],
        &["guests/vectrex/draw.c"],
    ) else {
        return;
    };
    let mut rust = core_settings();
    rust.retain(|s| !SWITCH_ONLY.contains(&s.key.as_str()));
    rust.extend(super::vectrex_settings());
    assert_schema_parity(&c, &as_json(&rust));
}

#[test]
fn the_ds_schema_in_c_equals_the_lists_in_rust() {
    let Some(c) = declared(
        "settings-schema-nds",
        "rl_nds_declare_settings",
        false,
        &["cpus/arm32/include", "cpus/arm32", "guests/nds"],
        &["guests/nds/settings.c"],
    ) else {
        return;
    };
    let mut rust = core_settings();
    rust.retain(|s| !SWITCH_ONLY.contains(&s.key.as_str()));
    rust.extend(nds_settings());
    let chip = rust
        .iter()
        .find(|s| s.key == "save.type")
        .expect("DS backup chip");
    assert_eq!(chip.ui.audience, relift_info::Audience::Debug);
    assert_schema_parity(&c, &as_json(&rust));
}

#[test]
fn the_n64_picture_export_matches_the_runtime_schema() {
    let root = "guests/n64";
    let source = format!("{root}/picture.c");
    let Some(c) = declared(
        "settings-schema-n64-picture",
        "rl_n64_declare_picture",
        true,
        &["cpus/mips/include", "cpus/mips", "cpus/rsp", root],
        &[&source],
    ) else {
        return;
    };
    let rust = as_json(
        &crate::guests::by_key("n64")
            .unwrap()
            .stage_runtime_settings(),
    );
    assert_schema_parity(&c, &rust);
}
