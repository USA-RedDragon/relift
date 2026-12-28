//! Cartridge-only ABI for devices that expose the Game Boy cartridge bus.

use rustyboi_core_lib::{cartridge::Cartridge, memory::Addressable};
use std::ptr;

fn mapped(address: u16) -> bool {
    address < 0x8000 || (0xa000..0xc000).contains(&address)
}

/// Opens a cartridge from raw bytes, returning null for an unsupported image.
///
/// # Safety
/// `rom` must point to `len` readable bytes if not null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_open(rom: *const u8, len: usize) -> *mut Cartridge {
    if rom.is_null() || !(0x150..=0x80_0000).contains(&len) {
        return ptr::null_mut();
    }
    let bytes = unsafe { std::slice::from_raw_parts(rom, len) };
    if !matches!(bytes[0x147], 0x20 | 0xff) {
        return ptr::null_mut();
    }
    let Ok(mut cart) = Cartridge::from_bytes(bytes) else {
        return ptr::null_mut();
    };
    if cart.is_unlicensed() || cart.cartridge_type_byte() != bytes[0x147] {
        return ptr::null_mut();
    }
    cart.set_host_managed_saves(true);
    Box::into_raw(Box::new(cart))
}

/// Releases a cartridge.
///
/// # Safety
/// `cart` must be null or an owned pointer returned by `rlgbcart_open`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_close(cart: *mut Cartridge) {
    if !cart.is_null() {
        drop(unsafe { Box::from_raw(cart) });
    }
}

/// Resets volatile mapper state and leaves persistent storage intact.
///
/// # Safety
/// `cart` must be a live, exclusive cartridge handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_reset(cart: *mut Cartridge) {
    unsafe { &mut *cart }.reset();
}

/// Reads one cartridge bus byte; other device addresses return open bus.
///
/// # Safety
/// `cart` must be a live cartridge handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_read(cart: *const Cartridge, address: u16) -> u8 {
    if mapped(address) {
        unsafe { &*cart }.read(address)
    } else {
        0xff
    }
}

/// Writes one cartridge bus byte and reports an observable SRAM change.
///
/// # Safety
/// `cart` must be a live, exclusive cartridge handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_write(cart: *mut Cartridge, address: u16, value: u8) -> bool {
    if !mapped(address) {
        return false;
    }
    let cart = unsafe { &mut *cart };
    if address < 0xa000 {
        cart.write(address, value);
        return false;
    }
    let old = cart.read(address);
    cart.write(address, value);
    old != cart.read(address)
}

/// Returns the writable SRAM image and puts its length in `len`.
///
/// # Safety
/// `cart` must be live and exclusive, and `len` writable. The returned bytes
/// may not be accessed during another call or after reset or close.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlgbcart_sram(cart: *mut Cartridge, len: *mut usize) -> *mut u8 {
    let bytes = unsafe { &mut *cart }.save_ram_mut();
    unsafe { len.write(bytes.len()) };
    bytes.as_mut_ptr()
}
