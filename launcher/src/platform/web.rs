//! Browser implementations of the platform traits. Compiled for wasm32 only.

use super::{Chooser, PickCurrent, PickKind, StagedPicker};
pub(super) mod git;
use wasm_bindgen::prelude::*;
use wasm_bindgen::JsCast;

/// The browser's own file dialog, through a hidden `<input type=file>`. The
/// chosen file is read in the page and never leaves it.
pub struct FileDialog;

/// Reserve once so growing the staging buffer never recopies a large prefix.
/// Copy synchronously: the browser transfers the view back on the next read.
async fn read_file(file: &web_sys::File, current: PickCurrent) -> Option<Vec<u8>> {
    use std::{cell::RefCell, rc::Rc};

    if !current() {
        return None;
    }
    let size = file.size() as usize;
    let mut bytes = Vec::new();
    bytes.try_reserve_exact(size).ok()?;
    let bytes = Rc::new(RefCell::new(bytes));
    let output = bytes.clone();
    let write =
        Closure::<dyn FnMut(js_sys::Uint8Array) -> bool>::new(move |chunk: js_sys::Uint8Array| {
            let mut bytes = output.borrow_mut();
            let start = bytes.len();
            let len = chunk.length() as usize;
            if len == 0 || len > size - start {
                return false;
            }
            bytes.resize(start + len, 0);
            chunk.copy_to(&mut bytes[start..]);
            true
        });
    let current = Closure::<dyn Fn() -> bool>::new(move || current());
    wasm_bindgen_futures::JsFuture::from(relift_pick_read(file, write.as_ref(), current.as_ref()))
        .await
        .ok()?;
    drop(write);
    let bytes = Rc::into_inner(bytes)?.into_inner();
    (bytes.len() == size).then_some(bytes)
}

impl Chooser for FileDialog {
    fn git(&self, url: String, deliver: super::DeliverGit) {
        git::pick(url, deliver);
    }

    fn open(&self, kind: PickKind, deliver: super::DeliverFiles) {
        self.open_while(kind, std::sync::Arc::new(|| true), deliver);
    }

    fn open_while(&self, kind: PickKind, current: PickCurrent, deliver: super::DeliverFiles) {
        let Some(document) = web_sys::window().and_then(|w| w.document()) else {
            return;
        };
        let Ok(element) = document.create_element("input") else {
            return;
        };
        let Ok(input) = element.dyn_into::<web_sys::HtmlInputElement>() else {
            return;
        };
        input.set_type("file");
        if matches!(kind, PickKind::Folder) {
            let _ = input.set_attribute("webkitdirectory", "");
        }
        let target = input.clone();
        let once = std::cell::RefCell::new(Some((current, deliver)));
        let on_change = Closure::<dyn FnMut()>::new(move || {
            let Some(list) = target.files() else { return };
            let Some((current, deliver)) = once.borrow_mut().take() else {
                return;
            };
            target.set_onchange(None);
            wasm_bindgen_futures::spawn_local(async move {
                let mut entries = Vec::new();
                for index in 0..list.length() {
                    if !current() {
                        return;
                    }
                    let Some(file) = list.get(index) else { return };
                    let name = match kind {
                        PickKind::File => file.name(),
                        PickKind::Folder => {
                            let Some(path) =
                                js_sys::Reflect::get(&file, &"webkitRelativePath".into())
                                    .ok()
                                    .and_then(|value| value.as_string())
                            else {
                                return;
                            };
                            path
                        }
                    };
                    let Some(bytes) = read_file(&file, current.clone()).await else {
                        return;
                    };
                    entries.push((name, bytes));
                }
                deliver(entries);
            });
        });
        input.set_onchange(Some(on_change.as_ref().unchecked_ref()));
        on_change.forget();
        input.click();
    }
}

