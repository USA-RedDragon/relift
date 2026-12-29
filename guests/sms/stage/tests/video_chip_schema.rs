use std::path::Path;

use relift_info::{Apply, Audience, SettingKind};

#[test]
fn video_chip_stage_schema_matches_c() {
    let here = Path::new(env!("CARGO_MANIFEST_DIR"));
    let runtime = here.join("../../../runtime");
    let scratch = Path::new(env!("CARGO_TARGET_TMPDIR"));
    std::fs::create_dir_all(scratch).unwrap();
    let exe = scratch.join(format!("video-chip-schema{}", std::env::consts::EXE_SUFFIX));
    let out = relift_proc::command("clang")
        .args(["-std=c11", "-D_GNU_SOURCE", "-D_DARWIN_C_SOURCE"])
        .arg("-I")
        .arg(runtime.join("core/include"))
        .arg("-I")
        .arg(runtime.join("core"))
        .arg("-I")
        .arg(runtime.join("guests/sms"))
        .arg("-I")
        .arg(runtime.join("third_party/emu2149"))
        .arg(here.join("tests/video_chip_schema.c"))
        .arg(runtime.join("guests/sms/run/settings.c"))
        .arg(runtime.join("guests/sms/gameid.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("clang runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let raw = relift_proc::command(&exe)
        .output()
        .expect("the harness runs");
    assert!(
        raw.status.success(),
        "{}",
        String::from_utf8_lossy(&raw.stderr)
    );
    let c: Vec<_> = std::str::from_utf8(&raw.stdout).unwrap().lines().collect();
    let settings = relift_sms_stage::STAGE.runtime_settings.unwrap()(&|_| unreachable!());
    let [setting] = &settings[..] else {
        panic!("expected exactly one stage setting")
    };
    assert_eq!(setting.apply, Apply::Start);
    assert_eq!(setting.ui.audience, Audience::Player);
    assert!(setting.ui.game_only);
    let SettingKind::Enum { choices } = &setting.kind else {
        panic!("expected an enum")
    };
    let order = setting.ui.order.to_string();
    let len = choices.len().to_string();
    let mut rust = vec![
        setting.key.as_str(),
        &setting.label,
        &setting.description,
        &setting.ui.page,
        &order,
        setting.default.as_str().unwrap(),
        &len,
    ];
    assert_eq!(choices.len(), setting.ui.choice_labels.len());
    assert_eq!(choices.len(), setting.ui.choice_help.len());
    for ((id, label), help) in choices
        .iter()
        .zip(setting.ui.choice_labels.iter())
        .zip(setting.ui.choice_help.iter())
    {
        rust.extend([id.as_str(), label.as_str(), help.as_str()]);
    }
    assert_eq!(c, rust);
    assert_ne!(c, rust[..rust.len() - 3]);
}
