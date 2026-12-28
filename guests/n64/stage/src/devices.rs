//! Hidden device settings supported by the native Nintendo 64 runtime.

use relift_info::{Apply, Audience, Setting, SettingKind, SettingUi};
use serde_json::json;

/// Native device selections that are documented but not shown in the player menu.
#[must_use]
pub fn device_settings() -> [Setting; 2] {
    let setting = |key: &str, label: &str, description: &str, choices: &[&str]| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Live,
        default: json!("controller"),
        kind: SettingKind::Enum {
            choices: choices.iter().map(|&choice| String::from(choice)).collect(),
        },
        ui: SettingUi {
            audience: Audience::Debug,
            ..Default::default()
        },
    };
    [
        setting(
            "n64.p3.device",
            "Port 3 device",
            "Native Nintendo 64 port 3: controller or Randnet keyboard",
            &["controller", "keyboard"],
        ),
        setting(
            "n64.p4.device",
            "Port 4 device",
            "Native Nintendo 64 port 4: controller, Randnet keyboard, or VRU with an injected result source",
            &["controller", "keyboard", "vru"],
        ),
    ]
}