#[wasm_bindgen(module = "/web/bridge.js")]
extern "C" {
    fn relift_run(program: js_sys::Uint8Array, files: js_sys::Array) -> JsValue;
    fn relift_run_keys(run: &JsValue, mask: u32);
    fn relift_pad() -> js_sys::Float32Array;
    fn relift_run_frame(run: &JsValue) -> JsValue;
    fn relift_run_start_error(run: &JsValue) -> JsValue;
    fn relift_run_stop(run: &JsValue);
    fn relift_clear_cache();
    fn relift_game_data(program: js_sys::Uint8Array) -> js_sys::Promise;
    #[wasm_bindgen(catch, js_name = compilerIdentity)]
    async fn compiler_identity() -> Result<JsValue, JsValue>;
    fn relift_pick_read(
        file: &web_sys::File,
        write: &JsValue,
        current: &JsValue,
    ) -> js_sys::Promise;
    fn relift_pick_yield() -> js_sys::Promise;
    fn relift_audio_start();
    fn relift_audio_volume(volume: f32);
    fn relift_audio_muted(muted: bool);
    fn relift_toggle_fullscreen();
    fn relift_set_running(on: bool);
    fn relift_window_fullscreen() -> bool;
    fn relift_run_view(run: &JsValue, x0: f32, y0: f32, x1: f32, y1: f32, scale: f32);
    fn relift_run_overlay(run: &JsValue) -> JsValue;
    fn relift_run_picture(run: &JsValue) -> JsValue;
    fn relift_fullscreen_targets(rects: js_sys::Float32Array);
    fn relift_store_put(path: &str, bytes: js_sys::Uint8Array);
    fn relift_store_delete(path: &str);
    fn relift_store_commit(entries: js_sys::Array) -> js_sys::Promise;
    fn relift_build(
        name: &str,
        bytes: js_sys::Uint8Array,
        on: JsValue,
        jobs: u32,
        project_files: Option<js_sys::Array>,
        project_guest: Option<String>,
        originals: JsValue,
        project_kind: &str,
        manual: bool,
    ) -> JsValue;
    fn relift_build_control(control: &JsValue, paused: u32, stopped: u32);
    fn relift_build_held(control: &JsValue) -> bool;
    fn relift_exec(args: js_sys::Array, cwd: JsValue, files: js_sys::Array, done: JsValue);
    fn relift_test_run_target(name: &str, left: f32, top: f32, right: f32, bottom: f32);
    fn relift_component_notices(component: &str, done: JsValue, guest: Option<&str>);
}

pub(super) async fn pause_pick() {
    let _ = wasm_bindgen_futures::JsFuture::from(relift_pick_yield()).await;
}

pub(crate) fn component_notices(
    component: &str,
    guest: Option<&str>,
    done: impl FnOnce(Option<String>) + 'static,
) {
    let reply = Closure::once_into_js(move |value: JsValue| done(value.as_string()));
    relift_component_notices(component, reply, guest);
}

pub(super) fn test_run_target(name: &str, rect: egui::Rect) {
    relift_test_run_target(name, rect.left(), rect.top(), rect.right(), rect.bottom());
}

/// Runs relift.wasm in the build Worker over exactly the files it is given.
pub struct WorkerExec;

fn bytes_of(value: &JsValue) -> Vec<u8> {
    js_sys::Uint8Array::new(value).to_vec()
}

impl super::Exec for WorkerExec {
    fn run(&self, job: super::ExecJob, done: super::Done) {
        let args: js_sys::Array = job.args.iter().map(|a| JsValue::from_str(a)).collect();
        let cwd = job.cwd.map_or(JsValue::NULL, |c| JsValue::from_str(&c));
        let files: js_sys::Array = job
            .files
            .iter()
            .map(|(path, bytes)| {
                let pair = js_sys::Array::of2(
                    &JsValue::from_str(path),
                    &js_sys::Uint8Array::from(bytes.as_slice()),
                );
                JsValue::from(pair)
            })
            .collect();
        let reply = Closure::once_into_js(move |result: JsValue| {
            let get = |key: &str| {
                js_sys::Reflect::get(&result, &JsValue::from_str(key)).unwrap_or(JsValue::UNDEFINED)
            };
            let written = js_sys::Array::from(&get("written"))
                .iter()
                .map(|pair| {
                    let pair = js_sys::Array::from(&pair);
                    (
                        pair.get(0).as_string().unwrap_or_default(),
                        bytes_of(&pair.get(1)),
                    )
                })
                .collect();
            done(super::ExecDone {
                code: get("code").as_f64().map(|c| c as i32),
                stdout: bytes_of(&get("stdout")),
                stderr: bytes_of(&get("stderr")),
                error: get("error").as_string(),
                written,
            });
        });
        relift_exec(args, cwd, files, reply);
    }
}

/// Builds a program in the page's Worker (relift.wasm, clang.wasm, wasm-ld.wasm).
pub struct WorkerBuilder;

struct Events {
    queue: std::sync::Arc<std::sync::Mutex<Vec<super::BuildEvent>>>,
    control: JsValue,
}

