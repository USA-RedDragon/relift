use super::{bold, control};
use egui::FontId;

pub(super) fn secondary(phone: bool) -> FontId {
    control(if phone { 13. } else { 15. })
}

pub(super) fn footer_back() -> FontId {
    control(15.)
}

pub(super) fn library_card_action(phone: bool) -> FontId {
    control(if phone { 14. } else { 15. })
}

pub(super) fn compact_action() -> FontId {
    control(13.)
}

pub(super) fn reset_all() -> FontId {
    control(15.)
}

pub(super) fn picker_row() -> FontId {
    control(14.)
}

pub(super) fn enum_choice(selected: bool) -> FontId {
    if selected {
        bold(14.)
    } else {
        control(14.)
    }
}

pub(super) fn keyboard_key(compact: bool) -> FontId {
    control(if compact { 13. } else { 15. })
}

pub(super) fn mod_import() -> FontId {
    control(13.)
}

pub(super) enum Link {
    ComponentSelection { phone: bool },
    Mods,
    LibraryOutput,
    ReviewEdit,
    OptionReset,
}

impl Link {
    pub(super) fn font(self) -> FontId {
        control(match self {
            Self::ComponentSelection { phone: true } | Self::OptionReset => 13.,
            Self::ComponentSelection { phone: false }
            | Self::Mods
            | Self::LibraryOutput
            | Self::ReviewEdit => 15.,
        })
    }
}

#[test]
fn builder_30_role_typography_matches_at_desktop_and_phone_widths() {
    let mut errors = Vec::new();
    for phone in [false, true] {
        for (role, actual, size, weight) in [
            ("footer Back", footer_back(), 15., 600),
            (
                "library card action",
                library_card_action(phone),
                if phone { 14. } else { 15. },
                600,
            ),
            ("mod row and game menu action", compact_action(), 13., 600),
            ("Reset all", reset_all(), 15., 600),
            ("mod picker row", picker_row(), 14., 600),
            ("enum choice", enum_choice(false), 14., 600),
            ("selected enum choice", enum_choice(true), 14., 700),
            (
                "keyboard key",
                keyboard_key(phone),
                if phone { 13. } else { 15. },
                600,
            ),
            (
                "component All/Clear",
                Link::ComponentSelection { phone }.font(),
                if phone { 13. } else { 15. },
                600,
            ),
            ("Mods Cancel/Discard", Link::Mods.font(), 15., 600),
            ("library output link", Link::LibraryOutput.font(), 15., 600),
            ("review Edit", Link::ReviewEdit.font(), 15., 600),
            ("option Reset link", Link::OptionReset.font(), 13., 600),
            ("Mods Import", mod_import(), 13., 600),
            (
                "Queue secondary",
                secondary(phone),
                if phone { 13. } else { 15. },
                600,
            ),
        ] {
            let face = if weight == 600 { "control" } else { "heading" };
            let expected = FontId::new(size, egui::FontFamily::Name(face.into()));
            if actual != expected {
                errors.push(format!(
                    "{role} (phone={phone}): got {actual:?}, expected {size}/{weight}"
                ));
            }
        }
    }
    assert!(errors.is_empty(), "{}", errors.join("\n"));
}
