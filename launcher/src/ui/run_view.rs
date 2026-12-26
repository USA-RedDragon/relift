//! Run a built program in the page: its frames on a canvas, the keyboard (and a
//! controller, which reaches the app as keys) as its pad.

use super::navigation::Navigate as _;
use super::padmap::PadMap;
use crate::platform::{Audio, NoAudio, Player, Playing};
use egui::{
    pos2, vec2, Color32, ColorImage, Key, Rect, RichText, TextureHandle, TextureOptions, Ui, Vec2,
};
use std::sync::Arc;

/// The largest size that keeps the frame's aspect inside `room`, and where it sits, centred.
pub(super) fn fit(size: Vec2, room: Rect) -> (Vec2, Rect) {
    if size.x <= 0. || size.y <= 0. {
        return (Vec2::ZERO, Rect::from_min_size(room.center(), Vec2::ZERO));
    }
    let scale = (room.width() / size.x).min(room.height() / size.y).max(0.);
    let fitted = size * scale;
    (fitted, Rect::from_center_size(room.center(), fitted))
}

/// `rect` rounded to whole physical pixels, so a nearest-neighbour draw lands each texel on whole
/// pixels on every back end (a fractional edge rounds differently on ANGLE's GL).
pub(super) fn snap(rect: Rect, pixels_per_point: f32) -> Rect {
    let round = |v: f32| (v * pixels_per_point).round() / pixels_per_point;
    Rect::from_min_max(
        pos2(round(rect.min.x), round(rect.min.y)),
        pos2(round(rect.max.x), round(rect.max.y)),
    )
}

pub(super) struct RunView {
    player: Arc<dyn Player>,
    audio: Arc<dyn Audio>,
    program: Option<Vec<u8>>,
    working: Vec<(String, Vec<u8>)>,
    notices: Option<Vec<u8>>,
    name: String,
    playing: Option<Box<dyn Playing>>,
    texture: Option<TextureHandle>,
    pad: &'static PadMap,
    last: u32,
    overlay: Option<TextureHandle>,
    told: Option<(Rect, f32)>,
}

impl RunView {
    /// The page before running: what the program can reach, and the button that starts it
    /// (audio may only start after a choice the user makes).
    pub(super) fn ready(name: String, program: Vec<u8>, player: Arc<dyn Player>) -> Self {
        let info = crate::backend::browser_info(&program);
        let pad = PadMap::for_guest(info.as_ref().map(|doc| doc.identity.platform.as_str()));
        Self {
            player,
            audio: Arc::new(NoAudio),
            program: Some(program),
            working: Vec::new(),
            notices: None,
            name,
            playing: None,
            texture: None,
            pad,
            last: u32::MAX,
            overlay: None,
            told: None,
        }
    }

    pub(super) fn with_audio(mut self, audio: Arc<dyn Audio>) -> Self {
        self.audio = audio;
        self
    }

    pub(super) fn with_mod_options(mut self, options: Option<Vec<u8>>) -> Self {
        if let Some(bytes) = options {
            self.working
                .push((".relift-mods/options.json".into(), bytes));
        }
        self
    }

    pub(super) fn with_notices(mut self, notices: Option<Vec<u8>>) -> Self {
        self.notices = notices;
        self
    }

    pub(super) fn started(&self) -> bool {
        self.playing.is_some()
    }

    /// A file the user chose for this run, read from the launcher's files.
    pub(super) fn add_working_file(
        &mut self,
        files: &dyn crate::platform::Files,
        path: &std::path::Path,
    ) {
        let Ok(bytes) = files.read(path) else {
            return;
        };
        let name = path
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned();
        self.working.retain(|(n, _)| *n != name);
        self.working.push((name, bytes));
    }

    #[cfg(test)]
    pub(super) fn working_names(&self) -> Vec<&str> {
        self.working.iter().map(|(n, _)| n.as_str()).collect()
    }

    fn working_label(&self) -> String {
        self.working
            .iter()
            .map(|(n, _)| n.as_str())
            .collect::<Vec<_>>()
            .join(", ")
    }

    pub(super) fn begin(&mut self) {
        if let Some(program) = self.program.take() {
            self.audio.start();
            let mut assets = std::mem::take(&mut self.working);
            if let Some(notices) = self.notices.take() {
                assets.push(("licenses/runtime-NOTICES".into(), notices));
            }
            self.playing = Some(self.player.start(program, assets));
        }
    }

