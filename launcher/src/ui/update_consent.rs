use super::{
    bold, control, tone_accent, tone_ink, tone_line, tone_mut, tone_paper, tone_soft, DARK,
};
use egui::{
    pos2, vec2, Align2, Color32, Context, Event, FocusDirection, FontId, Id, Key, Painter, Pos2,
    Rect, Sense, Stroke, StrokeKind, WidgetInfo, WidgetType,
};

const TITLE: &str = "Check for launcher updates?";
const EXPLANATION: &str = "Allow relift to check GitHub for launcher updates automatically? This won’t download or install anything.";
const SETTINGS: &str = "You can change this in App settings → Updates.";
const ARROW: char = '→';
const YES: &str = "Yes, check automatically";
const PHONE: f32 = 600.;
const BUTTON_HEIGHT: f32 = 44.;
const BUTTON_GAP: f32 = 8.;

pub(super) fn reserve_hints(view: &mut Rect) -> Rect {
    let bottom = view.bottom();
    view.max.y -= if view.width() <= PHONE { 36. } else { 43. };
    Rect::from_min_max(view.left_bottom(), pos2(view.right(), bottom))
}

pub(super) fn paint_hints(p: &Painter, area: Rect, action: &str, back: &str) {
    let phone = area.width() <= PHONE;
    let size = if phone { 12. } else { 14. };
    let gap = if phone { 8. } else { 14. };
    let badge = size * 1.65;
    let inset = size * 0.35;
    let captions = ["Move", action, back]
        .map(|label| p.layout_no_wrap(label.to_owned(), control(size), tone_ink()));
    let width = captions.iter().map(|g| g.size().x).sum::<f32>() + 3. * (badge + inset) + 2. * gap;
    let mut x = area.center().x - width / 2.;
    let y = area.center().y;
    p.rect_filled(area, 0, tone_paper());
    p.hline(area.x_range(), area.top(), Stroke::new(1., tone_line()));
    for (key, caption) in ["", "A", "B"].into_iter().zip(captions) {
        let center = pos2(x + badge / 2., y);
        p.circle_filled(center, badge / 2., tone_ink());
        if key.is_empty() {
            let r = size * 0.34;
            for offset in [vec2(r, 0.), vec2(0., r)] {
                p.line_segment(
                    [center - offset, center + offset],
                    Stroke::new(2.7, tone_paper()),
                );
            }
        } else {
            p.text(center, Align2::CENTER_CENTER, key, bold(size), tone_paper());
        }
        let advance = caption.size().x;
        let h = caption.size().y;
        p.galley(pos2(x + badge + inset, y - h / 2.), caption, tone_ink());
        x += badge + inset + advance + gap;
    }
}

fn choose(ctx: &Context, buttons: [Id; 2]) -> Option<bool> {
    let focused = ctx.memory(|m| m.focused());
    let mut yes = focused == Some(buttons[1]);
    let mut answer = None;
    ctx.input_mut(|input| {
        input.events.retain(|event| {
            let Event::Key {
                key,
                pressed: true,
                repeat,
                modifiers,
                ..
            } = event
            else {
                return true;
            };
            if modifiers.alt || modifiers.ctrl || modifiers.mac_cmd || modifiers.command {
                return true;
            }
            if answer.is_some() {
                return false;
            }
            match key {
                Key::ArrowRight | Key::ArrowDown if !modifiers.shift => yes = true,
                Key::ArrowLeft | Key::ArrowUp if !modifiers.shift => yes = false,
                Key::Tab => yes = !yes,
                Key::Enter | Key::Space | Key::A if !repeat => answer = Some(yes),
                Key::Escape | Key::B if !repeat => answer = Some(false),
                Key::Enter | Key::Space | Key::A | Key::Escape | Key::B => {}
                _ => return true,
            }
            false
        });
    });
    let target = buttons[usize::from(yes)];
    ctx.memory_mut(|m| {
        m.move_focus(FocusDirection::None);
        if focused != Some(target) {
            m.request_focus(target);
        }
    });
    answer
}

fn settings_help(p: &Painter, width: f32) -> std::sync::Arc<egui::Galley> {
    let mut job = egui::text::LayoutJob::default();
    job.wrap.max_width = width;
    let format = egui::TextFormat {
        font_id: FontId::proportional(13.),
        line_height: Some(19.2),
        color: tone_mut(),
        ..Default::default()
    };
    let (before, after) = SETTINGS.split_once(ARROW).expect("settings help arrow");
    job.append(before, 0., format.clone());
    job.append(
        ARROW.encode_utf8(&mut [0; 4]),
        0.,
        egui::TextFormat {
            color: Color32::TRANSPARENT,
            ..format.clone()
        },
    );
    job.append(after, 0., format);
    p.layout_job(job)
}

fn paint_settings_arrow(p: &Painter, pos: Pos2, help: &egui::Galley) {
    if let Some((row, glyph)) = help.rows.iter().find_map(|row| {
        row.glyphs
            .iter()
            .find(|glyph| glyph.chr == ARROW)
            .map(|glyph| (row, glyph))
    }) {
        let baseline = pos + row.pos.to_vec2() + glyph.pos.to_vec2();
        let width = glyph.advance_width;
        let center = baseline + vec2(width / 2., -4.);
        let half = (width / 2. - 0.5).clamp(0., 4.5);
        let right = center + vec2(half, 0.);
        let head = half.min(2.5);
        let pen = Stroke::new(1., tone_mut());
        p.line_segment([center - vec2(half, 0.), right], pen);
        p.line_segment([right - vec2(head, head), right], pen);
        p.line_segment([right - vec2(head, -head), right], pen);
    }
}

