//! Controller entry edits a private draft until Done.
use crate::ui::{bold, navigation, tone_accent, tone_ink, tone_paper, Register, Role};
use egui::{vec2, Context, Id, Key, Response, RichText};

const KEYS: &[u8] = b"abcdefghijklmnopqrstuvwxyz0123456789./-_:~@+";

fn columns(width: f32) -> usize {
    if width <= 475. {
        6
    } else {
        8
    }
}

#[derive(Clone, Default)]
struct Draft {
    text: String,
    upper: bool,
}

impl Draft {
    fn new(value: &str) -> Self {
        Self {
            text: if value.is_empty() { "https://" } else { value }.into(),
            upper: false,
        }
    }

    fn press(&mut self, key: char) {
        self.text.push(self.label(key));
    }

    fn label(&self, key: char) -> char {
        if self.upper {
            key.to_ascii_uppercase()
        } else {
            key
        }
    }
}

fn id() -> Id {
    Id::unique("source-url-keyboard")
}

pub(super) fn active(ctx: &Context) -> bool {
    ctx.data(|d| d.get_temp::<Draft>(id()).is_some())
}

/// Consume pad confirm before the single-line editor treats it as submission.
pub(super) fn begin(ctx: &Context, owner: Id) -> bool {
    if active(ctx) {
        if ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, Key::Escape)) {
            ctx.data_mut(|d| d.remove::<Draft>(id()));
            navigation::restore(ctx, owner);
        }
        return false;
    }
    navigation::pad_active(ctx)
        && ctx.memory(|m| m.has_focus(owner))
        && ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, Key::Enter))
}