    /// One settings row; true when its link was chosen.
    fn row(ui: &mut Ui, title: &str, help: &str, button: Option<&str>) -> bool {
        let mut chosen = false;
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                ui.set_width((ui.available_width() - 110.).max(60.));
                ui.spacing_mut().item_spacing.y = 4.;
                ui.label(RichText::new(title).font(super::bold(15.)));
                ui.add(
                    egui::Label::new(RichText::new(help).size(13.).color(super::tone_mut()))
                        .wrap_mode(egui::TextWrapMode::Wrap),
                );
            });
            if let Some(button) = button {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    chosen = ui
                        .add_sized([96., 44.], egui::Button::new(button))
                        .nav()
                        .clicked();
                });
            }
        });
        ui.separator();
        chosen
    }

    /// The page before running, as web-1 draws it: a centred column of rows over a footer with
    /// Back on the left and a primary Run on the right. True when the user chooses Back.
    fn show_ready(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        phone: bool,
        picker: &dyn crate::platform::Picker,
        display: &dyn crate::platform::Display,
    ) -> bool {
        let margin = ((body.width() - 760.) / 2.).max(if phone { 16. } else { 24. });
        let column = Rect::from_min_max(
            pos2(body.left() + margin, body.top() + 40.),
            pos2(body.right() - margin, body.bottom() - 80.),
        );
        ui.scope_builder(egui::UiBuilder::new().max_rect(column), |ui| {
            ui.label(
                RichText::new(format!("Run {}", self.name)).font(super::bold(if phone {
                    24.
                } else {
                    28.
                })),
            );
            ui.label(
                RichText::new("No access to other files unless you choose them.")
                    .color(super::tone_mut()),
            );
            ui.add_space(12.);
            let help = if self.working.is_empty() {
                "Read only for this run.".to_owned()
            } else {
                format!("Read only for this run · {}", self.working_label())
            };
            if Self::row(ui, "Working files", &help, Some("Choose…")) {
                picker.start(crate::platform::PickKind::File);
            }
        });
        let run_button = super::storage_view::footer_rects(body, 60.).1;
        display.fullscreen_targets(&[run_button]);
        crate::platform::test_run_target("Run", run_button);
        let (leave, run) = super::storage_view::footer_buttons(ui, body, "Back", "Run", 60.);
        if run {
            self.begin();
        }
        leave
    }

    /// Draw the page or the running program inside `body`; true when the user leaves.
    pub(super) fn show_in(
        &mut self,
        ui: &mut Ui,
        body: Rect,
        phone: bool,
        picker: &dyn crate::platform::Picker,
        files: &dyn crate::platform::Files,
        display: &dyn crate::platform::Display,
    ) -> bool {
        if let Some(path) = picker.take() {
            self.add_working_file(files, &path);
        }
        display.playing(self.playing.is_some());
        if self.playing.is_none() {
            return self.show_ready(ui, body, phone, picker, display);
        }
        if ui.input(|i| i.key_pressed(Key::F11)) {
            display.toggle_fullscreen();
        }
        let game_only = display.window_fullscreen();
        if game_only {
            display.fullscreen_targets(&[]);
            return ui
                .scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
                    self.show(ui, true, display)
                })
                .inner;
        }
        let above = Rect::from_min_max(body.min, pos2(body.right(), body.bottom() - 74.));
        let back_rect = super::storage_view::footer_rects(body, 60.).0;
        ui.painter().hline(
            body.x_range(),
            body.bottom() - 74.,
            egui::Stroke::new(1., super::tone_line()),
        );
        let back = ui
            .put(
                back_rect,
                egui::Button::new(RichText::new("Back").font(super::typography::footer_back())),
            )
            .nav()
            .clicked();
        ui.scope_builder(egui::UiBuilder::new().max_rect(above.shrink(16.)), |ui| {
            self.show(ui, false, display)
        });
        if back {
            if let Some(playing) = self.playing.as_mut() {
                playing.stop();
            }
        }
        back
    }

    fn apply_overlay(
        slot_ref: &mut Option<TextureHandle>,
        ctx: &egui::Context,
        update: &crate::platform::OverlayUpdate,
    ) {
        if update.width == 0 || update.height == 0 {
            *slot_ref = None;
            return;
        }
        let size = [update.width as usize, update.height as usize];
        let whole =
            update.x == 0 && update.y == 0 && update.w == update.width && update.h == update.height;
        let image = ColorImage::from_rgba_premultiplied(
            [update.w as usize, update.h as usize],
            &update.rgba,
        );
        if whole {
            match slot_ref {
                Some(t) if t.resolution() == size => t.set(image, TextureOptions::LINEAR),
                slot => *slot = Some(ctx.load_texture("overlay", image, TextureOptions::LINEAR)),
            }
            return;
        }
        if slot_ref.as_ref().is_none_or(|t| t.resolution() != size) {
            let clear = ColorImage::filled(size, Color32::TRANSPARENT);
            *slot_ref = Some(ctx.load_texture("overlay", clear, TextureOptions::LINEAR));
        }
        if let Some(t) = slot_ref {
            t.set_partial(
                [update.x as usize, update.y as usize],
                image,
                TextureOptions::LINEAR,
            );
        }
    }

    /// Draw; true when the user leaves (Back before running, Stop while running).
    fn show(
        &mut self,
        ui: &mut Ui,
        game_only: bool,
        display: &dyn crate::platform::Display,
    ) -> bool {
        let Some(playing) = self.playing.as_mut() else {
            return false;
        };
        let mut keys = ui.input(|i| self.pad.keyboard(|k| i.key_down(k)))
            | self.pad.gamepad(&self.player.pad());
        while let Some(frame) = playing.frame() {
            let image = ColorImage::from_rgb([frame.width, frame.height], &frame.rgb);
            match &mut self.texture {
                Some(t)
                    if crate::platform::picture::REUSE_TEXTURE
                        && t.resolution() == image.resolution() =>
                {
                    t.set_partial([0, 0], image, TextureOptions::NEAREST);
                }
                Some(t) => t.set(image, TextureOptions::NEAREST),
                None => {
                    self.texture =
                        Some(ui.ctx().load_texture("run", image, TextureOptions::NEAREST));
                }
            }
        }
        let room = ui.available_rect_before_wrap();
        let ppp = ui.ctx().pixels_per_point();
        if self.told != Some((room, ppp)) {
            self.told = Some((room, ppp));
            playing.view(room, ppp);
        }
        let mut updates = Vec::new();
        while let Some(update) = playing.overlay() {
            updates.push(update);
        }
        let wanted = playing.picture();
        for update in &updates {
            Self::apply_overlay(&mut self.overlay, ui.ctx(), update);
        }
        ui.painter()
            .rect_filled(room, if game_only { 0 } else { 10 }, Color32::BLACK);
        if let Some(t) = &self.texture {
            let picture = match wanted {
                Some([x, y, w, h]) => {
                    Rect::from_min_size(room.min + vec2(x, y) / ppp, vec2(w, h) / ppp)
                }
                None => {
                    let (size, at) = fit(t.resolution_vec2(), room);
                    Rect::from_center_size(at.center(), size)
                }
            };
            let picture = snap(picture, ppp);
            let mut target = picture;
            if t.resolution() == [256, 384] {
                target.max.y = picture.center().y;
                let screen = Rect::from_min_max(pos2(picture.left(), target.bottom()), picture.max);
                if self.overlay.is_none() {
                    if let Some(pos) = ui.input(|i| {
                        #[cfg(target_arch = "wasm32")]
                        let focused = web_sys::window()
                            .and_then(|w| w.document())
                            .is_some_and(|d| d.has_focus().unwrap_or(false));
                        #[cfg(not(target_arch = "wasm32"))]
                        let focused = i.focused;
                        i.pointer
                            .latest_pos()
                            .filter(|_| focused && i.pointer.primary_down())
                    }) {
                        let p = (pos - screen.min) / screen.size();
                        if (0.0..1.0).contains(&p.x) && (0.0..1.0).contains(&p.y) {
                            keys |=
                                1 << 12 | ((p.x * 256.) as u32) << 16 | ((p.y * 192.) as u32) << 24;
                        }
                    }
                }
            }
            crate::platform::picture::paint(ui.painter(), t.id(), picture);
            if let Some(o) = &self.overlay {
                ui.painter().image(
                    o.id(),
                    room,
                    Rect::from_min_max(pos2(0., 0.), pos2(1., 1.)),
                    Color32::WHITE,
                );
            }
            if !game_only {
                display.fullscreen_targets(&[target]);
                if ui
                    .interact(target, ui.scope_id().with("picture"), egui::Sense::click())
                    .clicked()
                {
                    display.toggle_fullscreen();
                }
            }
        } else if let Some(error) = playing.start_error() {
            ui.put(room.shrink(12.), egui::Label::new(error).wrap());
        } else {
            ui.put(
                Rect::from_min_size(room.min, vec2(200., 24.)),
                egui::Label::new(RichText::new("Starting…").color(super::tone_mut())),
            );
        }
        // The browser can cancel a contact between paints. Re-submit a held stylus
        // even at the same pixel; the bridge compares against the worker's actual mask.
        if keys != self.last || (cfg!(target_arch = "wasm32") && keys & (1 << 12) != 0) {
            self.last = keys;
            playing.keys(keys);
        }
        ui.ctx().request_repaint();
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_destination_is_whole_pixels_so_every_back_end_samples_the_same_texels() {
        for ppp in [1., 1.5, 2.] {
            let rect = snap(
                Rect::from_min_size(pos2(278.3, 133.7), vec2(723.6, 651.2)),
                ppp,
            );
            for v in [rect.min.x, rect.min.y, rect.width(), rect.height()] {
                let px = v * ppp;
                assert!((px - px.round()).abs() < 1e-4, "{v} at {ppp}: {px}");
            }
        }
    }

    #[test]
    fn the_frame_fills_the_room_in_its_own_aspect_and_is_centred() {
        let (size, at) = fit(
            vec2(160., 144.),
            egui::Rect::from_min_size(pos2(0., 0.), vec2(1000., 500.)),
        );
        assert!((size.x / size.y - 160. / 144.).abs() < 1e-4);
        assert_eq!(size.y, 500.);
        assert!((at.min.x - (1000. - size.x) / 2.).abs() < 1e-3 && at.min.y == 0.);
        let (tall, _) = fit(
            vec2(160., 144.),
            egui::Rect::from_min_size(pos2(0., 0.), vec2(320., 900.)),
        );
        assert_eq!(tall.x, 320.);
        let (none, _) = fit(
            vec2(0., 0.),
            egui::Rect::from_min_size(pos2(0., 0.), vec2(10., 10.)),
        );
        assert_eq!(none, vec2(0., 0.));
    }

    struct Never;

    impl Player for Never {
        fn start(&self, _: Vec<u8>, _: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
            unreachable!("not started")
        }
    }

    #[derive(Default)]
    struct Got(std::sync::Mutex<Vec<(String, Vec<u8>)>>);

    impl Player for Got {
        fn start(&self, _: Vec<u8>, files: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
            *self.0.lock().unwrap() = files;
            struct Idle;
            impl Playing for Idle {
                fn frame(&mut self) -> Option<crate::platform::Frame> {
                    None
                }
                fn keys(&mut self, _: u32) {}
                fn stop(&mut self) {}
            }
            Box::new(Idle)
        }
    }

    #[test]
    fn chosen_working_files_are_listed_and_handed_to_the_program_read_only() {
        let files = crate::platform::MemFiles::default();
        crate::platform::Files::write(&files, std::path::Path::new("input/save.dat"), b"abc")
            .unwrap();
        let got = Arc::new(Got::default());
        let mut view = RunView::ready("pad".into(), vec![], got.clone());
        view.add_working_file(&files, std::path::Path::new("input/save.dat"));
        view.add_working_file(&files, std::path::Path::new("input/missing"));
        assert_eq!(view.working_names(), ["save.dat"]);
        view.begin();
        assert_eq!(
            *got.0.lock().unwrap(),
            [("save.dat".to_string(), b"abc".to_vec())]
        );
    }

    #[test]
    fn audio_starts_when_the_user_chooses_run_and_not_before() {
        let audio = Arc::new(crate::platform::AudioState::default());
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()))
            .with_audio(audio.clone());
        assert!(!audio.started(), "not before Run");
        view.begin();
        assert!(audio.started());
    }

    #[test]
    fn before_running_the_page_draws_web_4s_run_page() {
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Never));
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let text = crate::test_frame(&ctx, Default::default(), |ui| {
            view.show_in(
                ui,
                Rect::from_min_size(pos2(0., 0.), vec2(1000., 800.)),
                false,
                &crate::platform::NoPicker,
                &crate::platform::MemFiles::default(),
                &crate::platform::NoDisplay,
            );
        })
        .shapes
        .into_iter()
        .filter_map(|s| match s.shape {
            egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
            _ => None,
        })
        .collect::<Vec<_>>()
        .join("\n");
        for shown in [
            "Run pad",
            "No access to other files unless you choose them.",
            "Working files",
            "Read only for this run.",
            "Choose…",
            "Back",
            "Run",
        ] {
            assert!(text.contains(shown), "missing {shown}: {text}");
        }
        assert!(!view.started());
    }

    #[test]
    fn a_controller_and_the_keyboard_both_drive_the_pad_mask() {
        use crate::ui::padmap::PadState;
        use std::sync::Mutex;
        type Sent = Arc<Mutex<Vec<u32>>>;
        struct Pad(Sent, Mutex<PadState>);
        struct Record(Sent);
        impl Playing for Record {
            fn frame(&mut self) -> Option<crate::platform::Frame> {
                None
            }
            fn keys(&mut self, mask: u32) {
                self.0.lock().unwrap().push(mask);
            }
            fn stop(&mut self) {}
        }
        impl Player for Pad {
            fn start(&self, _: Vec<u8>, _: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
                Box::new(Record(self.0.clone()))
            }
            fn pad(&self) -> PadState {
                *self.1.lock().unwrap()
            }
        }
        let sent = Sent::default();
        let player = Arc::new(Pad(sent.clone(), Mutex::new(PadState::default())));
        let mut view = RunView::ready("pad".into(), vec![], player.clone());
        view.begin();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(800., 600.));
        let mut frame = |events: Vec<egui::Event>| {
            let raw = egui::RawInput {
                events,
                screen_rect: Some(body),
                ..Default::default()
            };
            let _ = crate::test_frame(&ctx, raw, |ui| {
                view.show_in(
                    ui,
                    body,
                    false,
                    &crate::platform::NoPicker,
                    &crate::platform::MemFiles::default(),
                    &crate::platform::NoDisplay,
                );
            });
        };
        frame(vec![]);
        *player.1.lock().unwrap() = PadState {
            buttons: 1 << 1 | 1 << 12,
            axes: [0.; 4],
        };
        frame(vec![]);
        frame(vec![egui::Event::Key {
            key: Key::X,
            physical_key: Some(Key::X),
            pressed: true,
            repeat: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        *player.1.lock().unwrap() = PadState::default();
        frame(vec![]);
        assert_eq!(*sent.lock().unwrap(), vec![0, 1 | 64, 1 | 2 | 64, 2]);
    }

    #[derive(Clone, Default)]
    struct InputCapture {
        masks: Arc<std::sync::Mutex<Vec<u32>>>,
        pad: Arc<std::sync::Mutex<super::super::padmap::PadState>>,
    }

    impl Player for InputCapture {
        fn start(&self, _: Vec<u8>, _: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
            Box::new(self.clone())
        }

        fn pad(&self) -> super::super::padmap::PadState {
            *self.pad.lock().unwrap()
        }
    }

    impl Playing for InputCapture {
        fn frame(&mut self) -> Option<crate::platform::Frame> {
            None
        }

        fn keys(&mut self, mask: u32) {
            self.masks.lock().unwrap().push(mask);
        }

        fn stop(&mut self) {}
    }

    fn input_view(guest: &str, capture: &InputCapture) -> RunView {
        let mut info = relift_info::Info::new("test");
        info.identity.platform = guest.to_owned();
        let doc = info.to_bytes();
        let size = |n: usize| {
            assert!((128..16384).contains(&n));
            [n as u8 | 128, (n >> 7) as u8]
        };
        let mut program = b"\0asm\x01\0\0\0\x05\x03\x01\0\x01\x0b".to_vec();
        program.extend(size(doc.len() + 7));
        program.extend([1, 0, 0x41, 0, 0x0b]);
        program.extend(size(doc.len()));
        program.extend(doc);
        let mut view = RunView::ready("input".into(), program, Arc::new(capture.clone()));
        view.begin();
        view
    }

    fn input_frame(ctx: &egui::Context, view: &mut RunView, key: Option<(Key, bool)>) {
        let events = key
            .map(|(key, pressed)| egui::Event::Key {
                key,
                physical_key: Some(key),
                pressed,
                repeat: false,
                modifiers: egui::Modifiers::NONE,
            })
            .into_iter()
            .collect();
        let raw = egui::RawInput {
            events,
            screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(800., 600.))),
            ..Default::default()
        };
        let _ = crate::test_frame(ctx, raw, |ui| {
            view.show(ui, false, &crate::platform::NoDisplay);
        });
    }

    #[test]
    fn ds_keyboard_uses_the_native_bindings() {
        let capture = InputCapture::default();
        let mut view = input_view("nds", &capture);
        let ctx = egui::Context::default();
        input_frame(&ctx, &mut view, None);
        for key in [Key::W, Key::Q, Key::S, Key::A, Key::X, Key::Z] {
            input_frame(&ctx, &mut view, Some((key, true)));
            input_frame(&ctx, &mut view, Some((key, false)));
        }
        assert_eq!(
            *capture.masks.lock().unwrap(),
            [0, 0x100, 0, 0x200, 0, 0x400, 0, 0x800, 0, 1, 0, 2, 0]
        );
    }

    #[test]
    fn ds_gamepad_uses_the_native_bindings() {
        let capture = InputCapture::default();
        let mut view = input_view("nds", &capture);
        let ctx = egui::Context::default();
        input_frame(&ctx, &mut view, None);
        for button in [5, 4, 3, 2] {
            capture.pad.lock().unwrap().buttons = 1 << button;
            input_frame(&ctx, &mut view, None);
            capture.pad.lock().unwrap().buttons = 0;
            input_frame(&ctx, &mut view, None);
        }
        assert_eq!(
            *capture.masks.lock().unwrap(),
            [0, 0x100, 0, 0x200, 0, 0x400, 0, 0x800, 0]
        );
    }

    #[test]
    fn ds_delivers_held_input_before_its_first_video_frame() {
        let capture = InputCapture::default();
        capture.pad.lock().unwrap().buttons = 1 << 4;
        let mut view = input_view("nds", &capture);
        let ctx = egui::Context::default();
        input_frame(&ctx, &mut view, Some((Key::W, true)));
        assert!(view.texture.is_none());
        assert_eq!(*capture.masks.lock().unwrap(), [0x300]);
    }

    #[test]
    fn gb_keeps_its_keyboard_bindings_and_ignores_ds_extras() {
        let capture = InputCapture::default();
        capture.pad.lock().unwrap().buttons = 0x3c;
        let mut view = input_view("gb", &capture);
        let ctx = egui::Context::default();
        for key in [Key::W, Key::Q, Key::S, Key::A, Key::Z, Key::X] {
            input_frame(&ctx, &mut view, Some((key, true)));
            input_frame(&ctx, &mut view, Some((key, false)));
        }
        assert_eq!(*capture.masks.lock().unwrap(), [0, 1, 0, 2, 0]);
    }

    #[test]
    fn f11_toggles_the_display_only_while_a_program_runs() {
        struct Count(std::sync::atomic::AtomicUsize);
        impl crate::platform::present::Presenter for Count {
            fn gpu_path(&self) -> crate::platform::present::GpuPath {
                crate::platform::present::GpuPath::Native
            }
        }
        impl crate::platform::Display for Count {
            fn playing(&self, _: bool) {}
            fn window_fullscreen(&self) -> bool {
                false
            }
            fn toggle_fullscreen(&self) {
                self.0.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
            }
        }
        let display = Arc::new(Count(Default::default()));
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()));
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let press = || egui::RawInput {
            events: vec![egui::Event::Key {
                key: Key::F11,
                physical_key: Some(Key::F11),
                pressed: true,
                repeat: false,
                modifiers: egui::Modifiers::NONE,
            }],
            screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(800., 600.))),
            ..Default::default()
        };
        let body = Rect::from_min_size(pos2(0., 0.), vec2(800., 600.));
        let frame = |view: &mut RunView| {
            let _ = crate::test_frame(&ctx, press(), |ui| {
                view.show_in(
                    ui,
                    body,
                    false,
                    &crate::platform::NoPicker,
                    &crate::platform::MemFiles::default(),
                    display.as_ref(),
                );
            });
        };
        frame(&mut view);
        assert_eq!(
            display.0.load(std::sync::atomic::Ordering::SeqCst),
            0,
            "not before Run"
        );
        view.begin();
        frame(&mut view);
        assert_eq!(display.0.load(std::sync::atomic::Ordering::SeqCst), 1);
    }

    #[test]
    fn a_plain_f_is_left_to_the_game() {
        let display = crate::platform::NoDisplay;
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()));
        view.begin();
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let toggled = std::sync::atomic::AtomicBool::new(false);
        struct Flag<'a>(&'a std::sync::atomic::AtomicBool);
        impl crate::platform::present::Presenter for Flag<'_> {
            fn gpu_path(&self) -> crate::platform::present::GpuPath {
                crate::platform::present::GpuPath::Native
            }
        }
        impl crate::platform::Display for Flag<'_> {
            fn playing(&self, _: bool) {}
            fn window_fullscreen(&self) -> bool {
                false
            }
            fn toggle_fullscreen(&self) {
                self.0.store(true, std::sync::atomic::Ordering::SeqCst);
            }
        }
        let _ = display;
        let raw = egui::RawInput {
            events: vec![egui::Event::Key {
                key: Key::F,
                physical_key: Some(Key::F),
                pressed: true,
                repeat: false,
                modifiers: egui::Modifiers::NONE,
            }],
            screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(800., 600.))),
            ..Default::default()
        };
        let _ = crate::test_frame(&ctx, raw, |ui| {
            view.show_in(
                ui,
                Rect::from_min_size(pos2(0., 0.), vec2(800., 600.)),
                false,
                &crate::platform::NoPicker,
                &crate::platform::MemFiles::default(),
                &Flag(&toggled),
            );
        });
        assert!(!toggled.load(std::sync::atomic::Ordering::SeqCst));
    }

    #[test]
    fn when_the_window_is_fullscreen_only_the_game_is_drawn_filling_the_screen() {
        struct Full;
        impl crate::platform::present::Presenter for Full {
            fn gpu_path(&self) -> crate::platform::present::GpuPath {
                crate::platform::present::GpuPath::Native
            }
        }
        impl crate::platform::Display for Full {
            fn playing(&self, _: bool) {}
            fn window_fullscreen(&self) -> bool {
                true
            }
            fn toggle_fullscreen(&self) {}
        }
        let player = Arc::new(Got::default());
        let mut view = RunView::ready("pad".into(), vec![], player);
        view.begin();
        view.texture = Some(egui::Context::default().load_texture(
            "t",
            ColorImage::new([160, 144], vec![Color32::WHITE; 160 * 144]),
            TextureOptions::NEAREST,
        ));
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(1000., 500.));
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            view.show_in(
                ui,
                body,
                false,
                &crate::platform::NoPicker,
                &crate::platform::MemFiles::default(),
                &Full,
            );
        });
        let text: String = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect();
        assert!(!text.contains("Stop"), "no chrome: {text}");
        let picture = out
            .shapes
            .iter()
            .find_map(|s| match &s.shape {
                egui::Shape::Mesh(m) => Some(m.calc_bounds()),
                _ => None,
            })
            .expect("picture drawn");
        assert_eq!(
            picture.height(),
            500.,
            "fills the screen's height: {picture:?}"
        );
    }

    #[test]
    fn keys_map_to_pad_bits() {
        let pad = PadMap::for_guest(None);
        assert_eq!(pad.keyboard(|k| k == Key::Z), 1);
        assert_eq!(
            pad.keyboard(|k| matches!(k, Key::ArrowDown | Key::Enter)),
            136
        );
        assert_eq!(pad.keyboard(|_| false), 0);
    }

    #[test]
    fn before_running_back_and_a_primary_run_sit_in_the_footer_and_choose_is_a_button() {
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Never));
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let body = Rect::from_min_size(pos2(0., 0.), vec2(1000., 800.));
        let out = crate::test_frame(&ctx, Default::default(), |ui| {
            view.show_in(
                ui,
                body,
                false,
                &crate::platform::NoPicker,
                &crate::platform::MemFiles::default(),
                &crate::platform::NoDisplay,
            );
        });
        let find = |text: &str| {
            out.shapes.iter().find_map(|s| match &s.shape {
                egui::Shape::Text(t) if t.galley.text() == text => Some(t.visual_bounding_rect()),
                _ => None,
            })
        };
        let (back, run, choose, title) = (
            find("Back").expect("Back"),
            find("Run").expect("Run"),
            find("Choose…").expect("Choose"),
            find("Run pad").expect("title"),
        );
        assert!(
            back.center().y > 700. && run.center().y > 700.,
            "footer: {back:?} {run:?}"
        );
        assert!(back.center().x < 300. && run.center().x > 700.);
        assert!(
            title.left() > 100.,
            "centred column, not full width: {title:?}"
        );
        assert!(out.shapes.iter().any(|s| matches!(&s.shape,
            egui::Shape::Rect(r) if r.rect.contains(choose.center()) && r.rect.width() > choose.width() + 12.)),
            "Choose… sits in a bordered button");
    }

    struct Targets(std::sync::Mutex<Vec<Vec<Rect>>>);

    impl crate::platform::present::Presenter for Targets {
        fn gpu_path(&self) -> crate::platform::present::GpuPath {
            crate::platform::present::GpuPath::Native
        }
    }

    impl crate::platform::Display for Targets {
        fn playing(&self, _: bool) {}
        fn window_fullscreen(&self) -> bool {
            false
        }
        fn toggle_fullscreen(&self) {}
        fn fullscreen_targets(&self, rects: &[Rect]) {
            self.0.lock().unwrap().push(rects.to_vec());
        }
    }

    struct Stopped(Arc<std::sync::atomic::AtomicBool>);

    impl Playing for Stopped {
        fn frame(&mut self) -> Option<crate::platform::Frame> {
            None
        }
        fn keys(&mut self, _: u32) {}
        fn stop(&mut self) {
            self.0.store(true, std::sync::atomic::Ordering::SeqCst);
        }
    }

    struct StopPlayer(Arc<std::sync::atomic::AtomicBool>);

    impl Player for StopPlayer {
        fn start(&self, _: Vec<u8>, _: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
            Box::new(Stopped(self.0.clone()))
        }
    }

    fn frame_of(
        view: &mut RunView,
        raw: egui::RawInput,
        body: Rect,
        display: &dyn crate::platform::Display,
    ) -> (egui::FullOutput, bool) {
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut left = false;
        let out = crate::test_frame(&ctx, raw, |ui| {
            left = view.show_in(
                ui,
                body,
                body.width() <= 730.,
                &crate::platform::NoPicker,
                &crate::platform::MemFiles::default(),
                display,
            );
        });
        (out, left)
    }

    fn texts(out: &egui::FullOutput) -> String {
        out.shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Text(t) => Some(t.galley.text().to_owned()),
                _ => None,
            })
            .collect::<Vec<_>>()
            .join("\n")
    }

    #[test]
    fn web_4_the_run_page_keeps_only_working_files_and_the_running_page_only_back() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()));
        let (out, _) = frame_of(
            &mut view,
            Default::default(),
            body,
            &crate::platform::NoDisplay,
        );
        let text = texts(&out);
        assert!(text.contains("Working files"));
        for gone in ["Audio", "Controls", "Controller layout"] {
            assert!(
                !text.contains(gone),
                "{gone} belongs to the runtime menu: {text}"
            );
        }
        view.begin();
        let (out, _) = frame_of(
            &mut view,
            Default::default(),
            body,
            &crate::platform::NoDisplay,
        );
        let text = texts(&out);
        assert!(text.contains("Back"), "{text}");
        for gone in ["Stop", "Fullscreen", "Mute", "Picture"] {
            assert!(!text.contains(gone), "{gone}: {text}");
        }
    }

    #[test]
    fn back_while_running_stops_the_program_and_leaves() {
        let stopped = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(StopPlayer(stopped.clone())));
        view.begin();
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let y = body.bottom() - 74. + 37.;
        let click = |pressed| egui::RawInput {
            events: vec![
                egui::Event::PointerMoved(pos2(74., y)),
                egui::Event::PointerButton {
                    pos: pos2(74., y),
                    button: egui::PointerButton::Primary,
                    pressed,
                    modifiers: Default::default(),
                },
            ],
            screen_rect: Some(body),
            ..Default::default()
        };
        let ctx = egui::Context::default();
        crate::ui::install_fonts(&ctx);
        let mut left = false;
        for pressed in [false, true, false] {
            let _ = crate::test_frame(&ctx, click(pressed), |ui| {
                left |= view.show_in(
                    ui,
                    body,
                    true,
                    &crate::platform::NoPicker,
                    &crate::platform::MemFiles::default(),
                    &crate::platform::NoDisplay,
                );
            });
        }
        assert!(left, "Back leaves");
        assert!(
            stopped.load(std::sync::atomic::Ordering::SeqCst),
            "and stops the program"
        );
    }

    #[test]
    fn the_run_button_and_the_picture_are_published_as_fullscreen_taps() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let display = Targets(Default::default());
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()));
        let _ = frame_of(&mut view, Default::default(), body, &display);
        let before = display.0.lock().unwrap().last().cloned().unwrap();
        assert_eq!(before.len(), 1, "the Run button");
        assert!(before[0].center().x > 250. && before[0].center().y > 700.);
        view.begin();
        view.texture = Some(egui::Context::default().load_texture(
            "t",
            ColorImage::new([160, 144], vec![Color32::WHITE; 160 * 144]),
            TextureOptions::NEAREST,
        ));
        let _ = frame_of(&mut view, Default::default(), body, &display);
        let after = display.0.lock().unwrap().last().cloned().unwrap();
        assert_eq!(after.len(), 1, "the picture");
        assert!(
            after[0].width() > 300. && after[0].height() < after[0].width(),
            "{after:?}"
        );
    }

    #[test]
    fn the_windowed_picture_sits_on_black_bars_as_web_4_draws() {
        let mut view = RunView::ready("pad".into(), vec![], Arc::new(Got::default()));
        view.begin();
        view.texture = Some(egui::Context::default().load_texture(
            "t",
            ColorImage::new([160, 144], vec![Color32::WHITE; 160 * 144]),
            TextureOptions::NEAREST,
        ));
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let (out, _) = frame_of(
            &mut view,
            Default::default(),
            body,
            &crate::platform::NoDisplay,
        );
        let black = out.shapes.iter().find_map(|s| match &s.shape {
            egui::Shape::Rect(r) if r.fill == Color32::BLACK => Some(r.rect),
            _ => None,
        });
        let black = black.expect("black stage behind the picture");
        assert!(
            black.width() > 340. && black.height() > black.width(),
            "{black:?}"
        );
    }

    struct Menu {
        views: Arc<std::sync::Mutex<Vec<(Rect, f32)>>>,
        overlay: std::sync::Mutex<Option<crate::platform::OverlayUpdate>>,
        picture: Option<[f32; 4]>,
    }

    impl Playing for Menu {
        fn frame(&mut self) -> Option<crate::platform::Frame> {
            None
        }
        fn keys(&mut self, _: u32) {}
        fn stop(&mut self) {}
        fn view(&mut self, area: Rect, pixels_per_point: f32) {
            self.views.lock().unwrap().push((area, pixels_per_point));
        }
        fn overlay(&mut self) -> Option<crate::platform::OverlayUpdate> {
            self.overlay.lock().unwrap().take()
        }
        fn picture(&self) -> Option<[f32; 4]> {
            self.picture
        }
    }

    struct MenuPlayer(
        Arc<std::sync::Mutex<Vec<(Rect, f32)>>>,
        std::sync::Mutex<Option<crate::platform::OverlayUpdate>>,
        Option<[f32; 4]>,
    );

    impl Player for MenuPlayer {
        fn start(&self, _: Vec<u8>, _: Vec<(String, Vec<u8>)>) -> Box<dyn Playing> {
            Box::new(Menu {
                views: self.0.clone(),
                overlay: std::sync::Mutex::new(self.1.lock().unwrap().take()),
                picture: self.2,
            })
        }
    }

    fn run_with_menu(
        overlay: Option<crate::platform::OverlayUpdate>,
        picture: Option<[f32; 4]>,
        body: Rect,
    ) -> (egui::FullOutput, Vec<(Rect, f32)>) {
        let views = Arc::new(std::sync::Mutex::new(Vec::new()));
        let player = Arc::new(MenuPlayer(
            views.clone(),
            std::sync::Mutex::new(overlay),
            picture,
        ));
        let mut view = RunView::ready("pad".into(), vec![], player);
        view.begin();
        view.texture = Some(egui::Context::default().load_texture(
            "t",
            ColorImage::new([160, 144], vec![Color32::WHITE; 160 * 144]),
            TextureOptions::NEAREST,
        ));
        let (out, _) = frame_of(
            &mut view,
            Default::default(),
            body,
            &crate::platform::NoDisplay,
        );
        let seen = views.lock().unwrap().clone();
        (out, seen)
    }

    #[test]
    fn ds_stylus_tracks_the_snapped_lower_screen_and_releases() {
        let ctx = egui::Context::default();
        ctx.set_pixels_per_point(2.);
        let body = Rect::from_min_size(pos2(12., 24.), vec2(700., 650.));
        let player = Arc::new(MenuPlayer(
            Default::default(),
            Default::default(),
            Some([40., 80., 512., 768.]),
        ));
        let mut view = RunView::ready("ds".into(), vec![], player);
        view.begin();
        let texture = |size| {
            ctx.load_texture(
                "frame",
                ColorImage::filled(size, Color32::BLACK),
                TextureOptions::NEAREST,
            )
        };
        view.texture = Some(texture([256, 384]));
        let targets = Targets(Default::default());
        let frame = |view: &mut RunView, events| {
            let raw = egui::RawInput {
                events,
                screen_rect: Some(Rect::from_min_size(pos2(0., 0.), vec2(900., 800.))),
                ..Default::default()
            };
            let _ = crate::test_frame(&ctx, raw, |ui| {
                ui.scope_builder(egui::UiBuilder::new().max_rect(body), |ui| {
                    view.show(ui, false, &targets);
                });
            });
            view.last
        };
        let contact = |pos, pressed| egui::Event::PointerButton {
            pos,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: Default::default(),
        };
        let moved = egui::Event::PointerMoved;
        let origin = pos2(32., 256.);
        let center = pos2(160., 352.);
        assert_eq!(frame(&mut view, vec![contact(origin, true)]), 0x1000);
        assert_eq!(frame(&mut view, vec![moved(center)]), 0x6080_1000);
        assert_eq!(
            frame(&mut view, vec![moved(pos2(287.9, 447.9))]),
            0xbfff_1000
        );
        for point in [
            pos2(288., 447.),
            pos2(287., 448.),
            pos2(31.9, 256.),
            pos2(32., 255.9),
        ] {
            assert_eq!(frame(&mut view, vec![moved(point)]), 0);
        }
        assert_eq!(frame(&mut view, vec![moved(center)]), 0x6080_1000);
        assert_eq!(frame(&mut view, vec![contact(center, false)]), 0);
        view.overlay = Some(texture([1, 1]));
        assert_eq!(frame(&mut view, vec![contact(center, true)]), 0);
        view.overlay = None;
        view.texture = Some(texture([160, 144]));
        assert_eq!(frame(&mut view, vec![moved(center)]), 0);
    }

    #[test]
    fn the_program_is_told_the_area_it_draws_in() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let (_, views) = run_with_menu(None, None, body);
        let (area, ppp) = views.last().copied().expect("a view");
        assert_eq!(ppp, 1.0);
        assert!(
            area.width() > 340. && area.bottom() < body.bottom() - 70.,
            "above the footer: {area:?}"
        );
    }

    #[test]
    fn the_programs_overlay_is_drawn_over_the_whole_area_and_its_picture_place_is_used() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let update = crate::platform::OverlayUpdate {
            width: 4,
            height: 4,
            x: 0,
            y: 0,
            w: 4,
            h: 4,
            rgba: vec![255; 4 * 4 * 4],
        };
        let (out, views) = run_with_menu(Some(update), Some([10., 20., 160., 144.]), body);
        let (area, _) = views.last().copied().unwrap();
        let meshes: Vec<Rect> = out
            .shapes
            .iter()
            .filter_map(|s| match &s.shape {
                egui::Shape::Mesh(m) => Some(m.calc_bounds()),
                _ => None,
            })
            .collect();
        assert_eq!(meshes.len(), 2, "picture and overlay: {meshes:?}");
        let picture = meshes[0];
        assert!(
            (picture.min.x - (area.min.x + 10.)).abs() < 1. && (picture.width() - 160.).abs() < 1.,
            "{picture:?}"
        );
        let overlay = meshes[1];
        assert!(
            (overlay.width() - area.width()).abs() < 1.
                && (overlay.height() - area.height()).abs() < 1.,
            "{overlay:?} over {area:?}"
        );
    }

    #[test]
    fn a_closed_overlay_message_removes_the_overlay() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let closed = crate::platform::OverlayUpdate {
            width: 0,
            height: 0,
            x: 0,
            y: 0,
            w: 0,
            h: 0,
            rgba: vec![],
        };
        let (out, _) = run_with_menu(Some(closed), None, body);
        let meshes = out
            .shapes
            .iter()
            .filter(|s| matches!(s.shape, egui::Shape::Mesh(_)))
            .count();
        assert_eq!(meshes, 1, "only the picture");
    }

    #[test]
    fn a_first_overlay_message_that_covers_only_part_of_the_area_still_draws() {
        let body = Rect::from_min_size(pos2(0., 0.), vec2(390., 800.));
        let update = crate::platform::OverlayUpdate {
            width: 390,
            height: 800,
            x: 11,
            y: 600,
            w: 4,
            h: 4,
            rgba: vec![255; 4 * 4 * 4],
        };
        let (out, _) = run_with_menu(Some(update), None, body);
        let meshes = out
            .shapes
            .iter()
            .filter(|s| matches!(s.shape, egui::Shape::Mesh(_)))
            .count();
        assert_eq!(meshes, 2, "picture and overlay");
    }

    #[test]
    fn a_later_partial_message_changes_only_its_rectangle() {
        let ctx = egui::Context::default();
        let mut slot = None;
        let whole = |v: u8| crate::platform::OverlayUpdate {
            width: 8,
            height: 8,
            x: 0,
            y: 0,
            w: 8,
            h: 8,
            rgba: vec![v; 8 * 8 * 4],
        };
        RunView::apply_overlay(&mut slot, &ctx, &whole(0));
        let part = crate::platform::OverlayUpdate {
            width: 8,
            height: 8,
            x: 2,
            y: 2,
            w: 2,
            h: 2,
            rgba: vec![255; 16],
        };
        RunView::apply_overlay(&mut slot, &ctx, &part);
        assert_eq!(slot.as_ref().unwrap().resolution(), [8, 8]);
    }
}
