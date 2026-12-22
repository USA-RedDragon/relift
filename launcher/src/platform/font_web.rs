pub(crate) fn face(family: &str, style: &str) -> Option<Vec<u8>> {
    match (family, style) {
        ("Noto Sans", "Bold") => {
            Some(include_bytes!("../../web/assets/fonts/NotoSans-Bold.ttf").to_vec())
        }
        _ => None,
    }
}
