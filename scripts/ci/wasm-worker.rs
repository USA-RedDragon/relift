#![no_std]

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    core::arch::wasm32::unreachable()
}

/// The test host passes a live, aligned range of shared u32 values.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn worker_sum(values: *const u32, count: usize) -> u32 {
    let values = unsafe { core::slice::from_raw_parts(values, count) };
    values.iter().copied().sum()
}
