//! The Dreamcast map of the concrete runs ([`relift_discover::upload`]): the
//! frames that write the first 64 KiB of system RAM run on the lifted
//! blocks until they return, and the RAM they leave is the code the boot
//! ROM copied there. No device is stubbed: a run that reads one stops and
//! is reported with the address.

use relift_cpu_sh::{CACHE, PREF, SLEEP, regs};
use relift_discover::upload::{Bytes, Map};
use relift_ir::interp::State;

use crate::arch::{COPY_LEN, COPY_WINDOW, RAM_BASE, RAM_LEN, ROM_WINDOW, phys, ram_phys};

/// The physical start of the window the copied code lands in.
pub const WINDOW: u32 = COPY_WINDOW;

/// The bytes of the window.
pub const WINDOW_LEN: u32 = COPY_LEN;

const SENT: u64 = 0xFFFF_FFF0;
const STACK: u32 = 0x8CFF_F000;

/// When an image was taken.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Moment {
    /// The writer returned (or ran out of steps) with this image.
    End,
}

#[derive(Clone)]
pub(crate) struct Dc<'r> {
    pub rom: &'r [u8],
}

impl Map for Dc<'_> {
    type Moment = Moment;

    fn end(&self) -> Moment {
        Moment::End
    }

    fn addr(&self, a: u32) -> u32 {
        a
    }

    fn rom(&self, a: u32) -> Option<u8> {
        let p = phys(a)?;
        (p < ROM_WINDOW)
            .then(|| self.rom.get(p as usize).copied())
            .flatten()
    }

    fn ram_len(&self) -> usize {
        RAM_LEN as usize
    }

    fn ram(&self, a: u32) -> Option<usize> {
        let r = ram_phys(a)?;
        (r >= WINDOW + WINDOW_LEN).then(|| (r - RAM_BASE) as usize)
    }

    fn window_len(&self) -> usize {
        WINDOW_LEN as usize
    }

    fn window(&self, a: u32) -> Option<usize> {
        let r = ram_phys(a)?;
        (r < WINDOW + WINDOW_LEN).then(|| (r - WINDOW) as usize)
    }

    fn device_read(&mut self, _a: u32) -> Option<u8> {
        None
    }

    fn device_write(&mut self, _a: u32, _v: u8) -> Option<Moment> {
        None
    }

    fn intrinsic(
        name: &'static str,
        _args: &[u128],
        _mem: &mut dyn Bytes,
    ) -> Result<u128, Option<String>> {
        match name {
            PREF | CACHE => Ok(0),
            SLEEP => Err(Some("stopped".into())),
            _ => Err(None),
        }
    }

    fn sentinel(&self) -> u64 {
        SENT
    }

    fn start(&self, st: &mut State, _write: &mut dyn FnMut(u32, u8)) {
        st.regs[regs::PR.index()] = u128::from(SENT as u32);
        st.regs[regs::SP.index()] = u128::from(STACK);
        st.regs[regs::MD.index()] = 1;
        st.regs[regs::BL.index()] = 1;
        st.regs[regs::IMASK.index()] = 15;
        st.regs[regs::FPSCR.index()] = u128::from(relift_cpu_sh::FPSCR_RESET);
    }

    fn next(&self, next: u64) -> u64 {
        next & 0xFFFF_FFFF
    }
}