pub(super) fn field(response: &mut Response, value: &mut String, open: bool) -> bool {
    /// Role::Field would launch the general path keyboard before this URL editor.
    const URL_STOP: Role = Role::Button;
    response.register(URL_STOP);
    let ctx = &response.ctx;
    let mut draft = if open && response.enabled() {
        Draft::new(value)
    } else if let Some(draft) = ctx.data_mut(|d| d.remove_temp::<Draft>(id())) {
        draft
    } else {
        return false;
    };
    let screen = ctx.content_rect();
    let cols = columns(screen.width());
    let phone = cols == 6;
    let gap = if phone { 6. } else { 7. };
    let margin = if phone { 10 } else { 16 };
    let width = (screen.width() * 0.94).min(620.) - 2. * f32::from(margin);
    let rows = KEYS.len().div_ceil(cols) + 1;
    let height = ((screen.height() - 130.) / rows as f32 - gap).clamp(20., 44.);
    let frame = egui::Frame::popup(&ctx.global_style())
        .inner_margin(margin)
        .corner_radius(12);
    let mut cancel = false;
    let mut done = false;
    let modal = egui::Modal::new(id()).frame(frame).show(ctx, |ui| {
        ui.set_width(width);
        ui.spacing_mut().item_spacing = vec2(gap, gap);
        ui.spacing_mut().button_padding = vec2(2., 2.);
        ui.spacing_mut().interact_size = vec2(0., height);
        ui.label(RichText::new("Git URL").font(bold(18.)));
        let offset = draft
            .text
            .char_indices()
            .rev()
            .nth((width / 9.) as usize)
            .map_or(0, |(i, _)| i);
        ui.add(egui::Label::new(RichText::new(&draft.text[offset..]).monospace()).truncate());
        ui.add_space(gap);
        let key = |ui: &mut egui::Ui, text: &str, n: usize, selected: bool| {
            let primary = text == "Done";
            let mut button = egui::Button::new(
                RichText::new(text)
                    .font(bold(if phone { 13. } else { 15. }))
                    .color(if primary { tone_paper() } else { tone_ink() }),
            )
            .selected(selected);
            if primary {
                button = button.fill(tone_accent());
            }
            let r = ui.add_sized([(width + gap) / n as f32 - gap, height], button);
            r.register(Role::Key);
            r.clicked()
        };
        for row in KEYS.chunks(cols) {
            ui.horizontal(|ui| {
                for &ch in row {
                    let ch = char::from(ch);
                    if key(ui, &draft.label(ch).to_string(), cols, false) {
                        draft.press(ch);
                    }
                }
            });
        }
        ui.horizontal(|ui| {
            if key(ui, "Shift", 4, draft.upper) || ui.input(|i| i.key_pressed(Key::Y)) {
                draft.upper = !draft.upper;
            }
            if key(ui, "Delete", 4, false) || ui.input(|i| i.key_pressed(Key::X)) {
                draft.text.pop();
            }
            cancel = key(ui, "Cancel", 4, false);
            done = key(ui, "Done", 4, false);
        });
    });
    if done || cancel || modal.should_close() {
        navigation::restore(ctx, response.id);
        if done && draft.text != *value {
            *value = draft.text;
            response.mark_changed();
        }
    } else {
        ctx.data_mut(|d| d.insert_temp(id(), draft));
    }
    done
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pad_cancels_then_reopens_and_commits_only_on_done() {
        for (width, rows) in [(390., 8), (1280., 6)] {
            let ctx = Context::default();
            crate::ui::install_fonts(&ctx);
            navigation::install(&ctx);
            navigation::gamepad(&ctx, crate::ui::gamepad::Family::Xbox);
            let owner = Id::unique("url-input");
            let mut value = String::new();
            let mut frame = |key: Option<Key>| {
                let _ = crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        screen_rect: Some(egui::Rect::from_min_size(
                            egui::Pos2::ZERO,
                            vec2(width, 800.),
                        )),
                        events: key
                            .into_iter()
                            .map(|key| egui::Event::Key {
                                key,
                                physical_key: None,
                                pressed: true,
                                repeat: false,
                                modifiers: Default::default(),
                            })
                            .collect(),
                        ..Default::default()
                    },
                    |ui| {
                        navigation::begin(&ctx, 0);
                        let open = begin(&ctx, owner);
                        let mut response = ui.add(egui::TextEdit::singleline(&mut value).id(owner));
                        field(&mut response, &mut value, open);
                    },
                );
            };
            frame(None);
            frame(Some(Key::Enter));
            frame(None);
            assert!(active(&ctx));
            frame(Some(Key::Y));
            frame(Some(Key::Enter));
            let draft = || ctx.data(|d| d.get_temp::<Draft>(id()).unwrap().text);
            assert_eq!(draft(), "https://A");
            frame(Some(Key::X));
            assert_eq!(draft(), "https://");
            frame(Some(Key::Escape));
            assert!(!active(&ctx));
            frame(None);
            frame(Some(Key::Enter));
            frame(None);
            frame(Some(Key::Enter));
            for _ in 0..rows {
                frame(Some(Key::ArrowDown));
            }
            for _ in 0..3 {
                frame(Some(Key::ArrowRight));
            }
            frame(Some(Key::Enter));
            assert!(!active(&ctx));
            assert_eq!(value, "https://a");
        }
    }

    #[test]
    fn phone_grid_has_six_columns_and_desktop_has_eight() {
        assert_eq!(columns(475.), 6);
        assert_eq!(columns(476.), 8);
        assert_eq!(KEYS, b"abcdefghijklmnopqrstuvwxyz0123456789./-_:~@+");
    }

    #[test]
    fn shift_preserves_url_symbols_and_digits() {
        let mut draft = Draft::new("");
        draft.press('a');
        draft.upper = true;
        for ch in "b9./-_:~@+".chars() {
            draft.press(ch);
        }
        assert_eq!(draft.text, "https://aB9./-_:~@+");
    }

    #[test]
    fn blank_url_starts_with_https_but_existing_text_is_untouched() {
        assert_eq!(Draft::new("").text, "https://");
        let url = "https://example.org/Acid.git";
        assert_eq!(Draft::new(url).text, url);
    }
}
