use std::path::Path;

fn game(text: &str) -> toml::Value {
    toml::from_str(text).unwrap()
}

#[test]
fn missing_required_file_explains_accepted_input() {
    let game = game("guest = 'odyssey2'");
    let error =
        relift_stage::required_system_file_with(None, &game, Path::new("unused"), "charset")
            .unwrap_err()
            .to_string();
    assert!(error.contains("game.charset"), "{error}");
    assert!(error.contains("Character ROM"), "{error}");
    assert!(error.contains("512 bytes"), "{error}");
    assert!(error.contains("--system-file charset PATH"), "{error}");
}

#[test]
fn absent_optional_file_leaves_the_fallback_to_the_guest() {
    let game = game("guest = 'sms'\nconsole = 'cv'");
    assert!(
        relift_stage::system_file_with(None, &game, Path::new("unused"), "bios")
            .unwrap()
            .is_none()
    );
}

#[test]
fn other_guests_slots_are_rejected() {
    let game = game("guest = 'odyssey2'");
    let error = relift_stage::system_file_with(None, &game, Path::new("unused"), "font")
        .unwrap_err()
        .to_string();
    assert!(error.contains("game.font"), "{error}");
}

#[test]
fn the_pin_must_be_a_string() {
    let game = game("guest = 'odyssey2'\ncharset_sha256 = 5");
    let error = relift_stage::system_file_with(None, &game, Path::new("unused"), "charset")
        .unwrap_err()
        .to_string();
    assert!(error.contains("game.charset_sha256"), "{error}");
}
