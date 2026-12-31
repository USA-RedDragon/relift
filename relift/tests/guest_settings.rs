use relift::game_settings;
use relift::guest_settings::{guest_names, schema, settings_for};
use serde_json::json;

fn keys(guest: &str) -> Vec<String> {
    schema(guest).unwrap()["properties"]
        .as_object()
        .unwrap()
        .keys()
        .cloned()
        .collect()
}

#[test]
fn switch_only_keys_appear_only_for_switch() {
    for g in guest_names() {
        let k = keys(g);
        for key in game_settings::SWITCH_ONLY {
            assert_eq!(
                k.contains(&(*key).to_string()),
                matches!(g, "switch" | "switch2"),
                "{g} {key}"
            );
        }
    }
}

#[test]
fn gb_and_nds_keys_appear_only_for_their_guests() {
    for g in guest_names() {
        let k = keys(g);
        for s in game_settings::gb_settings() {
            assert_eq!(
                k.contains(&s.key),
                matches!(g, "gb" | "gbc"),
                "{g} {}",
                s.key
            );
        }
        for s in game_settings::nds_settings() {
            assert_eq!(k.contains(&s.key), g == "nds", "{g} {}", s.key);
        }
        for s in game_settings::vectrex_settings() {
            assert_eq!(k.contains(&s.key), g == "vectrex", "{g} {}", s.key);
        }
    }
}

#[test]
fn only_monochrome_guests_opted_in_to_screen_colors_offer_the_choice() {
    let key = "picture.monochrome_palette";
    assert!(guest_names().contains(&"supervision"));
    for guest in guest_names() {
        let schema = schema(guest).unwrap();
        let choice = &schema["properties"][key];
        if guest == "supervision" {
            assert_eq!(choice["title"], "Screen colors");
            assert_eq!(choice["default"], "original");
            assert_eq!(choice["enum"], json!(["original", "grayscale"]));
        } else {
            assert!(choice.is_null(), "{guest} declares {key}");
        }
    }
}

#[test]
fn only_master_system_declares_the_video_chip_choice() {
    let key = "sms.video_chip";
    assert!(guest_names().contains(&"sms"));
    for guest in guest_names() {
        let settings = settings_for(guest).unwrap();
        let found = settings.iter().find(|setting| setting.key == key);
        if guest != "sms" {
            assert!(found.is_none(), "{guest} declares {key}");
            continue;
        }
        let setting = found.expect("Master System does not declare a video chip choice");
        assert_eq!(setting.label, "Video chip");
        assert_eq!(setting.ui.audience, relift_info::Audience::Player);
        assert_eq!(setting.ui.page, "Graphics");
        assert!(setting.ui.game_only);
        assert_eq!(setting.apply, relift_info::Apply::Start);
        assert_eq!(setting.default, json!("later"));
        assert_eq!(
            schema(guest).unwrap()["properties"][key]["enum"],
            json!(["later", "original"])
        );
    }
}

#[test]
fn n64_port_three_keyboard_is_documented_but_hidden() {
    for guest in guest_names() {
        let Some(setting) = settings_for(guest)
            .unwrap()
            .into_iter()
            .find(|setting| setting.key == "n64.p3.device")
        else {
            assert_ne!(guest, "n64");
            continue;
        };
        assert_eq!(guest, "n64");
        assert_eq!(setting.ui.audience, relift_info::Audience::Debug);
        assert_eq!(setting.default, json!("controller"));
        assert_eq!(
            schema(guest).unwrap()["properties"][&setting.key]["enum"],
            json!(["controller", "keyboard"])
        );
    }
}

#[test]
fn n64_vru_is_a_hidden_port_four_device() {
    for guest in guest_names() {
        let settings = settings_for(guest).unwrap();
        let key = "n64.p4.device";
        let setting = settings.iter().find(|setting| setting.key == key);
        if guest != "n64" {
            assert!(setting.is_none(), "{guest} declares {key}");
            continue;
        }
        let setting = setting.expect("missing port four device setting");
        assert_eq!(setting.ui.audience, relift_info::Audience::Debug);
        assert_eq!(setting.apply, relift_info::Apply::Live);
        assert_eq!(setting.default, json!("controller"));
        let props = &schema(guest).unwrap()["properties"];
        assert_eq!(props[key]["enum"], json!(["controller", "keyboard", "vru"]));
        assert_eq!(
            props["n64.p3.device"]["enum"],
            json!(["controller", "keyboard"])
        );
    }
}
