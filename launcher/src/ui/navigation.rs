//! Use last pass's actual layout, including scrolled-off controls. Decorations
//! such as a tile's overlaid pointer menu are deliberately not extra stops.
use egui::{Context, Id, Key, Rect, Response, Vec2};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(super) enum Role {
    Title(usize),
    Menu,
    Header,
    Footer(usize),
    Button,
    LicenseRow,
    LicenseReader,
    Field(bool),
    Key,
    Toggle,
    Slider,
    Tab(bool),
    Option,
}

#[derive(Clone, Copy)]
struct Stop {
    id: Id,
    rect: Rect,
    role: Role,
    layer: egui::LayerId,
}

fn stops() -> Id {
    Id::unique("launcher-navigation")
}

pub trait Navigate: Sized {
    fn nav(self) -> Self;
}
impl Navigate for Response {
    fn nav(self) -> Self {
        self.register(Role::Button);
        self
    }
}

pub(super) trait Register: Sized {
    fn nav_field(self, label: &str, value: &mut String) -> Self;
    fn option(self, ui: &mut egui::Ui) -> bool;
    fn register(&self, role: Role);
}
impl Register for Response {
    fn nav_field(mut self, label: &str, value: &mut String) -> Self {
        self.register(Role::Field(!value.is_empty()));
        super::keyboard::field(&mut self, label, value);
        self
    }
    fn option(self, ui: &mut egui::Ui) -> bool {
        self.register(Role::Option);
        if self.clicked() {
            ui.close();
            true
        } else {
            false
        }
    }
    fn register(&self, role: Role) {
        if !self.enabled() {
            return;
        }
        self.ctx.data_mut(|d| {
            d.get_temp_mut_or_default::<Vec<Stop>>(stops()).push(Stop {
                id: self.id,
                rect: self.rect,
                layer: self.layer_id,
                role,
            })
        });
        let focused = if role == Role::LicenseRow {
            self.ctx.memory(|m| m.has_focus(self.id))
                && self
                    .ctx
                    .input(|i| i.key_pressed(Key::ArrowUp) || i.key_pressed(Key::ArrowDown))
        } else {
            self.has_focus()
        };
        if focused && !self.interact_rect.contains_rect(self.rect) {
            self.scroll_to_me_animation(
                Some(egui::Align::Center),
                egui::style::ScrollAnimation::none(),
            );
        }
    }
}

fn distance(from: Rect, to: Rect, dir: Vec2) -> Option<f32> {
    let delta = to.center() - from.center();
    let along = delta.dot(dir);
    let cross = delta.dot(dir.rot90()).abs();
    let overlaps = if dir.x != 0. {
        from.y_range().intersects(to.y_range())
    } else {
        from.x_range().intersects(to.x_range())
    };
    (along >= 3. && (dir.y != 0. || overlaps)).then_some(
        along
            + if overlaps {
                cross * 0.25
            } else {
                80. + cross * 2.8
            },
    )
}

#[derive(Clone, Default)]
struct State {
    active: bool,
    pad: Option<super::gamepad::Family>,
    hint: Option<super::hints::Bar>,
    tab: bool,
    selected: usize,
    parent: Option<Id>,
    restore: Option<Id>,
    row_order: bool,
    document_can_scroll_up: bool,
}

pub(super) fn active(ctx: &Context) -> bool {
    ctx.data(|d| d.get_temp::<State>(stops()).is_some_and(|s| s.active))
}

pub(super) fn pad_active(ctx: &Context) -> bool {
    ctx.data(|d| {
        d.get_temp::<State>(stops())
            .is_some_and(|s| s.pad.is_some())
    })
}

pub(super) fn gamepad(ctx: &Context, pad: super::gamepad::Family) {
    ctx.data_mut(|d| {
        let state = d.get_temp_mut_or_default::<State>(stops());
        state.pad = Some(pad);
        state.active = true;
    });
}

