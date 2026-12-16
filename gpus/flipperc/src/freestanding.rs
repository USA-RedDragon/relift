//! The host owns the heap. A panic cannot unwind through a C callback.
use super::{Copy, Draw};
use alloc::string::String;
use core::alloc::{GlobalAlloc, Layout};
use core::ffi::{c_int, c_void};
use core::ptr;

unsafe extern "C" {
    fn posix_memalign(out: *mut *mut c_void, alignment: usize, size: usize) -> c_int;
    fn free(ptr: *mut c_void);
    fn abort() -> !;
}

#[global_allocator]
static HEAP: HostHeap = HostHeap;
struct HostHeap;

// SAFETY: the host's aligned allocator is thread-safe and paired with free.
unsafe impl GlobalAlloc for HostHeap {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let mut p = ptr::null_mut();
        let align = layout.align().max(size_of::<*mut c_void>());
        // SAFETY: the output slot is live and alignment is a power of two
        // SAFETY: no smaller than a pointer. Layout has nonzero size.
        if unsafe { posix_memalign(&mut p, align, layout.size()) } == 0 {
            p.cast()
        } else {
            ptr::null_mut()
        }
    }

    unsafe fn dealloc(&self, p: *mut u8, _: Layout) {
        // SAFETY: the caller returns a live allocation from posix_memalign.
        unsafe { free(p.cast()) }
    }
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    // SAFETY: abort takes no arguments and never returns.
    unsafe { abort() }
}

pub(super) fn guard<T>(call: impl FnOnce() -> T) -> Result<T, String> {
    Ok(call())
}

pub(super) fn trace_copy(_: &Copy) {}
pub(super) fn trace_draw(_: &Draw) {}
