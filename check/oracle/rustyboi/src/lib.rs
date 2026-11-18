//! rustyboi-core as the test oracle of relift's Game Boy devices.
//!
//! relift's own C11 devices (`runtime/guests/gb`) are a port of rustyboi's
//! device behavior. This static library puts one rustyboi machine behind a C
//! ABI (`rbo.h`) so the runtime's device tests can run it beside the C
//! devices and compare them access by access: the external-CPU calls
//! (`rbo_begin` to `rbo_end`), rustyboi's own CPU (`rbo_step_native`), and a
//! snapshot of the device state (`rbo_state`). Nothing in relift links it.
//!
//! Every function takes the handle `rbo_new` returned, used by one thread
//! at a time.

use rustyboi_core_lib::audio::AudioOutput;
use rustyboi_core_lib::cartridge::Cartridge;
use rustyboi_core_lib::cpu::bus::ExtBusState;
use rustyboi_core_lib::gb::{GB, Hardware};
use rustyboi_core_lib::input::ButtonState;
use std::sync::{Arc, Mutex};

/// Creation flag: seed the post-boot state with the boot program's residue.
const NEW_BOOT_RESIDUE: u32 = 1;
/// Creation flag: the cartridge's SRAM chip select is decoded lazily.
const NEW_LAZY_SRAM_CS: u32 = 2;

/// Bytes of an RGB888 frame.
const FRAME_BYTES: usize = 160 * 144 * 3;

/// The CPU registers; the layout of `rbo_regs`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RboRegs {
    pub a: u8,
    pub f: u8,
    pub b: u8,
    pub c: u8,
    pub d: u8,
    pub e: u8,
    pub h: u8,
    pub l: u8,
    pub pc: u16,
    pub sp: u16,
    pub ime: u8,
}

/// The device state the comparisons read; the layout of `rbo_state`.
#[repr(C)]
pub struct RboState {
    pub now: u64,
    pub master_cc: u64,
    pub div_counter: u16,
    pub ime_delay: u8,
    pub double_speed: u8,
    pub rom_bank: u32,
    pub rom_bank0: u32,
    pub io: [u8; 256],
    pub wram: [u8; 0x2000],
    pub vram: [[u8; 0x2000]; 2],
    pub oam: [u8; 0xA0],
    pub bg_palette: [u16; 32],
    pub obj_palette: [u16; 32],
}

struct Sink(Arc<Mutex<Vec<(f32, f32)>>>);

impl AudioOutput for Sink {
    fn start(&mut self) -> Result<(), Box<dyn std::error::Error>> {
        Ok(())
    }

    fn add_samples(&mut self, samples: &[(f32, f32)]) {
        if let Ok(mut v) = self.0.lock() {
            v.extend_from_slice(samples);
        }
    }
}

/// One machine and the counters of the instruction in flight.
pub struct Rbo {
    gb: GB,
    st: ExtBusState,
    mid: bool,
    frame: Vec<u8>,
    frames: u32,
    audio: std::collections::VecDeque<(f32, f32)>,
    native_audio: Arc<Mutex<Vec<(f32, f32)>>>,
    native_on: bool,
}

fn hardware(model: u32) -> Hardware {
    match model {
        0 => Hardware::DMG,
        1 => Hardware::CGB,
        2 => Hardware::CGBE,
        3 => Hardware::AGB,
        4 => Hardware::MGB,
        6 => Hardware::DMG0,
        7 => Hardware::SGB,
        8 => Hardware::SGB2,
        9 => Hardware::CGB0,
        _ => Hardware::CGBB,
    }
}

fn fnv(bytes: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for &b in bytes {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    h
}

fn me<'a>(h: *mut Rbo) -> &'a mut Rbo {
    // SAFETY: every caller passes a live handle from `rbo_new`, one thread at a time.
    unsafe { &mut *h }
}

/// Creates a machine in the post-boot state; `model` takes the codes of
/// `rlgbd_new`, `flags` its creation flags. NULL when the image is not a
/// cartridge.
///
/// # Safety
/// `rom` must point to `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_new(model: u32, rom: *const u8, len: usize, flags: u32) -> *mut Rbo {
    if rom.is_null() {
        return std::ptr::null_mut();
    }
    // SAFETY: the caller guarantees `len` readable bytes at `rom`.
    let bytes = unsafe { std::slice::from_raw_parts(rom, len) };
    let Ok(cart) = Cartridge::from_bytes(bytes) else {
        return std::ptr::null_mut();
    };
    let mut gb = GB::new(hardware(model));
    gb.insert(cart);
    if flags & NEW_LAZY_SRAM_CS != 0 {
        gb.set_cart_sram_cs_lazy(true);
    }
    if flags & NEW_BOOT_RESIDUE != 0 {
        gb.skip_bios_with_boot_residue();
    } else {
        gb.skip_bios();
    }
    Box::into_raw(Box::new(Rbo {
        gb,
        st: ExtBusState::default(),
        mid: false,
        frame: vec![0; FRAME_BYTES],
        frames: 0,
        audio: std::collections::VecDeque::new(),
        native_audio: Arc::default(),
        native_on: false,
    }))
}

