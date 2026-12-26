//! A modal edits a draft, never the underlying path until Done.
use super::{bold, navigation, tone_accent, tone_ink, tone_paper, Register, Role};
use egui::{vec2, Context, Id, Key, Response, RichText};

#[derive(Clone, Default)]
struct Editor {
    owner: Option<Id>,
    draft: Option<String>,
    lower: bool,
    symbols: bool,
    cancelled: bool,
}
fn id() -> Id {
    Id::unique("pad-text-entry")
}

pub(super) fn open(ctx: &Context, owner: Id) {
    ctx.data_mut(|d| {
        d.insert_temp(
            id(),
            Editor {
                owner: Some(owner),
                ..Default::default()
            },
        )
    });
}

pub(super) fn active(ctx: &Context) -> bool {
    let active = ctx.data(|d| d.get_temp::<Editor>(id()).is_some());
    if active && ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, Key::Escape)) {
        ctx.data_mut(|d| d.get_temp_mut_or_default::<Editor>(id()).cancelled = true);
    }
    active
}

pub(super) fn field(response: &mut Response, label: &str, value: &mut String) {
    let ctx = &response.ctx;
    let Some(mut editor) = ctx.data_mut(|d| d.remove_temp::<Editor>(id())) else {
        return;
    };
    if editor.owner != Some(response.id) || !response.enabled() {
        ctx.data_mut(|d| d.insert_temp(id(), editor));
        return;
    }
    let draft = editor.draft.get_or_insert_with(|| value.clone());
    let mut accept = false;
    let frame = egui::Frame::popup(&ctx.global_style())
        .inner_margin(16)
        .corner_radius(12);
    let modal = egui::Modal::new(id()).frame(frame).show(ctx, |ui| {
        let width = (ctx.content_rect().width() - 64.).clamp(235., 476.);
        let gap = if width < 360. { 4. } else { 7. };
        let height = ((ctx.content_rect().height() - 150.) / 8. - gap).clamp(24., 44.);
        ui.set_width(width);
        ui.spacing_mut().item_spacing = vec2(gap, gap);
        ui.spacing_mut().button_padding = vec2(2., 2.);
        ui.spacing_mut().interact_size = vec2(0., height);
        ui.label(RichText::new(label).font(bold(18.)));
        let display = if draft.is_empty() {
            "…"
        } else {
            draft.as_str()
        };
        let offset = display
            .char_indices()
            .rev()
            .nth(if width < 360. { 26 } else { 44 })
            .map_or(0, |(i, _)| i);
        ui.add(egui::Label::new(RichText::new(&display[offset..]).monospace()).truncate());
        ui.add_space(gap);
        let keys = if editor.symbols {
            r#"/\.:_-~+@#$%&*()[]{}<>=!?',;`|^""#
        } else if editor.lower {
            "abcdefghijklmnopqrstuvwxyz0123456789"
        } else {
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
        };
        let cell = (width - 5. * gap) / 6.;
        let key = |ui: &mut egui::Ui, txt: &str, w: f32| {
            let primary = txt == "Done";
            let mut button = egui::Button::new(
                RichText::new(txt)
                    .font(super::typography::keyboard_key(width < 360.))
                    .color(if primary { tone_paper() } else { tone_ink() }),
            );
            if primary {
                button = button.fill(tone_accent());
            }
            let key = ui.add_sized([w, height], button);
            key.register(Role::Key);
            key.clicked()
        };
        for row in keys.as_bytes().chunks(6) {
            ui.horizontal(|ui| {
                for ch in row {
                    if key(ui, &char::from(*ch).to_string(), cell) {
                        draft.push(char::from(*ch));
                    }
                }
            });
        }
        let wide = cell * 2. + gap;
        ui.horizontal(|ui| {
            if key(ui, "Shift", wide) || ui.input(|i| i.key_pressed(Key::Y)) {
                editor.lower = !editor.lower;
                editor.symbols = false;
            }
            if key(ui, if editor.symbols { "ABC" } else { "/:#" }, wide) {
                editor.symbols = !editor.symbols;
            }
            if key(ui, "Delete", wide) || ui.input(|i| i.key_pressed(Key::X)) {
                draft.pop();
            }
        });
        ui.horizontal(|ui| {
            if key(ui, "Cancel", wide) {
                editor.cancelled = true;
            }
            if key(ui, "Space", wide) {
                draft.push(' ');
            }
            accept = key(ui, "Done", wide);
        });
    });
    if accept || editor.cancelled || modal.should_close() {
        navigation::restore(ctx, response.id);
        if accept && *draft != *value {
            *value = std::mem::take(draft);
            response.mark_changed();
        }
    } else {
        ctx.data_mut(|d| d.insert_temp(id(), editor));
    }
}