impl super::PendingBuild for Events {
    fn poll(&mut self) -> Vec<super::BuildEvent> {
        std::mem::take(&mut *self.queue.lock().unwrap_or_else(|e| e.into_inner()))
    }
    fn pause(&mut self, on: bool) {
        relift_build_control(&self.control, if on { 1 } else { 0 }, 0);
    }
    fn held(&self) -> bool {
        relift_build_held(&self.control)
    }
    fn cancel(&mut self) {
        relift_build_control(&self.control, 0, 1);
    }
}

impl super::Builder for WorkerBuilder {
    fn compiler_identity(&self) -> Option<String> {
        // One asynchronous lookup per page, shared across entries and scans.
        // Never make opening the library wait on the compiler or a network.
        thread_local! {
            static IDENTITY: std::rc::Rc<std::cell::OnceCell<String>> = {
                let value = std::rc::Rc::new(std::cell::OnceCell::new());
                let result = value.clone();
                wasm_bindgen_futures::spawn_local(async move {
                    if let Ok(digest) = compiler_identity().await {
                        if let Some(digest) = digest.as_string().filter(|s| !s.is_empty()) {
                            let _ = result.set(digest);
                        }
                    }
                });
                value
            };
        }
        IDENTITY.with(|value| value.get().cloned())
    }

    fn start(&self, call: super::BuildCall) -> Box<dyn super::PendingBuild> {
        let events: std::sync::Arc<std::sync::Mutex<Vec<super::BuildEvent>>> = Default::default();
        let sink = events.clone();
        let on = Closure::<dyn FnMut(JsValue)>::new(move |message: JsValue| {
            let get = |key: &str| {
                js_sys::Reflect::get(&message, &JsValue::from_str(key))
                    .unwrap_or(JsValue::UNDEFINED)
            };
            let event = if let Some(line) = get("log").as_string() {
                super::BuildEvent::Log(line)
            } else if get("cancelled").as_bool() == Some(true) {
                super::BuildEvent::Cancelled
            } else if let Some(why) = get("error").as_string() {
                if get("errorKind").as_string().as_deref() == Some("out-of-memory") {
                    super::BuildEvent::OutOfMemory(why)
                } else {
                    super::BuildEvent::Failed(why)
                }
            } else {
                let notices = get("notices");
                super::BuildEvent::Done {
                    compiler_sha256: get("compilerSha256").as_string().unwrap_or_default(),
                    program: bytes_of(&get("done")),
                    notices: (!notices.is_undefined() && !notices.is_null())
                        .then(|| bytes_of(&notices)),
                }
            };
            sink.lock().unwrap_or_else(|e| e.into_inner()).push(event);
        });
        let (name, bytes, project, manual) = match call.input {
            super::BuildInput::Raw {
                name,
                bytes,
                manual,
            } => (
                name,
                js_sys::Uint8Array::from(bytes.as_slice()),
                None,
                manual,
            ),
            super::BuildInput::Project(files) => {
                let entries = js_sys::Array::new();
                for (path, bytes) in files {
                    let entry = js_sys::Object::new();
                    js_sys::Reflect::set(&entry, &"path".into(), &path.into()).unwrap();
                    js_sys::Reflect::set(
                        &entry,
                        &"bytes".into(),
                        &js_sys::Uint8Array::from(bytes.as_slice()),
                    )
                    .unwrap();
                    entries.push(&entry);
                }
                (
                    "relift.toml".into(),
                    js_sys::Uint8Array::new_with_length(0),
                    Some(entries),
                    false,
                )
            }
        };
        let originals =
            js_sys::JSON::parse(&serde_json::to_string(&call.originals).unwrap()).unwrap();
        let control = relift_build(
            &name,
            bytes,
            on.as_ref().clone(),
            call.jobs,
            project,
            call.guest,
            originals,
            match call.kind {
                super::BuildKind::Game => "game",
                super::BuildKind::Library => "library",
            },
            manual,
        );
        on.forget();
        Box::new(Events {
            queue: events,
            control,
        })
    }
}

/// Runs a built program in a Worker of its own; frames come back as RGB.
pub struct WorkerPlayer;

struct Running(JsValue);

