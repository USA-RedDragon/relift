use super::{read_pack, PackError};
use crate::toolchain::Error;
use js_sys::{Function, Promise, Uint8Array};
use wasm_bindgen::{prelude::*, JsCast};
use wasm_bindgen_futures::JsFuture;

/// The page already owns this Wasm instance; do not start a second launcher
/// inside the build worker. The callback only supplies raw response bytes.
#[wasm_bindgen]
pub async fn read_notice_pack(
    component: String,
    read: Function,
    expected_guest: Option<String>,
) -> Result<String, JsValue> {
    let notices = read_pack(&component, expected_guest.as_deref(), |path, max| {
        let read = &read;
        async move {
            let io = || Error::Io(format!("could not read {path}"));
            let reply = read
                .call2(
                    &JsValue::UNDEFINED,
                    &JsValue::from_str(&path),
                    &JsValue::from_f64(max as f64),
                )
                .map_err(|_| io())?
                .dyn_into::<Promise>()
                .map_err(|_| io())?;
            let reply = JsFuture::from(reply).await.map_err(|_| io())?;
            if reply.is_null() {
                return Ok(None);
            }
            let bytes = reply.dyn_into::<Uint8Array>().map_err(|_| io())?;
            if bytes.length() as usize > max {
                return Err(PackError::Limit);
            }
            Ok(Some(bytes.to_vec()))
        }
    })
    .await
    .map_err(|e| JsValue::from_str(&e.to_string()))?;
    serde_json::to_string(&notices).map_err(|e| JsValue::from_str(&e.to_string()))
}