/// Frees a machine; NULL is ignored.
///
/// # Safety
/// `h` must come from `rbo_new` and not be used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_free(h: *mut Rbo) {
    if !h.is_null() {
        // SAFETY: `h` came from `Box::into_raw` in `rbo_new`.
        drop(unsafe { Box::from_raw(h) });
    }
}

/// The instruction boundary: the opcode to run, or -1 when the boundary used the step.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_begin(h: *mut Rbo) -> i32 {
    let m = me(h);
    let op = m.gb.ext_begin(&mut m.st);
    m.mid = op.is_some();
    op.map_or(-1, i32::from)
}

/// A bus read inside an instruction.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_read(h: *mut Rbo, addr: u16) -> u8 {
    let m = me(h);
    m.gb.ext_read(&mut m.st, addr)
}

/// A bus write inside an instruction.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_write(h: *mut Rbo, addr: u16, value: u8) {
    let m = me(h);
    m.gb.ext_write(&mut m.st, addr, value);
}

/// An internal M-cycle inside an instruction.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_internal(h: *mut Rbo) {
    let m = me(h);
    m.gb.ext_internal(&mut m.st);
}

/// A 16-bit increment or decrement of a register holding `pre`.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_idu(h: *mut Rbo, pre: u16) {
    let m = me(h);
    m.gb.ext_idu(&mut m.st, pre);
}

/// The end of an instruction body of `total` dots, fetch included.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_end(h: *mut Rbo, total: u32) {
    let m = me(h);
    m.gb.ext_end(&mut m.st, total);
    m.mid = false;
}

/// Runs a control instruction (STOP, HALT, DI, EI, an unused opcode): its dots, or -1.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_control(h: *mut Rbo, op: u8) -> i32 {
    let m = me(h);
    match m.gb.ext_control(&mut m.st, op) {
        Some(c) => {
            m.mid = false;
            c as i32
        }
        None => -1,
    }
}

/// 1 when a CPU read of `addr` now may see the OAM DMA rather than memory.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_dma_conflict(h: *mut Rbo, addr: u16) -> u8 {
    u8::from(me(h).gb.ext_dma_conflict(addr))
}

/// Runs the opcode `rbo_begin` returned on rustyboi's CPU; its dots.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_exec_native(h: *mut Rbo, op: u8) -> u32 {
    let m = me(h);
    let c = m.gb.ext_exec_native(&mut m.st, op);
    m.mid = false;
    c
}

/// Runs a CB-prefixed instruction whose second byte `cb` was read with `rbo_read`.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_exec_native_cb(h: *mut Rbo, cb: u8) -> u32 {
    let m = me(h);
    let c = m.gb.ext_exec_native_cb(&mut m.st, cb);
    m.mid = false;
    c
}

/// One whole instruction on rustyboi's CPU; its dots.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_step_native(h: *mut Rbo) -> u32 {
    let m = me(h);
    let on = m.native_on;
    m.gb.step_instruction(on).1
}

/// Runs the devices `dots` dots with no CPU access, between instructions.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_advance(h: *mut Rbo, dots: u64) {
    let m = me(h);
    if !m.mid {
        m.gb.ext_advance(dots);
    }
}

/// The CPU's position in master cc.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_now(h: *mut Rbo) -> u64 {
    me(h).gb.ext_now()
}

/// Copies the CPU registers into `out`.
///
/// # Safety
/// `h` must be a live handle, `out` writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_get_regs(h: *mut Rbo, out: *mut RboRegs) {
    let r = me(h).gb.get_cpu_registers();
    let v = RboRegs {
        a: r.a,
        f: r.f,
        b: r.b,
        c: r.c,
        d: r.d,
        e: r.e,
        h: r.h,
        l: r.l,
        pc: r.pc,
        sp: r.sp,
        ime: u8::from(r.ime),
    };
    // SAFETY: the caller guarantees `out` is writable.
    unsafe { out.write(v) };
}

/// Replaces the CPU registers.
///
/// # Safety
/// `h` must be a live handle, `inp` readable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_set_regs(h: *mut Rbo, inp: *const RboRegs) {
    // SAFETY: the caller guarantees `inp` is readable.
    let i = unsafe { inp.read() };
    let r = me(h).gb.cpu_registers_mut();
    (r.a, r.f, r.b, r.c, r.d, r.e, r.h, r.l) = (i.a, i.f, i.b, i.c, i.d, i.e, i.h, i.l);
    (r.pc, r.sp, r.ime) = (i.pc, i.sp, i.ime != 0);
}

/// Sets the interrupt master enable, as RETI does.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_set_ime(h: *mut Rbo, on: u8) {
    me(h).gb.cpu_registers_mut().ime = on != 0;
}

