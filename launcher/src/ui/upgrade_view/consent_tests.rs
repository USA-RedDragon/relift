use super::*;
use egui::{pos2, vec2, Event, FullOutput, PointerButton, Pos2, RawInput, Rect, Shape};
use std::{
    io::{BufRead, BufReader, Write},
    net::{TcpListener, TcpStream},
    path::Path,
    time::Duration,
};
use web_time::Instant;

struct Index(TcpListener);

impl Index {
    fn new() -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        listener.set_nonblocking(true).unwrap();
        Self(listener)
    }

    fn url(&self) -> String {
        format!("http://{}/releases", self.0.local_addr().unwrap())
    }

    fn accept(&self) -> Option<TcpStream> {
        match self.0.accept() {
            Ok((socket, _)) => {
                socket.set_nonblocking(false).unwrap();
                Some(socket)
            }
            Err(err) if err.kind() == std::io::ErrorKind::WouldBlock => None,
            Err(err) => panic!("{err}"),
        }
    }

    fn read_request(&self) {
        let deadline = Instant::now() + Duration::from_secs(4);
        let socket = loop {
            if let Some(socket) = self.accept() {
                break socket;
            }
            assert!(Instant::now() < deadline, "No launcher release request");
            std::thread::yield_now();
        };
        self.respond(socket);
    }

    fn respond(&self, mut socket: TcpStream) {
        socket
            .set_read_timeout(Some(Duration::from_secs(4)))
            .unwrap();
        let mut lines = BufReader::new(&socket).lines().map(Result::unwrap);
        assert_eq!(
            lines.next().unwrap(),
            "GET /releases?per_page=100&page=1 HTTP/1.1"
        );
        assert!(lines.any(|line| line.is_empty()));
        socket
            .write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n[]")
            .unwrap();
    }
}

fn launcher(root: &Path, index: &Index) -> Launcher {
    Launcher {
        check_updates: true,
        upgrade: Updates::new(root.to_owned(), Some(&index.url())),
        ..Launcher::default()
    }
}

fn finish(app: &mut Launcher, ctx: &egui::Context) {
    let deadline = Instant::now() + Duration::from_secs(4);
    while app.upgrade.checking() {
        app.check_releases(ctx, false);
        assert!(Instant::now() < deadline, "Launcher check did not finish");
        std::thread::yield_now();
    }
    assert_eq!(app.upgrade.status, "No newer releases found");
}

fn paint(app: &mut Launcher, ctx: &egui::Context, events: Vec<Event>) -> FullOutput {
    crate::test_frame(
        ctx,
        RawInput {
            screen_rect: Some(Rect::from_min_size(Pos2::ZERO, vec2(390., 720.))),
            events,
            ..Default::default()
        },
        |ui| app.release_settings(ui, true),
    )
}

fn label(output: &FullOutput, text: &str) -> Option<Pos2> {
    output.shapes.iter().find_map(|shape| match &shape.shape {
        Shape::Text(s) if s.galley.text() == text => Some(s.pos + s.galley.rect.center().to_vec2()),
        _ => None,
    })
}

fn click(app: &mut Launcher, ctx: &egui::Context, at: Pos2) {
    for pressed in [true, false] {
        paint(
            app,
            ctx,
            vec![
                Event::PointerMoved(at),
                Event::PointerButton {
                    pos: at,
                    button: PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                },
            ],
        );
    }
}

#[test]
fn update_consent_fresh_profile_does_not_request_release_metadata() {
    let root = tempfile::tempdir().unwrap();
    let index = Index::new();
    let ctx = egui::Context::default();
    let mut app = launcher(root.path(), &index);
    app.check_releases(&ctx, false);
    assert!(
        !app.upgrade.checking(),
        "Startup scheduled a discovery request"
    );
    assert!(index.accept().is_none());
    assert_eq!(app.upgrade.status, "Not checked yet");
}

#[test]
fn update_consent_loopback_fixture_is_not_contacted_on_desktop_startup() {
    let index = Index::new();
    let deadline = Instant::now() + Duration::from_secs(4);
    let (mut manager, premature) = std::thread::scope(|scope| {
        let bind = scope.spawn(|| Manager::desktop(None, Some(&index.url()), false));
        let mut premature = false;
        while !bind.is_finished() {
            if let Some(socket) = index.accept() {
                premature = true;
                index.respond(socket);
            }
            assert!(Instant::now() < deadline, "Desktop startup did not return");
            std::thread::yield_now();
        }
        (bind.join().unwrap(), premature)
    });
    assert!(!premature, "Component fixture was contacted during startup");
    manager.discover();
    index.read_request();
}

#[test]
fn update_consent_legacy_default_cannot_authorize_new_checks() {
    for manual in [false, true] {
        let root = tempfile::tempdir().unwrap();
        let prefs = root.path().join("launcher-updates");
        std::fs::create_dir(&prefs).unwrap();
        let settings = serde_json::json!({"manual": manual, "skipped": "1.0.0"});
        crate::fixture_file(
            prefs.join("preferences.json"),
            settings.to_string().as_bytes(),
        )
        .unwrap();
        let mut app = Updates::new(root.path().to_owned(), None);
        assert_eq!(app.needs_consent(), !manual);
        assert!(!app.due());
        app.automatic(false).unwrap();
        let saved: serde_json::Value =
            serde_json::from_slice(&std::fs::read(prefs.join("preferences.json")).unwrap())
                .unwrap();
        assert_eq!(
            saved["manual"], true,
            "Old launchers must retain the opt-out"
        );
        assert_eq!(saved["skipped"], "1.0.0");
    }
}

