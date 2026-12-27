use relift_info::{Apply, Audience, Setting, SettingKind, SettingUi};

fn runtime_ui(key: &str) -> SettingUi {
    let ui = |order, help: &str, labels: &[&str]| SettingUi {
        page: "Screens".into(),
        order,
        help: help.into(),
        choice_labels: labels.iter().map(|label| (*label).into()).collect(),
        ..SettingUi::default()
    };
    match key {
        "video.nds_layout" => ui(
            10,
            "How the two screens share the window",
            &[
                "Automatic",
                "Stacked",
                "Side by side",
                "Large top",
                "Large bottom",
                "Top only",
                "Bottom only",
            ],
        ),
        "video.nds_displays" => ui(
            20,
            "What each display shows when there are two",
            &[
                "Automatic",
                "Swapped",
                "Top on both",
                "Bottom on both",
                "One display",
            ],
        ),
        "video.nds_integer_scale" => ui(30, "Every pixel keeps its size", &[]),
        "video.nds_lcd_response" => ui(
            40,
            "Steady flicker effects, the way the console's slow screen shows them",
            &[],
        ),
        _ => SettingUi {
            audience: Audience::Debug,
            ..SettingUi::default()
        },
    }
}

/// The settings of the Nintendo DS layer (`runtime/guests/nds/settings.c`),
/// which a test keeps equal to their declaration.
#[must_use]
pub fn settings() -> Vec<Setting> {
    let s = |key: &str, label: &str, description: &str, default, kind| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Live,
        default,
        kind,
        ui: runtime_ui(key),
    };
    vec![
        Setting {
            key: "rtc.time".into(),
            label: "RTC start time".into(),
            description: "Clock start as YYYY-MM-DD HH:MM:SS from 2000 through 2099; empty uses host local time".into(),
            apply: Apply::Start,
            default: String::new().into(),
            kind: SettingKind::String,
            ui: runtime_ui("rtc.time"),
        },
        Setting {
            key: "console.mode".into(),
            label: "Console mode".into(),
            description: "The console a DSi cartridge starts as. auto: DSi mode, which both DSi-enhanced and DSi-exclusive cartridges run in; ds: DS mode, for a DSi-enhanced cartridge only (a DSi-exclusive one does not run in DS mode); dsi: DSi mode. A DS cartridge always runs in DS mode".into(),
            apply: Apply::Start,
            default: "auto".into(),
            kind: SettingKind::Enum {
                choices: ["auto", "ds", "dsi"].map(String::from).into(),
            },
            ui: runtime_ui("console.mode"),
        },
        Setting {
            key: "dsi.sd".into(),
            label: "DSi SD card".into(),
            description: "DSi SD card: image file or native FAT32 seed folder. Empty: no card. Image edits are in place. Folder edits persist only in .relift-sd inside the folder, not in seed files. Reopening requires the same seed.".into(),
            apply: Apply::Start,
            default: String::new().into(),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.sd"),
        },
        Setting {
            key: "dsi.nand".into(),
            label: "DSi NAND".into(),
            description: "DSi eMMC: decrypted NAND image or native seed folder with main and photo. Empty: no eMMC. Image edits are in place. Folder edits persist only in .relift-nand inside the folder, not in seed files. Reopening requires the same seed.".into(),
            apply: Apply::Start,
            default: String::new().into(),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.nand"),
        },
        Setting {
            key: "dsi.microphone".into(),
            label: "DSi capture opt-in".into(),
            description: "Process setting RELIFT_DSI_MIC=true allows the DSi title to read the host microphone".into(),
            apply: Apply::Start,
            default: false.into(),
            kind: SettingKind::Bool,
            ui: runtime_ui("dsi.microphone"),
        },
        Setting {
            key: "save.type".into(),
            label: "Backup chip".into(),
            description: "The cartridge's backup chip when no save file names it by its length: auto, eeprom512, eeprom8k, eeprom64k, eeprom128k, fram8k, fram32k, flash256k, flash512k or flash1m".into(),
            apply: Apply::Start,
            default: String::new().into(),
            kind: SettingKind::String,
            ui: runtime_ui("save.type"),
        },
        Setting {
            key: "dsi.camera_image".into(),
            label: "DSi camera image".into(),
            description: "An 8-bit P6 PPM image up to 640x480, only from RELIFT_DSI_CAMERA_IMAGE. Empty: grey bars. No host camera.".into(),
            apply: Apply::Start,
            default: String::new().into(),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.camera_image"),
        },
        s(
            "video.nds_layout",
            "Screen layout",
            "How the two screens share a window. auto: stacked in a tall window, else whichever of stacked, side by side and large top shows the most picture, with the bottom screen at least twice its size where that is possible; stacked: the top screen above the bottom one, as the console holds them; side_by_side: the top screen left of the bottom one; large_top and large_bottom: that screen at twice the size and the other one small beside or below it; top_only and bottom_only: one screen, swapped with the Swap screens control",
            "auto".into(),
            SettingKind::Enum {
                choices: [
                    "auto",
                    "stacked",
                    "side_by_side",
                    "large_top",
                    "large_bottom",
                    "top_only",
                    "bottom_only",
                ]
                .map(String::from)
                .into(),
            },
        ),
        s(
            "video.nds_displays",
            "Displays",
            "What the displays show when the device has a second one. auto: the top screen on the first display and the bottom screen on the second; swapped: the other way round; top_both and bottom_both: that screen on both displays; single: only the first display, with the screen layout",
            "auto".into(),
            SettingKind::Enum {
                choices: ["auto", "swapped", "top_both", "bottom_both", "single"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "video.nds_integer_scale",
            "Whole-number scaling",
            "Scales the screens by the largest whole multiple that fits the window, so every pixel keeps its size. Off: they fill the window with their shape kept",
            false.into(),
            SettingKind::Bool,
        ),
        s(
            "video.nds_lcd_response",
            "LCD response",
            "Shows a pixel that alternates between two colors on every frame as their mean, the way the console's slow LCD does, so a game's flicker transparency looks steady. A pixel that moves or changes for good is not touched. Off: every frame is shown as drawn",
            true.into(),
            SettingKind::Bool,
        ),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dsi_camera_image_is_a_startup_debug_path() {
        let settings = settings();
        let camera = settings
            .iter()
            .find(|setting| setting.key == "dsi.camera_image")
            .unwrap();
        assert_eq!(camera.apply, Apply::Start);
        assert_eq!(camera.kind, SettingKind::String);
        assert_eq!(camera.default, String::new());
        assert_eq!(camera.ui.audience, Audience::Debug);
    }
}
