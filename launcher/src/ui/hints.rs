//! Builder-26 button strip, sized in points. Draw the geometric face buttons
//! directly: not every system face contains the PlayStation symbols.
use super::{bold, control, gamepad::Family, tone_ink, tone_line, tone_paper, Role, NARROW_WIDTH};
use egui::{vec2, Context, LayerId, Rect, Stroke};

#[derive(Clone, Copy)]
pub(super) struct Bar {
    area: Rect,
    layer: LayerId,
    pad: Option<Family>,
    library: bool,
    activity: bool,
}
impl Bar {
    pub(super) fn reserve(
        view: &mut Rect,
        layer: LayerId,
        pad: Option<Family>,
        library: bool,
        activity: bool,
    ) -> Self {
        let mut area = *view;
        view.max.y -= if view.width() < NARROW_WIDTH {
            36.
        } else {
            43.
        };
        area.min.y = view.max.y;
        Self {
            area,
            layer,
            pad,
            library,
            activity,
        }
    }
    pub(super) fn paint(self, ctx: &Context, role: Role, layer: LayerId) {
        let [ok, back, manage, prev, next] = match self.pad {
            Some(Family::Xbox) => ["A", "B", "X", "LB", "RB"],
            Some(Family::Nintendo) => ["A", "B", "Y", "L", "R"],
            Some(Family::Playstation) => ["×", "○", "□", "L1", "R1"],
            None => ["Enter", "Esc", "X", "PgUp", "PgDn"],
        };
        let verb = match role {
            Role::Title(_) => "Launch",
            Role::Field(_) => "Edit",
            Role::Toggle => "Toggle",
            Role::Slider => "Done",
            _ => "Select",
        };
        let mut items = vec![(ok, verb), (back, "Back")];
        if role == Role::Key {
            let upper = match self.pad {
                Some(Family::Playstation) => "△",
                Some(Family::Nintendo) => "X",
                _ => "Y",
            };
            items.extend([(manage, "Delete"), (upper, "Shift")]);
        } else if layer == self.layer {
            if matches!(role, Role::Title(_)) {
                items.push((manage, "Manage"));
            }
            if self.library {
                items.push((prev, "New build"));
            }
            if self.activity {
                items.extend([(prev, "Previous"), (next, "Next")]);
            } else {
                items.push((next, "Queue"));
            }
        }
        let p = ctx.layer_painter(self.layer);
        let area = self.area;
        p.hline(area.x_range(), area.top(), Stroke::new(1., tone_line()));
        let phone = area.width() < NARROW_WIDTH;
        let mut size = if phone { 12. } else { 14. };
        let text_width = |s: &str, face| p.layout_no_wrap(s.to_owned(), face, tone_ink()).size().x;
        let width = |s: &str, size: f32| text_width(s, control(size));
        let spacing = if phone { 0.5 } else { 1. };
        let badge = |key: &str, size: f32| {
            if matches!(key, "×" | "○" | "□" | "△") {
                1.6 * size
            } else {
                (text_width(key, bold(size)) + size * 0.8).max(size * 1.6)
            }
        };
        let total = |size: f32| {
            items
                .iter()
                .map(|(key, label)| badge(key, size) + size * (spacing + 0.35) + width(label, size))
                .sum::<f32>()
                - spacing * size
        };
        while total(size) > area.width() - 8. && size > 9. {
            size -= 0.5;
        }
        let mut x = area.center().x - total(size) / 2.;
        for (key, label) in items {
            let w = badge(key, size);
            let c = egui::pos2(x + w / 2., area.center().y);
            p.rect_filled(
                Rect::from_center_size(c, vec2(w, size * 1.6)),
                size,
                tone_ink(),
            );
            let pen = Stroke::new(1.6, tone_paper());
            let r = size * 0.33;
            match key {
                "×" => {
                    for dy in [r, -r] {
                        let v = vec2(r, dy);
                        p.line_segment([c - v, c + v], pen);
                    }
                }
                "○" => {
                    p.circle_stroke(c, r * 1.14, pen);
                }
                "△" => {
                    p.add(egui::Shape::closed_line(
                        vec![
                            c + vec2(0., -r * 1.2),
                            c + vec2(-1.15 * r, r),
                            c + vec2(1.15 * r, r),
                        ],
                        pen,
                    ));
                }
                "□" => {
                    p.rect_stroke(
                        Rect::from_center_size(c, vec2(r * 2., r * 2.)),
                        0,
                        pen,
                        egui::StrokeKind::Middle,
                    );
                }
                _ => {
                    p.text(
                        c,
                        egui::Align2::CENTER_CENTER,
                        key,
                        bold(size),
                        tone_paper(),
                    );
                }
            }
            x += w + size * 0.35;
            p.text(
                egui::pos2(x, c.y),
                egui::Align2::LEFT_CENTER,
                label,
                control(size),
                tone_ink(),
            );
            x += width(label, size) + size * spacing;
        }
    }
}