#[test]
fn update_consent_build_settings_startup_does_not_open_component_picker() {
    let root = tempfile::tempdir().unwrap();
    let index = Index::new();
    let mut app = launcher(root.path(), &index);
    let ctx = egui::Context::default();
    app.open_build_settings(&root.path().join("project"));
    assert!(
        !app.queue_open,
        "A startup request opened Get components before consent"
    );
    let mut queue = crate::Recorder::default();
    let frame = || RawInput {
        screen_rect: Some(Rect::from_min_size(Pos2::ZERO, vec2(390., 720.))),
        ..Default::default()
    };
    let _ = crate::test_frame(&ctx, frame(), |ui| app.show(ui, &(), &mut queue));
    let out = crate::test_frame(&ctx, frame(), |ui| app.show(ui, &(), &mut queue));
    assert!(label(&out, "Check for launcher updates?").is_some());
    assert!(label(&out, "Your library is empty").is_some());
    assert!(!app.components.checking());
    assert!(index.accept().is_none());
    app.upgrade.automatic(false).unwrap();
    let _ = crate::test_frame(&ctx, frame(), |ui| app.show(ui, &(), &mut queue));
    assert!(!app.queue_open, "Declining silently opened Get components");
    assert!(!app.components.checking());
}

#[test]
fn update_consent_failed_save_still_stops_automatic_checks_in_this_session() {
    let root = tempfile::tempdir().unwrap();
    let prefs = root.path().join("fixture-updates");
    std::fs::create_dir(&prefs).unwrap();
    let path = prefs.join("preferences.json");
    crate::fixture_file(&path, br#"{"automatic":true}"#).unwrap();
    let index = Index::new();
    let ctx = egui::Context::default();
    let mut app = launcher(root.path(), &index);
    assert!(app.upgrade.due());
    std::fs::remove_file(&path).unwrap();
    std::fs::create_dir(&path).unwrap();
    assert!(app.upgrade.automatic(false).is_err());
    app.check_releases(&ctx, false);
    assert!(
        !app.upgrade.checking(),
        "Could not save No, but must still stop automatic requests"
    );
    assert!(index.accept().is_none());
}

#[test]
fn update_consent_yes_starts_one_check_and_allows_automatic_checks_after_restart() {
    let root = tempfile::tempdir().unwrap();
    let index = Index::new();
    let ctx = egui::Context::default();
    let mut app = launcher(root.path(), &index);
    app.upgrade.automatic(true).unwrap();
    assert!(
        app.upgrade.checking(),
        "Enabling should start a check immediately"
    );
    index.read_request();
    finish(&mut app, &ctx);
    assert!(index.accept().is_none());
    let mut next = launcher(root.path(), &index);
    next.check_releases(&ctx, false);
    index.read_request();
    finish(&mut next, &ctx);
    assert!(index.accept().is_none());
}

#[test]
fn update_consent_check_now_requests_launcher_once_without_refreshing_components() {
    let root = tempfile::tempdir().unwrap();
    let index = Index::new();
    let ctx = egui::Context::default();
    super::super::install_fonts(&ctx);
    let mut app = launcher(root.path(), &index);
    app.upgrade.automatic(false).unwrap();
    let components = root.path().join("components.json");
    crate::fixture_file(&components, b"[]").unwrap();
    app.components = Manager::desktop(None, components.to_str(), false);
    let out = paint(&mut app, &ctx, vec![]);
    let at = label(&out, "Check now").unwrap();
    click(&mut app, &ctx, at);
    assert!(app.upgrade.checking());
    index.read_request();
    assert!(
        !app.components.checking(),
        "Check now refreshed component releases"
    );
    finish(&mut app, &ctx);
    assert!(index.accept().is_none());
    let mut next = launcher(root.path(), &index);
    next.check_releases(&ctx, false);
    assert!(!next.upgrade.checking());
    assert!(index.accept().is_none());
}

#[test]
fn update_consent_settings_control_persists_both_choices() {
    let root = tempfile::tempdir().unwrap();
    let index = Index::new();
    let ctx = egui::Context::default();
    super::super::install_fonts(&ctx);
    let mut app = launcher(root.path(), &index);
    app.upgrade.automatic(false).unwrap();
    let out = paint(&mut app, &ctx, vec![]);
    for text in [
        "Not checked yet",
        "Checks only. You choose what to download and when to install it.",
        "Check now checks GitHub once for launcher updates. It doesn’t change your automatic check setting.",
    ] {
        assert!(label(&out, text).is_some(), "Missing approved copy: {text}");
    }
    let at = label(&out, "Check for launcher updates automatically").unwrap();
    assert!(Rect::from_min_max(pos2(0., 0.), pos2(390., 720.)).contains(at));
    click(&mut app, &ctx, at);
    assert!(launcher(root.path(), &index).upgrade.due());
    index.read_request();
    finish(&mut app, &ctx);
    click(&mut app, &ctx, at);
    assert!(!launcher(root.path(), &index).upgrade.due());
    assert!(index.accept().is_none());
}
