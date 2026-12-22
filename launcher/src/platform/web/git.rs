//! Anonymous checkout through the page, delivered only to the source picker.
use super::StagedPicker;
use std::sync::{Arc, Weak};
use wasm_bindgen::prelude::*;
use wasm_bindgen::JsCast;

thread_local! {
    static PICKER: std::cell::RefCell<Weak<StagedPicker>> = const { std::cell::RefCell::new(Weak::new()) };
}

pub(crate) fn register(picker: &Arc<StagedPicker>) {
    PICKER.with(|slot| slot.replace(Arc::downgrade(picker)));
}

#[wasm_bindgen(module = "/web/bridge.js")]
extern "C" {
    #[wasm_bindgen(catch)]
    async fn relift_git_project(url: &str) -> Result<JsValue, JsValue>;
}

/// Called by the page after launcher startup. Resolves to the pinned HEAD.
#[wasm_bindgen]
pub async fn import_git_project(url: String) -> Result<String, JsValue> {
    let picker = PICKER.with(|slot| slot.borrow().clone());
    let (commit, tree) = fetch(&url).await?;
    picker
        .upgrade()
        .ok_or("No active launcher")?
        .queue_git(tree)?;
    Ok(commit)
}

pub(super) fn pick(url: String, deliver: super::super::DeliverGit) {
    wasm_bindgen_futures::spawn_local(async move {
        let result = fetch(&url).await.map(|(_, tree)| tree).map_err(|error| {
            error
                .as_string()
                .or_else(|| {
                    js_sys::Reflect::get(&error, &"message".into())
                        .ok()?
                        .as_string()
                })
                .unwrap_or_else(|| "Could not fetch the Git project.".into())
        });
        deliver(result);
    });
}

async fn fetch(url: &str) -> Result<(String, super::super::GitTree), JsValue> {
    let project = relift_git_project(url).await?;
    let get = |obj: &JsValue, key: &str| js_sys::Reflect::get(obj, &key.into());
    let commit = get(&project, "commit")?
        .as_string()
        .ok_or("Missing Git commit")?;
    let entries = get(&project, "projectFiles")?.dyn_into::<js_sys::Array>()?;
    let mut tree = Vec::new();
    for entry in entries.iter() {
        let path = get(&entry, "path")?.as_string().ok_or("Invalid Git path")?;
        let bytes = get(&entry, "bytes")?.dyn_into::<js_sys::Uint8Array>()?;
        tree.push((path, bytes.to_vec()));
    }
    Ok((commit, tree))
}
