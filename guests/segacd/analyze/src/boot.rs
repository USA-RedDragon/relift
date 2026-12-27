//! The sub BIOS image, recovered by running the main boot code that writes
//! it into PRG-RAM concretely on the lifted blocks with the shared runner
//! ([`relift_discover::upload`]). The watched window is all 512 KiB of
//! PRG-RAM; the main CPU reaches it through the 128 KiB window at
//! `$020000`, whose bank is bits 6-7 of `$A12003`. The gate array
//! registers at `$A12000-$A1203F` read back what was written, with SBRQ
//! granted as soon as it is asked for and RET set in `$A12003`; the image
//! is taken when SRES in `$A12001` releases the sub CPU, and again when
//! the writer ends. Decompression needs no pattern: the decoder runs as it
//! would on the console.
//!
//! A frame that writes the window with the bank unknown writes nothing,
//! so the runner moves to its callers until one sets the bank. Only when
//! no run makes an image that way is the power-on bank 0 assumed.

use relift_cpu_m68k::{RESET, STOP, TAS, regs};
use relift_discover::upload::{self, Bytes, Map, Upload};
use relift_ir::interp::State;

use crate::arch::{BIOS_LEN, M68k, MAIN_WORD_RAM, PRG_RAM_LEN, PRG_WINDOW};
use crate::engine::Engine;

pub use relift_discover::upload::Run;

const SENT: u64 = 0xFF_FFF0;

/// The gate array's main-side registers.
pub const GATE: u32 = 0xA1_2000;

/// When the image was taken.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Moment {
    /// The main CPU let the sub CPU out of reset (SRES set in `$A12001`).
    SubRelease,
    /// The writer returned (or ran out of steps) with this image.
    End,
}

impl Moment {
    /// The name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Moment::SubRelease => "sub-release",
            Moment::End => "end",
        }
    }
}

struct Boot<'r> {
    bios: &'r [u8],
    gate: [u8; 0x40],
    bank: Option<u32>,
    vdp: u8,
}

impl Map for Boot<'_> {
    type Moment = Moment;

    fn end(&self) -> Moment {
        Moment::End
    }

    fn addr(&self, a: u32) -> u32 {
        a & 0xFF_FFFF
    }

    fn rom(&self, a: u32) -> Option<u8> {
        (a < BIOS_LEN).then(|| self.bios.get(a as usize).copied())?
    }

    fn ram_len(&self) -> usize {
        0x1_0000 + (MAIN_WORD_RAM.1 - MAIN_WORD_RAM.0) as usize
    }

    fn ram(&self, a: u32) -> Option<usize> {
        if a >= 0xE0_0000 {
            return Some((a & 0xFFFF) as usize);
        }
        (MAIN_WORD_RAM.0..MAIN_WORD_RAM.1)
            .contains(&a)
            .then(|| 0x1_0000 + (a - MAIN_WORD_RAM.0) as usize)
    }

    fn window_len(&self) -> usize {
        PRG_RAM_LEN as usize
    }

    fn window(&self, a: u32) -> Option<usize> {
        if !(PRG_WINDOW.0..PRG_WINDOW.1).contains(&a) {
            return None;
        }
        let bank = self.bank?;
        Some((bank * 0x2_0000 + (a - PRG_WINDOW.0)) as usize)
    }

    fn device_read(&mut self, a: u32) -> Option<u8> {
        match a {
            0xA1_2003 => Some(self.gate[3] | 1),
            0xA1_2000..=0xA1_203F => Some(self.gate[(a - GATE) as usize]),
            0xA1_1100 | 0xA1_1101 => Some(0),
            0xC0_0004..=0xC0_0007 => {
                self.vdp ^= 1;
                Some(if a & 1 == 0 {
                    0x34
                } else if self.vdp == 1 {
                    0x08
                } else {
                    0
                })
            }
            0xC0_0008..=0xC0_000F => Some(0),
            0xA1_0001 => Some(0x80),
            0xA1_0000..=0xA1_001F => Some(0),
            0xA0_4000..=0xA0_5FFF => Some(0),
            _ => None,
        }
    }

    fn device_write(&mut self, a: u32, v: u8) -> Option<Moment> {
        if !(GATE..GATE + 0x40).contains(&a) {
            return None;
        }
        let i = (a - GATE) as usize;
        let was = self.gate[i];
        self.gate[i] = v;
        match i {
            1 if v & 1 == 1 && was & 1 == 0 => Some(Moment::SubRelease),
            3 => {
                self.bank = Some(u32::from(v >> 6));
                None
            }
            _ => None,
        }
    }

    fn intrinsic(
        name: &'static str,
        args: &[u128],
        mem: &mut dyn Bytes,
    ) -> Result<u128, Option<String>> {
        match name {
            RESET => Ok(0),
            TAS => {
                let a = args.first().copied().unwrap_or(0) as u32;
                let v = mem.rbyte(a).ok_or(None)?;
                mem.wbyte(a, v | 0x80);
                Ok(u128::from(v))
            }
            STOP => Err(Some("stopped".into())),
            _ => Err(None),
        }
    }

    fn sentinel(&self) -> u64 {
        SENT
    }

    fn start(&self, st: &mut State, write: &mut dyn FnMut(u32, u8)) {
        st.regs[regs::S.index()] = 1;
        st.regs[regs::IPL.index()] = 7;
        let sp: u32 = 0xFF_FE00 - 4;
        st.regs[regs::ISP.index()] = u128::from(sp);
        for (k, b) in (SENT as u32).to_be_bytes().iter().enumerate() {
            write(sp + k as u32, *b);
        }
    }

    fn next(&self, next: u64) -> u64 {
        next & 0xFF_FFFF
    }
}

/// Runs every frame that writes PRG-RAM, walking up to callers when a
/// frame cannot run alone; with the bank unknown first, then, if that made
/// no image, from the power-on bank 0. The flag says whether bank 0 was
/// assumed.
pub(crate) fn recover(
    arch: &M68k,
    eng: &Engine<'_>,
    bios: &[u8],
) -> (Vec<Run>, Vec<Upload<Moment>>, bool) {
    let mk = |bank: Option<u32>| {
        move || Boot {
            bios,
            gate: [0; 0x40],
            bank,
            vdp: 0,
        }
    };
    let (runs, ups) = upload::recover(arch, eng, regs::DECLS.len(), &mk(None), None);
    if !ups.is_empty() {
        return (runs, ups, false);
    }
    let (mut more, ups) = upload::recover(arch, eng, regs::DECLS.len(), &mk(Some(0)), None);
    let mut all = runs;
    let base = all.len();
    all.append(&mut more);
    let ups = ups
        .into_iter()
        .map(|mut u| {
            u.run += base;
            u
        })
        .collect();
    (all, ups, true)
}
