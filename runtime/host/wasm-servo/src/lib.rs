//! Native imports for an embedder running one trusted wasm-bindgen package.
//! This is not a sandbox. Never install it in a general-purpose browser.

pub use servo;

/// Install once before creating Servo. The containing process must enforce
/// its package boundary independently of response headers and isolation.
///
/// # Safety
/// Only trusted code may run in this process, including subresources, frames
/// and workers. Link the matching generated imports and lifted module.
pub unsafe fn install() -> Result<(), &'static str> {
    script_bindings::interface::GLOBAL_INITIALIZER
        .set(|cx, global| {
            // SAFETY: the native entry point has the SpiderMonkey JSNative ABI.
            unsafe {
                js::rust::wrappers2::JS_DefineFunction(
                    cx,
                    global,
                    c"reliftNative".as_ptr(),
                    Some(rl_entry),
                    3,
                    0,
                );
            }
        })
        .map_err(|_| "Servo global initializer already installed")
}

use js::jsapi::{CallArgs, JSContext};
use js::jsval::{JSVal, NullValue};
use js::rooted;
use std::ptr::{self, NonNull};
unsafe extern "C" {
    fn bridge_run(
        mem: *mut u8,
        len: usize,
        boxp: *mut u8,
        cx: *mut JSContext,
        vp: *mut JSVal,
        cb: unsafe extern "C" fn(*mut JSContext, *mut JSVal) -> bool,
    ) -> i32;
}
unsafe extern "C" fn rl_callback(raw: *mut JSContext, vp: *mut JSVal) -> bool {
    unsafe {
        let mut cx = js::context::JSContext::from_ptr(NonNull::new(raw).unwrap());
        let cx = &mut cx;
        let args = CallArgs::from_vp(vp, 3);
        rooted!(&in(cx) let obj=args.get(2).to_object());
        rooted!(&in(cx) let mut val=NullValue());
        js::rust::wrappers2::JS_CallFunctionName(
            cx,
            obj.handle(),
            c"invoke".as_ptr(),
            &js::jsapi::HandleValueArray::empty(),
            val.handle_mut(),
        )
    }
}
unsafe extern "C" fn rl_entry(cx: *mut JSContext, argc: u32, vp: *mut JSVal) -> bool {
    unsafe {
        let args = CallArgs::from_vp(vp, argc);
        if argc != 3 || !(0..3).all(|i| args.get(i).is_object()) {
            return false;
        }
        let mut data = [ptr::null_mut(); 2];
        let mut len = [0usize; 2];
        for i in 0..2 {
            let obj = args.get(i as u32).to_object();
            if js::jsapi::UnwrapUint8Array(obj).is_null() {
                return false;
            }
            let mut shared = false;
            js::glue::GetUint8ArrayLengthAndData(obj, &mut len[i], &mut shared, &mut data[i]);
            if !shared || data[i].is_null() {
                return false;
            }
        }
        if len[1] < 256 || len[0] % 65536 != 0 || data[1].align_offset(8) != 0 {
            return false;
        }
        let rc = bridge_run(data[0], len[0], data[1], cx, vp, rl_callback);
        args.rval().set(js::jsval::Int32Value(rc));
        rc >= 0
    }
}
