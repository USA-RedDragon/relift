//! The Activity lives only for this run of android_main, not the entire process.
use jni::{jni_sig, jni_str, objects::JObject, vm::JavaVM};
use std::{io, path::PathBuf, sync::Mutex};
use winit::platform::android::activity::AndroidApp;
static APP: Mutex<Option<AndroidApp>> = Mutex::new(None);
pub fn start(app: AndroidApp) {
    *APP.lock().unwrap() = Some(app);
}
pub fn stop() {
    *APP.lock().unwrap() = None;
}
pub fn root() -> Option<PathBuf> {
    APP.lock().unwrap().as_ref()?.internal_data_path()
}
fn activity<T>(
    f: impl FnOnce(&mut jni::Env<'_>, &JObject<'_>) -> jni::errors::Result<T>,
) -> io::Result<T> {
    let app = APP
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| io::Error::other("Launcher closed."))?;
    // SAFETY: AndroidApp owns the VM and the global Activity reference during this call.
    let vm = unsafe { JavaVM::from_raw(app.vm_as_ptr().cast()) };
    vm.attach_current_thread(|env| -> jni::errors::Result<T> {
        let activity = unsafe { JObject::from_raw(env, app.activity_as_ptr().cast()) };
        f(env, &activity)
    })
    .map_err(|e| io::Error::other(e.to_string()))
}
pub fn button() -> i32 {
    activity(|env, a| {
        env.call_method(a, jni_str!("takeButton"), jni_sig!("()I"), &[])?
            .i()
    })
    .unwrap_or_default()
}
struct Stream(jni::refs::Global<JObject<'static>>);
pub fn open(url: &str, offset: u64) -> Result<Box<dyn io::Read + Send>, String> {
    stream(url, offset, false)
}
pub fn release_page(url: &str) -> Result<Box<dyn io::Read + Send>, String> {
    stream(url, 0, true)
}
fn stream(url: &str, offset: u64, page: bool) -> Result<Box<dyn io::Read + Send>, String> {
    if !url.starts_with("https://") || offset > i64::MAX as u64 {
        return Err("Expected a secure download.".into());
    }
    activity(|env, a| {
        let address = env.new_string(url)?;
        let body = env
            .call_method(
                a,
                jni_str!("openDownload"),
                jni_sig!("(Ljava/lang/String;JZ)Ljava/io/InputStream;"),
                &[
                    jni::JValue::Object(&address),
                    jni::JValue::Long(offset as i64),
                    jni::JValue::Bool(page),
                ],
            )?
            .l()?;
        Ok(Box::new(Stream(env.new_global_ref(&body)?)) as Box<dyn io::Read + Send>)
    })
    .map_err(|e| format!("Could not connect to GitHub Releases: {e}"))
}
impl io::Read for Stream {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() {
            return Ok(0);
        }
        activity(|env, _| {
            let data = env.new_byte_array(out.len().min(65536))?;
            let n = env
                .call_method(
                    &self.0,
                    jni_str!("read"),
                    jni_sig!("([B)I"),
                    &[jni::JValue::Object(&data)],
                )?
                .i()?
                .max(0) as usize;
            if n != 0 {
                out[..n].copy_from_slice(&env.convert_byte_array(&data)?[..n]);
            }
            Ok(n)
        })
    }
}
impl Drop for Stream {
    fn drop(&mut self) {
        let _ = activity(|env, _| {
            env.call_method(&self.0, jni_str!("close"), jni_sig!("()V"), &[])?
                .v()
        });
    }
}
pub fn install() -> io::Result<()> {
    activity(|env, a| {
        env.call_method(a, jni_str!("installUpdate"), jni_sig!("()V"), &[])?
            .v()
    })
}
