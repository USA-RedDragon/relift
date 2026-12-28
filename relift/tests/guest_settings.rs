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
