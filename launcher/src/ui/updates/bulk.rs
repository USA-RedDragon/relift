use super::*;
use egui::{pos2, vec2, Rect, Stroke, StrokeKind};

pub(in crate::ui) struct Review {
    rows: Vec<Row>,
    errors: Vec<String>,
}

struct Row {
    id: String,
    title: String,
    project: PathBuf,
    change: RuntimeChange,
    selected: bool,
}

impl Launcher {
    pub(in crate::ui) fn runtime_update_notice(
        &mut self,
        ui: &mut egui::Ui,
        queue: &dyn QueueSink,
    ) -> bool {
        let restore_focus = std::mem::take(&mut self.updates.restore_bulk_focus);
        if crate::platform::profile::CURRENT.plain_review
            || self.relift.is_none()
            || !self
                .updates
                .changes
                .values()
                .any(|scan| scan.runtime.is_some())
        {
            return false;
        }
        let jobs = queue.jobs();
        let rows = self.updates.runtime_changes(&self.components, &jobs);
        let count = rows.count();
        if count == 0 {
            return false;
        }
        let label = if count == 1 {
            "1 game has a runtime update".into()
        } else {
            format!("{count} games have a runtime update")
        };
        let phone = ui.available_width() < NARROW_WIDTH;
        let width = ui.available_width();
        let button_width = 133.;
        let galley = ui.painter().layout(
            label,
            bold(if phone { 14. } else { 15. }),
            tone_ink(),
            (width - button_width - 10.).max(1.),
        );
        let body_height = galley.size().y.max(44.);
        let (_, rect) = ui.allocate_space(vec2(width, body_height + 21.));
        let button = Rect::from_min_size(
            pos2(
                rect.right() - button_width,
                rect.top() + 8. + (body_height - 44.) / 2.,
            ),
            vec2(button_width, 44.),
        );
        ui.painter().galley(
            pos2(rect.left(), button.center().y - galley.size().y / 2.),
            galley,
            tone_ink(),
        );
        ui.painter()
            .hline(rect.x_range(), rect.bottom(), Stroke::new(1., tone_line()));
        let response = ui
            .interact(
                button,
                ui.make_persistent_id("review-runtime-updates"),
                Sense::click(),
            )
            .nav();
        response.widget_info(|| {
            egui::WidgetInfo::labeled(egui::WidgetType::Button, true, "Review updates")
        });
        ui.painter().rect_stroke(
            button,
            8,
            Stroke::new(
                1.,
                if response.hovered() {
                    tone_accent()
                } else {
                    tone_line()
                },
            ),
            StrokeKind::Inside,
        );
        ui.painter().text(
            button.center(),
            egui::Align2::CENTER_CENTER,
            "Review updates",
            control(15.),
            tone_ink(),
        );
        ui.add_space(12.);
        if restore_focus {
            navigation::restore(ui.ctx(), response.id);
        }
        if response.clicked() {
            self.expanded = None;
            let rows = self
                .updates
                .runtime_changes(&self.components, &jobs)
                .map(|(id, title, project, change)| Row {
                    id: id.to_owned(),
                    title: title.to_owned(),
                    project: project.to_owned(),
                    change: change.clone(),
                    selected: true,
                })
                .collect();
            self.updates.bulk = Some(Review {
                rows,
                errors: Vec::new(),
            });
            return true;
        }
        false
    }

    pub(in crate::ui) fn close_runtime_review(&mut self, ctx: &Context) {
        self.updates.bulk = None;
        self.updates.restore_bulk_focus = true;
        ctx.request_repaint();
    }

    pub(in crate::ui) fn runtime_update_review(
        &mut self,
        ui: &mut egui::Ui,
        body: Rect,
        queue: &mut dyn QueueSink,
    ) {
        let Some(mut review) = self.updates.bulk.take() else {
            return;
        };
        let jobs = queue.jobs();
        let available: BTreeMap<_, _> = self
            .updates
            .runtime_changes(&self.components, &jobs)
            .map(|(id, title, project, change)| (id, (title, project, change)))
            .collect();
        review.rows.retain(|row| {
            available.get(row.id.as_str())
                == Some(&(&*row.title, row.project.as_path(), &row.change))
        });
        let (cancel, submit) = review.show(ui, body, &self.components);
        if cancel {
            self.close_runtime_review(ui.ctx());
            return;
        }
        if let Some(cli) = self.relift.as_ref().filter(|_| submit) {
            review.errors.clear();
            review.rows.retain(|row| {
                if !row.selected {
                    return true;
                }
                let result = self
                    .updates
                    .scanned(&row.id)
                    .ok_or_else(|| "Review rebuild".to_owned())
                    .and_then(|scan| {
                        source_view::SourceView::runtime_update_request(
                            cli,
                            &row.project,
                            &row.title,
                            &row.change,
                            &scan.originals,
                            &self.components,
                        )
                    })
                    .and_then(|request| queue.submit(&request));
                match result {
                    Ok(_) => {
                        self.updates.pending.insert(row.id.clone());
                        false
                    }
                    Err(error) => {
                        review.errors.push(error);
                        true
                    }
                }
            });
            self.updates.next = None;
            if review.errors.is_empty() {
                self.queue_open = true;
                self.queue_view.open_tab(components_view::Tab::Queue);
                queue.send(QueueEvent::OpenQueue);
                ui.ctx().request_repaint();
                return;
            }
        }
        self.updates.bulk = Some(review);
    }
}

