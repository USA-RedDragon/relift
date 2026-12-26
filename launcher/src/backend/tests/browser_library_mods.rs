use super::*;

#[test]
fn gb_save_after_ack() {
    exercise("gb", Edit::Switches);
}

#[test]
fn ds_save_after_ack() {
    exercise("nds", Edit::Switches);
}

#[test]
fn unchanged_does_not_republish_the_program() {
    exercise("gb", Edit::Unchanged);
}

#[test]
fn desktop_order_waits_for_publish_before_reopening_the_same_entry() {
    exercise("gb", Edit::Order);
}

#[test]
fn order_and_switches_retry_as_one_edit() {
    exercise("nds", Edit::Combined);
}

#[test]
fn phone_order_uses_the_row_menu_and_discards_the_draft() {
    exercise("nds", Edit::Phone);
}

enum Edit {
    Unchanged,
    Switches,
    Order,
    Combined,
    Phone,
}

fn exercise(guest: &str, edit: Edit) {
    use crate::platform::{BuildKind, DurableFiles};
    use egui::{Context, Event, Key};

    let reorder = matches!(edit, Edit::Order | Edit::Combined | Edit::Phone);
    let change = matches!(edit, Edit::Switches | Edit::Combined);
    let mut recipe = String::from(
        "[[mods.bundled]]\nname='speed'\nlabel='Fast'\ndefault=true\n\
             [[mods.bundled]]\nname='turbo'\nlabel='Turbo'\nmod='speed'\nhidden=true\n\
             [settings.'mod.tuning']\ntype='int'\nlabel='Tuning'\nmin=1\nmax=99\nmod='speed'\n",
    );
    if reorder {
        recipe.push_str("[[mods.bundled]]\nname='colour'\nlabel='Colour'\n");
    }
    if change && !reorder {
        recipe.push_str("[[mods.bundled]]\nname='boost'\nlabel='Boost'\nmod='speed'\n");
    }
    let (mut backend, id, mem) = saved_browser_build(
        guest,
        BuildKind::Game,
        &recipe,
        Some(r#"{"mod.tuning":42}"#),
    );
    let store = Arc::new(Delayed::default());
    let files = Arc::new(DurableFiles::new(
        (*mem).clone(),
        store.clone(),
        ["library"],
    ));
    let builder = Arc::new(Scripted(Mutex::default()));
    backend.use_builder(builder.clone(), files.clone());
    let lib = backend.entries_snapshot();
    assert!(lib.project(&id).is_none());
    assert!(lib.build_info(&id).is_none());
    let mut launcher = crate::Launcher::default();
    launcher.set_services(crate::platform::Services {
        files,
        builder: Some(builder),
        ..Default::default()
    });
    let ctx = Context::default();
    let size = std::cell::Cell::new(egui::vec2(960., 680.));
    let arrow_stems = std::cell::Cell::new(0);
    let mut draw = |events: Vec<Event>| {
        let raw = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, size.get())),
            events,
            ..Default::default()
        };
        let frame = crate::test_frame(&ctx, raw, |ui| launcher.show(ui, &lib, &mut backend));
        arrow_stems.set(frame.shapes.iter().filter(|s| matches!(s.shape,
            egui::Shape::LineSegment { points: [a, b], .. } if a.x == b.x && (a.y-b.y).abs() == 8.
        )).count());
        frame
            .shapes
            .into_iter()
            .filter_map(|s| match s.shape {
                egui::Shape::Text(t) => {
                    Some((t.galley.text().to_owned(), t.pos + t.galley.size() * 0.5))
                }
                _ => None,
            })
            .collect::<BTreeMap<_, _>>()
    };
    let click = |pos| {
        vec![
            Event::PointerMoved(pos),
            Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed: true,
                modifiers: Default::default(),
            },
            Event::PointerButton {
                pos,
                button: egui::PointerButton::Primary,
                pressed: false,
                modifiers: Default::default(),
            },
        ]
    };
    draw(vec![]);
    for key in [Key::X, Key::ArrowRight, Key::Enter] {
        draw(vec![Event::Key {
            key,
            physical_key: None,
            pressed: true,
            repeat: false,
            modifiers: Default::default(),
        }]);
    }
    let labels = draw(vec![]);
    assert!(labels.contains_key("Fast"), "{guest}: {labels:?}");
    let system = if guest == "gb" {
        "Game Boy"
    } else {
        "Nintendo DS"
    };
    assert!(
        labels.contains_key(&format!("Demo · {system}")),
        "{labels:?}"
    );
    assert!(!labels.contains_key("+ Import file"));
    if matches!(edit, Edit::Phone) {
        size.set(egui::vec2(390., 844.));
        draw(vec![]);
        let labels = draw(vec![]);
        assert!(!labels.contains_key("Move later"));
        let before = arrow_stems.get();
        draw(click(egui::pos2(356., labels["Fast"].y)));
        let menu = draw(vec![]);
        assert_eq!(arrow_stems.get(), before + 2);
        assert!(menu.contains_key("Move earlier"), "{menu:?}");
        assert!(menu["Import newer copy"].y > menu["Move later"].y);
        assert_eq!(menu["Import newer copy"].y, menu["Remove from project"].y);
        draw(click(menu["Move earlier"]));
        assert!(draw(vec![]).contains_key("Done"));
        draw(click(menu["Move later"]));
        let moved = draw(vec![]);
        assert!(moved["Colour"].y < moved["Fast"].y);
        assert!(moved.contains_key("Review rebuild"));
        draw(click(moved["Move later"]));
        let moved = draw(vec![]);
        assert!(moved.contains_key("Review rebuild"));
        draw(click(moved["Fast"]));
        draw(click(moved["Discard changes"]));
        let restored = draw(vec![]);
        assert!(restored["Colour"].y > restored["Fast"].y);
        assert!(restored.contains_key("Done"));
        assert!(restored.contains_key("1 enabled · First to last"));
        assert!(store.0.lock().unwrap().is_none());
        return;
    }
    if reorder {
        assert!(labels.contains_key("Load order"), "{labels:?}");
        let earlier = egui::pos2(821., labels["Fast"].y);
        let later = egui::pos2(861., labels["Fast"].y);
        draw(click(earlier));
        assert!(draw(vec![]).contains_key("Done"));
        draw(click(later));
        let moved = draw(vec![]);
        assert!(moved["Colour"].y < moved["Fast"].y, "{moved:?}");
        assert!(moved.contains_key("Review rebuild"));
        draw(click(earlier));
        assert!(draw(vec![]).contains_key("Review rebuild"));
        draw(click(later));
        assert!(draw(vec![]).contains_key("Done"));
        draw(click(later));
        let moved = draw(vec![]);
        if change {
            draw(click(moved["Fast"]));
        }
        assert!(store.0.lock().unwrap().is_none());
        draw(click(moved["Review rebuild"]));
        assert!(draw(vec![]).contains_key("Fast"));
        store.0.lock().unwrap().take().unwrap()(Err(io::Error::other("quota")));
        let failed = draw(vec![]);
        assert!(failed.contains_key("quota"));
        assert!(failed["Colour"].y < failed["Fast"].y);
        let saved = crate::web_library::saved_mods(mem.as_ref(), &id)
            .unwrap()
            .unwrap();
        assert_eq!(saved.desired_order, ["speed", "colour"]);
        assert_eq!(
            saved.options.as_deref(),
            Some(br#"{"mod.tuning":42}"#.as_slice())
        );
        draw(click(failed["Review rebuild"]));
        store.0.lock().unwrap().take().unwrap()(Ok(()));
        draw(vec![]);
        assert!(draw(vec![]).contains_key("Source"));
        assert_eq!(
            backend.events,
            vec![
                QueueEvent::Mods(id.clone()),
                QueueEvent::Rebuild(id.clone())
            ]
        );
        let mods = backend.browser_mods(&id).unwrap().unwrap();
        assert_eq!(mods.saved.desired_order, ["colour", "speed"]);
        assert_eq!(mods.saved.built_order, ["speed", "colour"]);
        assert_eq!(mods.rows().nth(1), Some(("mod.speed", "Fast", !change)));
        return;
    }
    if !change {
        draw(click(labels["Done"]));
        assert!(store.0.lock().unwrap().is_none(), "no edits to publish");
        assert!(!draw(vec![]).contains_key("Fast"));
        return;
    }
    draw(click(labels["Options ›"]));
    let options = draw(vec![]);
    assert!(!options.contains_key("Tuning"));
    assert!(!options.contains_key("Turbo"));
    draw(click(options["Boost"]));
    draw(click(options["Done"]));
    let labels = draw(vec![]);
    draw(click(labels["Fast"]));
    let labels = draw(vec![]);
    assert!(
        labels.contains_key("1 enabled · First to last"),
        "{labels:?}"
    );
    assert!(store.0.lock().unwrap().is_none());
    draw(click(labels["Apply at launch"]));
    assert!(draw(vec![]).contains_key("Fast"));
    assert_eq!(
        crate::web_library::open(mem.as_ref(), &id)
            .unwrap()
            .options
            .as_deref(),
        Some(br#"{"mod.tuning":42}"#.as_slice())
    );
    store.0.lock().unwrap().take().unwrap()(Err(io::Error::other("quota")));
    let failed = draw(vec![]);
    assert!(failed.contains_key("quota"));
    assert!(failed.contains_key("1 enabled · First to last"));
    draw(click(failed["Apply at launch"]));
    store.0.lock().unwrap().take().unwrap()(Ok(()));
    draw(vec![]);
    assert!(!draw(vec![]).contains_key("Fast"));
    assert_eq!(backend.events, vec![QueueEvent::Mods(id.clone())]);
    let mods = backend.browser_mods(&id).unwrap().unwrap();
    assert_eq!(mods.rows().next(), Some(("mod.speed", "Fast", false)));
    assert_eq!(
        serde_json::from_slice::<serde_json::Value>(&mods.saved.options.unwrap()).unwrap(),
        serde_json::json!({"mod.speed":false,"mod.boost":true,"mod.tuning":42})
    );
}
