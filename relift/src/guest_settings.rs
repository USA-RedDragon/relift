//! `relift settings --guest <guest>`: a JSON Schema of the per-game
//! settings a guest's games have, built from the same declarations the
//! games' self-description uses ([`crate::game_settings`]) and the project
//! tables [`crate::projectfile::PROJECT_TABLES`], so a launcher never keeps
//! a second list.

use relift_info::{Setting, SettingKind};
use serde_json::{Map, Value, json};

use crate::game_settings;

/// The guest names `--guest` accepts besides the guest table's keys.
const SWITCH_GUESTS: [&str; 2] = ["switch", "switch2"];

/// Every guest name `--guest` accepts.
#[must_use]
pub fn guest_names() -> Vec<&'static str> {
    let mut names: Vec<&str> = SWITCH_GUESTS.to_vec();
    names.push("gbc");
    names.extend(crate::guests::GUESTS.iter().map(|g| g.key));
    names.sort_unstable();
    names.dedup();
    names
}

/// The runtime settings a game of `guest` has, or `None` for an unknown
/// guest.
#[must_use]
pub fn settings_for(guest: &str) -> Option<Vec<Setting>> {
    if !guest_names().contains(&guest) {
        return None;
    }
    Some(section_for(guest, Vec::new()).runtime)
}

/// The settings section of a game of the guest `key` with the game's
/// settings `game`: the runtime settings its program reads, then the game's.
#[must_use]
pub fn section_for(key: &str, game: Vec<Setting>) -> relift_info::Settings {
    match key {
        "switch" | "switch2" => game_settings::switch_section(game),
        "gb" | "gbc" => game_settings::gb_section(game),
        "n64" => {
            let mut settings = game_settings::section(game);
            settings.runtime.push(Setting {
                key: "n64.p3.device".into(),
                label: "Port 3 device".into(),
                description: "Native Nintendo 64 port 3: controller or Randnet keyboard".into(),
                apply: relift_info::Apply::Live,
                default: json!("controller"),
                kind: SettingKind::Enum {
                    choices: ["controller", "keyboard"].map(String::from).into(),
                },
                ui: relift_info::SettingUi {
                    audience: relift_info::Audience::Debug,
                    ..Default::default()
                },
            });
            settings
        }
        "nds" => game_settings::nds_section(game),
        "vectrex" => game_settings::vectrex_section(game),
        _ => game_settings::section(game),
    }
}

fn property(s: &Setting) -> Value {
    let mut p = Map::new();
    p.insert("title".into(), json!(s.label));
    p.insert("description".into(), json!(s.description));
    p.insert("default".into(), s.default.clone());
    match &s.kind {
        SettingKind::Bool => {
            p.insert("type".into(), json!("boolean"));
        }
        SettingKind::Int { min, max, step } => {
            p.insert("type".into(), json!("integer"));
            p.insert("minimum".into(), json!(min));
            p.insert("maximum".into(), json!(max));
            p.insert("multipleOf".into(), json!(step));
        }
        SettingKind::Float { min, max, .. } => {
            p.insert("type".into(), json!("number"));
            p.insert("minimum".into(), json!(min));
            p.insert("maximum".into(), json!(max));
        }
        SettingKind::Enum { choices } => {
            p.insert("type".into(), json!("string"));
            p.insert("enum".into(), json!(choices));
        }
        _ => {
            p.insert("type".into(), json!("string"));
        }
    }
    p.insert(
        "x-relift-kind".into(),
        json!(game_settings::type_name(&s.kind)),
    );
    p.insert(
        "x-relift-apply".into(),
        serde_json::to_value(s.apply).unwrap_or(Value::Null),
    );
    Value::Object(p)
}

/// The JSON Schema of the per-game settings of `guest`: `properties` holds
/// every player setting by its key, `x-relift-project-tables` the
/// top-level tables of a project file.
#[must_use]
pub fn schema(guest: &str) -> Option<Value> {
    let settings = settings_for(guest)?;
    let props: Map<String, Value> = settings
        .iter()
        .map(|s| (s.key.clone(), property(s)))
        .collect();
    Some(json!({
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "title": format!("relift per-game settings for {guest}"),
        "type": "object",
        "additionalProperties": false,
        "properties": props,
        "x-relift-guest": guest,
        "x-relift-project-tables": crate::projectfile::PROJECT_TABLES,
    }))
}

/// Prints [`schema`] for `relift settings --guest`.
///
/// # Errors
///
/// `guest` is not a guest relift knows, or the schema does not serialize.
pub fn describe(guest: &str) -> Result<(), crate::import::BoxError> {
    let Some(doc) = schema(guest) else {
        return Err(format!(
            "unknown guest {guest:?}; known: {}",
            guest_names().join(", ")
        )
        .into());
    };
    println!("{}", serde_json::to_string_pretty(&doc)?);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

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
                    SWITCH_GUESTS.contains(&g),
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
    fn every_key_the_game_carries_is_in_the_schema_with_type_default_and_help() {
        for g in guest_names() {
            let doc = schema(g).unwrap();
            let props = doc["properties"].as_object().unwrap();
            for s in settings_for(g).unwrap() {
                let p = &props[&s.key];
                assert!(p["type"].is_string(), "{g} {}", s.key);
                assert_eq!(p["default"], s.default, "{g} {}", s.key);
                assert!(
                    !p["description"].as_str().unwrap().is_empty(),
                    "{g} {}",
                    s.key
                );
                if let SettingKind::Enum { choices } = &s.kind {
                    assert_eq!(p["enum"], json!(choices));
                }
            }
            let tables: Vec<&str> = doc["x-relift-project-tables"]
                .as_array()
                .unwrap()
                .iter()
                .filter_map(Value::as_str)
                .collect();
            assert_eq!(tables, crate::projectfile::PROJECT_TABLES);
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
                property(&setting)["enum"],
                json!(["controller", "keyboard"])
            );
        }
    }

    #[test]
    fn an_unknown_guest_has_no_schema() {
        assert!(schema("no-such-guest").is_none());
    }
}