impl Review {
    fn show(&mut self, ui: &mut egui::Ui, body: Rect, manager: &crate::Manager) -> (bool, bool) {
        let phone = body.width() < NARROW_WIDTH;
        let width = (body.width() - 30.).min(1150.);
        let body = Rect::from_min_size(
            pos2(body.center().x - width / 2., body.top() + 14.),
            vec2(width, body.height() - 14.),
        );
        navigation::rows(ui.ctx());
        ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
            egui::ScrollArea::vertical().id_salt("bulk-runtime").auto_shrink([false, false]).show(ui, |ui| {
                ui.spacing_mut().item_spacing = vec2(8., 0.);
                let width = ui.available_width();
                ui.spacing_mut().button_padding.x = if phone { 8. } else { 13. };
                ui.label(layout("Review runtime updates".into(), bold(if phone { 18. } else { 26. }), tone_ink(), width, if phone { 23. } else { 34. }));
                let mut groups = Vec::new();
                for row in &mut self.rows {
                    let key = (row.change.guest.clone(), row.change.to.clone());
                    if let Some((_, rows)) = groups.iter_mut().find(|(group, _)| *group == key) {
                        Vec::push(rows, row);
                    } else {
                        groups.push((key, vec![row]));
                    }
                }
                let mut first = true;
                for ((guest, version), rows) in groups {
                    if !first { ui.add_space(14.); }
                    first = false;
                    let runtime = manager.runtime_for(&guest, manager.host(), &rows[0].title);
                    let name = runtime.as_ref().map(|r| r.title.split(" · ").next().unwrap_or(&r.title))
                        .map_or_else(|| crate::releases::guest_label(&guest), str::to_owned);
                    let runtime = if name.ends_with(" runtime") { name } else { format!("{name} runtime") };
                    ui.label(layout(format!("{runtime} · {version} installed. Pinned games stay on their selected version."), egui::FontId::proportional(15.), tone_mut(), width, 22.));
                    ui.add_space(19.);
                    for row in rows { row.show(ui, phone); }
                }
                for error in &self.errors { ui.colored_label(source_view::tone_error(), error); }
                ui.horizontal(|ui| {
                    let font = control(if phone { 13. } else { 15. });
                    let cancel = ui.add_sized([if phone { 57. } else { 73. }, 44.], egui::Button::new(RichText::new("Cancel").font(font.clone()))).nav().clicked();
                    let submit = ui.with_layout(egui::Layout::right_to_left(Align::Center), |ui| {
                        ui.add_enabled_ui(self.rows.iter().any(|row| row.selected), |ui| {
                            ui.add_sized([if phone { 109. } else { 133. }, 44.], egui::Button::new(RichText::new("Queue selected").font(font).color(tone_paper())).fill(tone_accent())).nav().clicked()
                        }).inner
                    }).inner;
                    (cancel, submit)
                }).inner
            }).inner
        }).inner
    }
}

fn layout(
    text: String,
    font: egui::FontId,
    color: Color32,
    width: f32,
    height: f32,
) -> egui::text::LayoutJob {
    let mut job = egui::text::LayoutJob::simple(text, font, color, width);
    job.sections[0].format.line_height = Some(height);
    job
}

impl Row {
    fn show(&mut self, ui: &mut egui::Ui, phone: bool) {
        let label = format!(
            "{} · {} to {}",
            self.title,
            self.change.from.as_deref().unwrap_or("built-in"),
            self.change.to
        );
        let width = ui.available_width();
        let font = control(if phone { 15. } else { 16. });
        let overflow = ui
            .painter()
            .layout_no_wrap(label.clone(), font.clone(), tone_ink())
            .size()
            .x
            > width - 30.;
        let galley = ui.painter().layout_job(layout(
            label.clone(),
            font,
            tone_ink(),
            if overflow { width } else { width - 30. },
            22.,
        ));
        let height = if overflow { 86. + galley.size().y } else { 75. };
        let (_, rect) = ui.allocate_space(vec2(width, height));
        let response = ui.interact(rect, ui.make_persistent_id(&self.id), Sense::click());
        response.register(Role::Toggle);
        self.selected ^= response.clicked();
        response.widget_info(|| {
            egui::WidgetInfo::selected(egui::WidgetType::Checkbox, true, self.selected, &label)
        });
        let painter = ui.painter();
        let mark =
            Rect::from_center_size(pos2(rect.left() + 10.5, rect.top() + 37.5), vec2(13., 13.));
        if self.selected {
            painter.rect_filled(mark, 2, tone_accent());
            let start = mark.left_top();
            painter.add(egui::Shape::line(
                vec![
                    start + vec2(3., 7.),
                    start + vec2(5.5, 9.),
                    start + vec2(10., 4.),
                ],
                Stroke::new(1.6, tone_paper()),
            ));
        } else {
            painter.rect_stroke(mark, 2, Stroke::new(1., tone_mut()), StrokeKind::Inside);
        }
        let pos = if overflow {
            pos2(rect.left(), rect.top() + 75.)
        } else {
            pos2(rect.left() + 30., rect.center().y - galley.size().y / 2.)
        };
        painter.galley(pos, galley, tone_ink());
        painter.hline(rect.x_range(), rect.bottom(), Stroke::new(1., tone_line()));
    }
}