impl super::Playing for Running {
    fn frame(&mut self) -> Option<super::Frame> {
        let message = relift_run_frame(&self.0);
        if message.is_undefined() || message.is_null() {
            return None;
        }
        let get = |key: &str| {
            js_sys::Reflect::get(&message, &JsValue::from_str(key)).unwrap_or(JsValue::UNDEFINED)
        };
        let rgb = get("rgb").dyn_into::<js_sys::Uint8Array>().ok()?;
        let (width, height) = super::browser_frame_size(
            get("w").as_f64()?,
            get("h").as_f64()?,
            rgb.length() as usize,
        )?;
        Some(super::Frame {
            width,
            height,
            rgb: rgb.to_vec(),
        })
    }
    fn start_error(&self) -> Option<String> {
        relift_run_start_error(&self.0).as_string()
    }
    fn keys(&mut self, mask: u32) {
        relift_run_keys(&self.0, mask);
    }
    fn stop(&mut self) {
        relift_run_stop(&self.0);
    }
    fn view(&mut self, area: egui::Rect, pixels_per_point: f32) {
        relift_run_view(
            &self.0,
            area.min.x,
            area.min.y,
            area.max.x,
            area.max.y,
            pixels_per_point,
        );
    }
    fn overlay(&mut self) -> Option<super::OverlayUpdate> {
        let m = relift_run_overlay(&self.0);
        if m.is_undefined() || m.is_null() {
            return None;
        }
        let num = |key: &str| {
            js_sys::Reflect::get(&m, &JsValue::from_str(key))
                .ok()
                .and_then(|v| v.as_f64())
                .unwrap_or(0.) as u32
        };
        let rgba =
            js_sys::Reflect::get(&m, &JsValue::from_str("rgba")).unwrap_or(JsValue::UNDEFINED);
        Some(super::OverlayUpdate {
            width: num("width"),
            height: num("height"),
            x: num("x"),
            y: num("y"),
            w: num("w"),
            h: num("h"),
            rgba: bytes_of(&rgba),
        })
    }
    fn picture(&self) -> Option<[f32; 4]> {
        let p = relift_run_picture(&self.0);
        if p.is_undefined() || p.is_null() {
            return None;
        }
        let num = |key: &str| {
            js_sys::Reflect::get(&p, &JsValue::from_str(key))
                .ok()
                .and_then(|v| v.as_f64())
                .unwrap_or(0.) as f32
        };
        Some([num("x"), num("y"), num("w"), num("h")])
    }
}

impl super::Player for WorkerPlayer {
    fn pad(&self) -> crate::ui::padmap::PadState {
        let v = relift_pad().to_vec();
        match v[..] {
            [buttons, a, b, c, d] => crate::ui::padmap::PadState {
                buttons: buttons as u32,
                axes: [a, b, c, d],
            },
            _ => Default::default(),
        }
    }
    fn start(&self, program: Vec<u8>, files: Vec<(String, Vec<u8>)>) -> Box<dyn super::Playing> {
        let list: js_sys::Array = files
            .iter()
            .map(|(name, bytes)| {
                JsValue::from(js_sys::Array::of2(
                    &JsValue::from_str(name),
                    &js_sys::Uint8Array::from(bytes.as_slice()),
                ))
            })
            .collect();
        Box::new(Running(relift_run(
            js_sys::Uint8Array::from(program.as_slice()),
            list,
        )))
    }
}

/// Offers a file as a browser download; it never leaves the device.
pub struct DownloadSaver;

impl super::Saver for DownloadSaver {
    fn save(&self, name: &str, bytes: &[u8]) -> std::io::Result<()> {
        let fail = |e: JsValue| std::io::Error::other(format!("{e:?}"));
        let array = js_sys::Uint8Array::from(bytes);
        let parts = js_sys::Array::of1(&array);
        let blob = web_sys::Blob::new_with_u8_array_sequence(&parts).map_err(fail)?;
        let url = web_sys::Url::create_object_url_with_blob(&blob).map_err(fail)?;
        let document = web_sys::window()
            .and_then(|w| w.document())
            .ok_or_else(|| std::io::Error::other("No page."))?;
        let link: web_sys::HtmlAnchorElement = document
            .create_element("a")
            .map_err(fail)?
            .dyn_into()
            .map_err(|_| std::io::Error::other("No link."))?;
        link.set_href(&url);
        link.set_download(name);
        link.click();
        let _ = web_sys::Url::revoke_object_url(&url);
        Ok(())
    }
}

/// Asks this browser to keep the site's data, and drops the cached build tools.
pub struct BrowserSite;