pub(super) fn footer(ui: &egui::Ui, viewport: &mut Rect, library: bool, activity: bool) {
    let layer = ui.layer_id();
    ui.ctx().data_mut(|d| {
        let state = d.get_temp_mut_or_default::<State>(stops());
        state.hint = state
            .active
            .then(|| super::hints::Bar::reserve(viewport, layer, state.pad, library, activity));
    });
}

pub(super) fn restore(ctx: &Context, id: Id) {
    ctx.data_mut(|d| d.get_temp_mut_or_default::<State>(stops()).restore = Some(id));
}

/// In a vertical list with right-aligned controls, Up and Down change rows.
/// Left and Right still follow the physical buttons on the selected row.
pub(super) fn rows(ctx: &Context) {
    ctx.data_mut(|d| d.get_temp_mut_or_default::<State>(stops()).row_order = true);
}

pub(super) fn document_scroll(ctx: &Context, can_scroll_up: bool) {
    ctx.data_mut(|d| {
        d.get_temp_mut_or_default::<State>(stops())
            .document_can_scroll_up = can_scroll_up
    });
}

pub(super) fn focus_tab(ctx: &Context) {
    ctx.data_mut(|d| d.get_temp_mut_or_default::<State>(stops()).tab = true);
}

fn default_stop(list: &[Stop], selected: usize) -> Option<&Stop> {
    list.iter()
        .find(|s| s.role == Role::Title(selected))
        .or_else(|| {
            list.iter().find(|s| {
                matches!(
                    s.role,
                    Role::Button
                        | Role::LicenseRow
                        | Role::LicenseReader
                        | Role::Toggle
                        | Role::Field(_)
                        | Role::Slider
                        | Role::Option
                )
            })
        })
        .or_else(|| {
            list.iter()
                .find(|s| matches!(s.role, Role::Tab(true) | Role::Footer(_)))
        })
        .or_else(|| list.first())
}

pub(super) fn install(ctx: &Context) {
    ctx.on_end_pass(
        "launcher navigation",
        std::sync::Arc::new(|ctx| {
            let focus = ctx.memory(|m| m.focused());
            let (target, ring, hint) = ctx.data_mut(|d| {
                let mut state = d.remove_temp::<State>(stops()).unwrap_or_default();
                let list = d.get_temp_mut_or_default::<Vec<Stop>>(stops());
                if let Some(top) = list.iter().max_by_key(|s| s.layer.order).map(|s| s.layer) {
                    list.retain(|s| s.layer == top);
                }
                if list.iter().any(|s| s.role == Role::Menu) {
                    list.retain(|s| s.role == Role::Menu);
                }
                let mut target = focus;
                if state.active {
                    if list.iter().any(|s| s.role == Role::Option) {
                        if state.parent.is_none() {
                            state.parent = focus;
                        }
                    } else if let Some(parent) = state.parent.take() {
                        target = Some(parent);
                    }
                    if state.tab {
                        target = list
                            .iter()
                            .find(|s| s.role == Role::Tab(true))
                            .map(|s| s.id);
                        state.tab = false;
                    }
                    if !list.iter().any(|s| Some(s.id) == target) {
                        target = default_stop(list, state.selected).map(|s| s.id);
                    }
                }
                if let Some(id) = state.restore {
                    if list.iter().any(|s| s.role == Role::Key) {
                        list.clear();
                    } else {
                        if list.iter().any(|s| s.id == id) {
                            target = Some(id);
                        }
                        state.restore = None;
                    }
                }
                let ring = state
                    .active
                    .then(|| list.iter().find(|s| Some(s.id) == target).copied())
                    .flatten();
                let hint = state.hint.take();
                d.insert_temp(stops(), state);
                (target, ring, hint)
            });
            // The controller has its own on-screen keyboard. Moving its ring
            // across a text field must not ask Android to raise the IME.
            let pad = pad_active(ctx);
            if pad {
                ctx.output_mut(|output| output.ime = None);
            }
            if let Some(stop) = ring {
                if let Some(bar) = hint {
                    bar.paint(ctx, stop.role, stop.layer);
                }
                if matches!(stop.role, Role::LicenseRow | Role::LicenseReader) {
                    if let Some(id) = target.filter(|_| target != focus) {
                        ctx.memory_mut(|m| m.request_focus(id));
                        ctx.request_repaint();
                    }
                    return;
                }
                let (offset, width) = if matches!(stop.role, Role::Title(_)) {
                    (0., 4.)
                } else {
                    (2., 3.)
                };
                let painter = ctx.layer_painter(stop.layer);
                if pad && !matches!(stop.role, Role::Title(_)) {
                    // Builder 30 pairs the accent outline with a six-point soft spread.
                    painter.rect_stroke(
                        stop.rect,
                        8,
                        egui::Stroke::new(6., super::tone_soft()),
                        egui::StrokeKind::Outside,
                    );
                }
                painter.rect_stroke(
                    stop.rect.expand(offset),
                    8,
                    egui::Stroke::new(width, super::tone_accent()),
                    egui::StrokeKind::Outside,
                );
            }
            if let Some(id) = target.filter(|_| target != focus) {
                ctx.memory_mut(|m| m.request_focus(id));
                ctx.request_repaint();
            }
        }),
    );
}