pub(super) fn show(ctx: &Context, save_failed: bool) -> Option<bool> {
    let mut body = ctx.content_rect();
    let footer = reserve_hints(&mut body);
    let phone = body.width() <= PHONE;
    let padding = if phone { 16. } else { 24. };
    let width = (body.width() - 28.).clamp(1., 510.);
    let id = Id::new("launcher-update-consent");
    let area = egui::Modal::default_area(id)
        .anchor(Align2::CENTER_CENTER, vec2(0., -footer.height() / 2.))
        .fade_in(false);
    egui::Modal::new(id)
        .area(area)
        .backdrop_color(Color32::from_black_alpha(153))
        .frame(egui::Frame::NONE)
        .show(ctx, |ui| {
            let p = ui.painter().clone();
            let text_width = (width - 2. * (padding + 1.)).max(1.);
            let text = |value: &str, font: FontId, color: Color32, line_height| {
                let mut job =
                    egui::text::LayoutJob::simple(value.to_owned(), font, color, text_width);
                job.sections[0].format.line_height = Some(line_height);
                p.layout_job(job)
            };
            let title = text(TITLE, bold(18.), tone_ink(), 21.6);
            let copy = text(EXPLANATION, FontId::proportional(15.), tone_mut(), 22.2);
            let help = settings_help(&p, text_width);
            let lines = [(title, 10.), (copy, 12.)];
            let error = save_failed.then(|| {
                text(
                    "Couldn’t save your choice.",
                    FontId::proportional(13.),
                    tone_mut(),
                    19.2,
                )
            });
            let captions = ["No", YES]
                .map(|label| p.layout_no_wrap(label.to_owned(), control(15.), tone_ink()));
            let widths = captions
                .each_ref()
                .map(|g| (g.size().x + 28.).max(BUTTON_HEIGHT));
            let buttons_width = widths[0] + widths[1] + BUTTON_GAP;
            let stack = buttons_width > text_width;
            let row_h = if stack {
                BUTTON_HEIGHT * 2. + BUTTON_GAP
            } else {
                BUTTON_HEIGHT
            };
            let height = 2. * (padding + 1.)
                + row_h
                + help.size().y
                + 20.
                + lines.iter().map(|(g, gap)| g.size().y + gap).sum::<f32>()
                + error.as_ref().map_or(0., |g| g.size().y + 6.);
            let (card, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
            p.rect(
                card,
                12,
                tone_paper(),
                Stroke::new(1., tone_line()),
                StrokeKind::Inside,
            );
            let content = card.shrink(padding + 1.);
            let mut y = content.top();
            for (galley, gap) in lines {
                let h = galley.size().y;
                p.galley(pos2(content.left(), y), galley, tone_ink());
                y += h + gap;
            }
            let help_pos = pos2(content.left(), y);
            let help_rect = Rect::from_min_size(help_pos, help.size());
            ui.interact(help_rect, id.with("help"), Sense::hover())
                .widget_info(|| WidgetInfo::labeled(WidgetType::Label, true, SETTINGS));
            paint_settings_arrow(&p, help_pos, &help);
            y += help.size().y + 20.;
            p.galley(help_pos, help, tone_mut());
            if let Some(error) = error {
                let h = error.size().y;
                p.galley(pos2(content.left(), y - 8.), error, tone_mut());
                y += h + 6.;
            }
            let ids = [id.with("no"), id.with("yes")];
            let mut answer = ui.is_visible().then(|| choose(ctx, ids)).flatten();
            for (index, (label, galley)) in ["No", YES].into_iter().zip(captions).enumerate() {
                let primary = index == 0;
                let right = content.right()
                    - if primary && !stack {
                        widths[1] + BUTTON_GAP
                    } else {
                        0.
                    };
                let w = widths[index].min(text_width);
                let top = y + if index == 1 && stack {
                    BUTTON_HEIGHT + BUTTON_GAP
                } else {
                    0.
                };
                let rect = Rect::from_min_size(pos2(right - w, top), vec2(w, BUTTON_HEIGHT));
                let response = ui
                    .interact(rect, ids[index], Sense::click())
                    .on_hover_cursor(egui::CursorIcon::PointingHand);
                response.widget_info(|| WidgetInfo::labeled(WidgetType::Button, true, label));
                let outline = if primary {
                    Stroke::NONE
                } else {
                    Stroke::new(
                        1.,
                        if response.hovered() {
                            tone_accent()
                        } else {
                            tone_line()
                        },
                    )
                };
                p.rect(
                    rect,
                    8,
                    if primary { tone_accent() } else { tone_paper() },
                    outline,
                    StrokeKind::Inside,
                );
                let color = if !primary {
                    tone_ink()
                } else if DARK.get() {
                    Color32::from_rgb(16, 19, 26)
                } else {
                    Color32::WHITE
                };
                p.galley_with_override_text_color(
                    rect.center() - galley.size() / 2.,
                    galley,
                    color,
                );
                if ctx.memory(|m| m.has_focus(ids[index])) {
                    p.rect_stroke(rect, 8, Stroke::new(6., tone_soft()), StrokeKind::Outside);
                    p.rect_stroke(
                        rect.expand(2.),
                        8,
                        Stroke::new(3., tone_accent()),
                        StrokeKind::Outside,
                    );
                }
                if answer.is_none() && response.clicked() {
                    answer = Some(!primary);
                }
            }
            paint_hints(&p, footer, "Select", "No");
            answer
        })
        .inner
}

#[cfg(test)]
mod tests;