impl super::Site for BrowserSite {
    fn persist(&self) {
        if let Some(window) = web_sys::window() {
            let storage = window.navigator().storage();
            if let Ok(promise) = storage.persist() {
                wasm_bindgen_futures::spawn_local(async move {
                    let _ = wasm_bindgen_futures::JsFuture::from(promise).await;
                });
            }
        }
    }
    fn clear_cache(&self) {
        relift_clear_cache();
    }
    fn game_data(&self, program: Vec<u8>, done: super::GameDataDone) {
        let read = relift_game_data(js_sys::Uint8Array::from(program.as_slice()));
        wasm_bindgen_futures::spawn_local(async move {
            done(
                wasm_bindgen_futures::JsFuture::from(read)
                    .await
                    .map(|list| file_entries(&list))
                    .map_err(|error| std::io::Error::other(format!("{error:?}"))),
            );
        });
    }
}

/// Project files kept in the page's OPFS so they survive a reload.
pub struct OpfsStore;

impl super::Store for OpfsStore {
    fn commit(&self, changes: &[super::FileChange], done: super::CommitDone) {
        let entries: js_sys::Array = changes
            .iter()
            .map(|(path, bytes)| {
                let data = bytes
                    .as_deref()
                    .map_or(JsValue::NULL, |b| js_sys::Uint8Array::from(b).into());
                JsValue::from(js_sys::Array::of2(
                    &JsValue::from_str(&path.to_string_lossy()),
                    &data,
                ))
            })
            .collect();
        let commit = relift_store_commit(entries);
        wasm_bindgen_futures::spawn_local(async move {
            done(
                wasm_bindgen_futures::JsFuture::from(commit)
                    .await
                    .map(|_| ())
                    .map_err(|error| std::io::Error::other(format!("{error:?}"))),
            );
        });
    }
    fn put(&self, path: &std::path::Path, bytes: &[u8]) {
        relift_store_put(&path.to_string_lossy(), js_sys::Uint8Array::from(bytes));
    }
    fn delete(&self, path: &std::path::Path) {
        relift_store_delete(&path.to_string_lossy());
    }
}

/// What OPFS held when the page loaded, as (path, bytes).
pub fn stored() -> Vec<(String, Vec<u8>)> {
    let Some(window) = web_sys::window() else {
        return Vec::new();
    };
    let list = js_sys::Reflect::get(&window, &JsValue::from_str("RELIFT_STORED"))
        .unwrap_or(JsValue::UNDEFINED);
    if list.is_undefined() {
        return Vec::new();
    }
    file_entries(&list)
}

fn file_entries(list: &JsValue) -> Vec<(String, Vec<u8>)> {
    js_sys::Array::from(list)
        .iter()
        .map(|pair| {
            let pair = js_sys::Array::from(&pair);
            (
                pair.get(0).as_string().unwrap_or_default(),
                bytes_of(&pair.get(1)),
            )
        })
        .collect()
}

/// Fullscreen for the page's canvas, which keeps the picture's aspect inside it.
pub struct BrowserDisplay;

impl super::present::Presenter for BrowserDisplay {
    fn gpu_path(&self) -> super::present::GpuPath {
        super::present::chosen()
    }
}

impl super::Display for BrowserDisplay {
    fn playing(&self, on: bool) {
        relift_set_running(on);
    }
    fn window_fullscreen(&self) -> bool {
        relift_window_fullscreen()
    }
    fn fullscreen_targets(&self, rects: &[egui::Rect]) {
        let flat: Vec<f32> = rects
            .iter()
            .flat_map(|r| [r.min.x, r.min.y, r.max.x, r.max.y])
            .collect();
        relift_fullscreen_targets(js_sys::Float32Array::from(flat.as_slice()));
    }
    fn toggle_fullscreen(&self) {
        relift_toggle_fullscreen();
    }
}

/// Sound through the page's AudioWorklet (web/audio.js); the engine starts on the Run click.
#[derive(Default)]
pub struct BrowserAudio(super::AudioState);

impl super::Audio for BrowserAudio {
    fn start(&self) {
        relift_audio_start();
        relift_audio_volume(self.0.volume());
        relift_audio_muted(self.0.muted());
        self.0.start();
    }
    fn started(&self) -> bool {
        self.0.started()
    }
    fn set_volume(&self, volume: f32) {
        self.0.set_volume(volume);
        relift_audio_volume(self.0.volume());
    }
    fn volume(&self) -> f32 {
        self.0.volume()
    }
    fn set_muted(&self, muted: bool) {
        self.0.set_muted(muted);
        relift_audio_muted(muted);
    }
    fn muted(&self) -> bool {
        self.0.muted()
    }
}