/// A read with no timing effect, after the lazy devices caught up.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_peek(h: *mut Rbo, addr: u16) -> u8 {
    let m = me(h);
    m.gb.sync_lazy_peripherals();
    m.gb.read_memory(addr)
}

/// Fills `out` with the device state, after the lazy devices caught up.
///
/// # Safety
/// `h` must be a live handle, `out` writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_state(h: *mut Rbo, out: *mut RboState) {
    let m = me(h);
    m.gb.sync_lazy_peripherals();
    let gb = &m.gb;
    // SAFETY: the caller guarantees `out` is writable; every field is plain data.
    let s = unsafe { &mut *out };
    s.now = gb.ext_now();
    s.master_cc = gb.master_cc();
    s.div_counter = gb.timer_internal_counter();
    s.ime_delay = gb.get_ime_enable_delay();
    s.double_speed =
        u8::from(gb.should_enable_cgb_features() && gb.read_memory(0xFF4D) & 0x80 != 0);
    let (b0, b1) = gb.cartridge().map_or((0, 0), |c| c.rom_bases());
    s.rom_bank = (b1 / 0x4000) as u32;
    s.rom_bank0 = (b0 / 0x4000) as u32;
    for (i, v) in s.io.iter_mut().enumerate() {
        *v = gb.read_memory(0xFF00 | i as u16);
    }
    for (i, v) in s.wram.iter_mut().enumerate() {
        *v = gb.read_memory(0xC000 + i as u16);
    }
    for (bank, out) in s.vram.iter_mut().enumerate() {
        for (i, v) in out.iter_mut().enumerate() {
            *v = gb.read_vram_bank(bank as u8, 0x8000 + i as u16);
        }
    }
    for (i, v) in s.oam.iter_mut().enumerate() {
        *v = gb.read_memory(0xFE00 + i as u16);
    }
    for i in 0..32u8 {
        s.bg_palette[i as usize] = gb.bg_palette_pair(i / 4, i % 4);
        s.obj_palette[i as usize] = gb.obj_palette_pair(i / 4, i % 4);
    }
}

/// FNV-1a of the frame the picture unit presents now (presenting clears its frame-ready flag).
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_present_hash(h: *mut Rbo) -> u64 {
    fnv(me(h).gb.get_current_frame().rgb())
}

/// Between instructions: takes the presented frame when one completed since
/// the last poll. Returns the number of frames taken so far.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_frame_poll(h: *mut Rbo) -> u32 {
    let m = me(h);
    if m.gb.get_ppu_debug_info().0.frame_ready() {
        let f = m.gb.get_current_frame();
        m.frame.copy_from_slice(f.rgb().as_slice());
        m.frames = m.frames.wrapping_add(1);
    }
    m.frames
}

/// The 160 x 144 x 3 RGB888 bytes of the last taken frame.
///
/// # Safety
/// `h` must be a live handle; the bytes live until the next poll.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_frame_rgb(h: *mut Rbo) -> *const u8 {
    me(h).frame.as_ptr()
}

/// Sets the joypad, `RLGBD_BTN_*` bits.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_set_buttons(h: *mut Rbo, mask: u8) {
    me(h).gb.set_input_state(ButtonState {
        a: mask & 0x01 != 0,
        b: mask & 0x02 != 0,
        select: mask & 0x04 != 0,
        start: mask & 0x08 != 0,
        right: mask & 0x10 != 0,
        left: mask & 0x20 != 0,
        up: mask & 0x40 != 0,
        down: mask & 0x80 != 0,
    });
}

/// Starts (nonzero) or stops collecting samples, on both CPU paths.
///
/// # Safety
/// `h` must be a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_audio_enable(h: *mut Rbo, on: u8) {
    let m = me(h);
    m.gb.ext_set_audio(on != 0);
    if on != 0 && !m.native_on {
        m.native_on =
            m.gb.enable_audio(Box::new(Sink(m.native_audio.clone())))
                .is_ok();
    } else if on == 0 {
        m.native_on = false;
        m.audio.clear();
        if let Ok(mut v) = m.native_audio.lock() {
            v.clear();
        }
    }
}

/// Moves up to `cap` sample frames into `out` as left and right floats; how many.
///
/// # Safety
/// `h` must be a live handle, `out` writable for `2 * cap` floats.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rbo_audio_take(h: *mut Rbo, out: *mut f32, cap: usize) -> usize {
    let m = me(h);
    m.audio.extend(m.gb.ext_take_samples());
    if let Ok(mut v) = m.native_audio.lock() {
        m.audio.extend(v.drain(..));
    }
    let mut n = 0;
    while n < cap {
        let Some((l, r)) = m.audio.pop_front() else {
            break;
        };
        // SAFETY: the caller guarantees room for `2 * cap` floats.
        unsafe {
            out.add(2 * n).write(l);
            out.add(2 * n + 1).write(r);
        }
        n += 1;
    }
    n
}