pub(super) fn begin(ctx: &Context, selected: usize) -> Option<Role> {
    let list = ctx
        .data_mut(|d| d.remove_temp::<Vec<Stop>>(stops()))
        .unwrap_or_default();
    if ctx.current_pass_index() != 0 {
        return None;
    }
    let (pointer, keys) = ctx.input(|i| {
        (
            i.pointer.any_pressed(),
            i.events
                .iter()
                .any(|e| matches!(e, egui::Event::Key { pressed: true, .. })),
        )
    });
    let keyboard = ctx.input(|i| {
        i.events.iter().any(|e| {
            matches!(
                e,
                egui::Event::Key {
                    pressed: true,
                    physical_key: Some(_),
                    ..
                }
            )
        })
    });
    let (active, pad, rows, document_can_scroll_up) = ctx.data_mut(|d| {
        let state = d.get_temp_mut_or_default::<State>(stops());
        if keyboard || pointer {
            state.pad = None;
        }
        state.selected = selected;
        if pointer {
            state.active = false;
        } else if keys {
            state.active = true;
        }
        (
            state.active,
            state.pad.is_some(),
            std::mem::take(&mut state.row_order),
            state.document_can_scroll_up,
        )
    });
    if !active {
        return None;
    }
    let focus = ctx.memory(|m| m.focused());
    let start = list
        .iter()
        .find(|s| Some(s.id) == focus)
        .or_else(|| default_stop(&list, selected))?;
    let dir = ctx.input(|i| {
        [
            (Key::ArrowLeft, Vec2::LEFT),
            (Key::ArrowRight, Vec2::RIGHT),
            (Key::ArrowUp, Vec2::UP),
            (Key::ArrowDown, Vec2::DOWN),
        ]
        .into_iter()
        .find(|(k, _)| i.key_pressed(*k) && !i.modifiers.any())
        .map(|(_, d)| d)
    });
    let dir = if start.role == Role::LicenseReader
        && (dir == Some(Vec2::DOWN) || (document_can_scroll_up && dir == Some(Vec2::UP)))
    {
        None
    } else if start.role == Role::Slider
        && ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, Key::Enter))
    {
        Some(Vec2::DOWN)
    } else {
        dir
    };
    let mut target = start;
    if let Some(dir) = dir {
        ctx.memory_mut(|m| m.move_focus(egui::FocusDirection::None));
        let adjusts = start.role == Role::Slider || (!pad && start.role == Role::Field(true));
        if dir.x == 0. || !adjusts {
            target = list
                .iter()
                .filter_map(|s| {
                    let cost = if rows && dir.y != 0. {
                        let dy = (s.rect.center().y - start.rect.center().y) * dir.y;
                        if dy < 3. {
                            return None;
                        }
                        dy + s.rect.left() * 0.001
                    } else {
                        distance(start.rect, s.rect, dir)?
                    };
                    let edge = if dir.y != 0.
                        && matches!(s.role, Role::Header | Role::Footer(_))
                        && s.role != start.role
                    {
                        10000.
                    } else {
                        0.
                    };
                    Some((s, cost + edge))
                })
                .min_by(|a, b| a.1.total_cmp(&b.1))
                .map_or(start, |x| x.0);
        }
    }
    if Some(target.id) != focus && !ctx.input(|i| i.key_pressed(Key::Escape)) {
        ctx.memory_mut(|m| m.request_focus(target.id));
    }
    if matches!(target.role, Role::Field(_))
        && pad
        && ctx.input_mut(|i| i.consume_key(egui::Modifiers::NONE, Key::Enter))
    {
        super::keyboard::open(ctx, target.id);
    }
    Some(target.role)
}
#[cfg(test)]
pub(super) fn focused_role(ctx: &Context) -> Option<Role> {
    let id = ctx.memory(|m| m.focused())?;
    ctx.data(|d| {
        d.get_temp::<Vec<Stop>>(stops())?
            .iter()
            .find(|s| s.id == id)
            .map(|s| s.role)
    })
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn arrows_leave_search_for_view_picker_and_enter_selects_it() {
        use crate::{Entry, LibrarySource, LibraryView};
        struct Library;
        impl LibrarySource for Library {
            fn entries(&self) -> Vec<Entry> {
                vec![Entry {
                    id: "one".into(),
                    title: "One".into(),
                    detail: String::new(),
                }]
            }
        }
        for width in [390., 1280.] {
            let ctx = Context::default();
            let mut launcher = crate::Launcher::default();
            let mut queue = crate::Recorder::default();
            for key in [
                None,
                Some(Key::ArrowUp),
                Some(Key::ArrowRight),
                Some(Key::Enter),
            ] {
                let events = key
                    .into_iter()
                    .map(|key| egui::Event::Key {
                        key,
                        physical_key: Some(key),
                        pressed: true,
                        repeat: false,
                        modifiers: Default::default(),
                    })
                    .collect();
                let _ = crate::test_frame(
                    &ctx,
                    egui::RawInput {
                        events,
                        screen_rect: Some(Rect::from_min_size(
                            egui::Pos2::ZERO,
                            Vec2::new(width, 800.),
                        )),
                        ..Default::default()
                    },
                    |ui| launcher.show(ui, &Library, &mut queue),
                );
            }
            assert_eq!(launcher.view, LibraryView::List);
            assert!(queue.0.is_empty());
        }
    }

    #[test]
    fn focus_ring_follows_the_active_control_and_hides_on_pointer_down() {
        let ctx = Context::default();
        let mut launcher = super::super::Launcher::default();
        let mut draw = |events| {
            crate::test_frame(
                &ctx,
                egui::RawInput {
                    events,
                    screen_rect: Some(Rect::from_min_size(egui::Pos2::ZERO, Vec2::new(390., 844.))),
                    ..Default::default()
                },
                |ui| launcher.show(ui, &(), &mut crate::Recorder::default()),
            )
        };
        let rings = |out: egui::FullOutput| {
            out.shapes
                .into_iter()
                .filter_map(|s| match s.shape {
                    egui::Shape::Rect(r)
                        if r.stroke == egui::Stroke::new(3., super::super::tone_accent()) =>
                    {
                        Some(r.rect)
                    }
                    _ => None,
                })
                .collect::<Vec<_>>()
        };
        assert!(rings(draw(vec![])).is_empty());
        draw(vec![egui::Event::Key {
            key: Key::F2,
            physical_key: Some(Key::F2),
            pressed: true,
            modifiers: Default::default(),
            repeat: false,
        }]);
        let focused = rings(draw(vec![]));
        let id = ctx.memory(|m| m.focused()).unwrap();
        assert_eq!(focused, [ctx.read_response(id).unwrap().rect.expand(2.)]);
        let pointer = egui::Event::PointerButton {
            pos: egui::pos2(1., 1.),
            button: egui::PointerButton::Primary,
            pressed: true,
            modifiers: Default::default(),
        };
        assert!(rings(draw(vec![pointer])).is_empty());
    }
}
