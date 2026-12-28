//! The Z80 RAM images the 68000 uploads, recovered by running each frame
//! that writes the Z80 window concretely on the lifted blocks with the
//! shared runner ([`relift_discover::upload`]): from its entry with the
//! constant arguments of its context, unknown slots at zero, until it
//! returns. A run that needs anything it cannot know (an unknown RAM byte,
//! a Z80 byte not yet written, a device read with no stub, an exception)
//! moves to the frames of its callers. Compression needs no pattern: the
//! decoder runs as it would on the console.

use relift_cpu_m68k::{RESET, STOP, TAS, regs};
use relift_discover::upload::{self, Bytes, Map, Upload};
use relift_ir::interp::State;

use crate::arch::M68k;
use crate::engine::{Access, Engine};
use std::collections::BTreeSet;

pub use relift_discover::upload::Run;

const SENT: u64 = 0xFF_FFF0;

/// When the image was taken.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Moment {
    /// The 68000 let the Z80 out of reset.
    ResetRelease,
    /// The 68000 gave the Z80 its bus back.
    BusRelease,
    /// The writer returned (or ran out of steps) with this image.
    End,
}

impl Moment {
    /// The name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Moment::ResetRelease => "reset-release",
            Moment::BusRelease => "bus-release",
            Moment::End => "end",
        }
    }
}

struct Genesis<'r> {
    rom: &'r [u8],
    vdp: u8,
    reset_held: bool,
}

impl Map for Genesis<'_> {
    type Moment = Moment;

    fn end(&self) -> Moment {
        Moment::End
    }

    fn addr(&self, a: u32) -> u32 {
        a & 0xFF_FFFF
    }

    fn rom(&self, a: u32) -> Option<u8> {
        if (a as usize) < self.rom.len() && a < 0x40_0000 {
            return Some(self.rom[a as usize]);
        }
        None
    }

    fn ram_len(&self) -> usize {
        0x1_0000
    }

    fn ram(&self, a: u32) -> Option<usize> {
        (a >= 0xE0_0000).then_some((a & 0xFFFF) as usize)
    }

    fn window_len(&self) -> usize {
        0x2000
    }

    fn window(&self, a: u32) -> Option<usize> {
        (0xA0_0000..0xA0_4000)
            .contains(&a)
            .then_some((a & 0x1FFF) as usize)
    }

    fn device_read(&mut self, a: u32) -> Option<u8> {
        match a {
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
            0xA1_0001 => Some(0xA0),
            0xA1_0000..=0xA1_001F => Some(0),
            0xA0_4000..=0xA0_5FFF => Some(0),
            _ => None,
        }
    }

    fn device_read_at(&mut self, pc: u32, a: u32, startup: bool) -> Option<u8> {
        if self.reset_held && (a & 0xFFFF01) == 0xA11100 {
            let bytes = self.rom.get(pc as usize..)?;
            return relift_cpu_m68k::absolute_byte_test(bytes, a, 0).then_some(1);
        }
        if startup { None } else { self.device_read(a) }
    }

    fn startup(&self) -> Option<(u32, Option<u32>)> {
        let sp = u32::from_be_bytes(self.rom.get(..4)?.try_into().ok()?);
        let pc = u32::from_be_bytes(self.rom.get(4..8)?.try_into().ok()?) & 0xFF_FFFF;
        Some((pc, Some(sp)))
    }

    fn startup_regs(&self) -> &[usize] {
        const KNOWN: &[usize] = &[
            regs::S.0 as usize,
            regs::IPL.0 as usize,
            regs::T1.0 as usize,
        ];
        KNOWN
    }

    fn device_write(&mut self, a: u32, v: u8) -> Option<Moment> {
        if a & 0xFFFF01 == 0xA11200 {
            self.reset_held = v & 1 == 0;
        }
        match a {
            0xA1_1200 if v & 1 == 1 => Some(Moment::ResetRelease),
            0xA1_1100 if v & 1 == 0 => Some(Moment::BusRelease),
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

/// Runs every frame that writes the Z80 window, walking up to callers when
/// a frame cannot run alone.
pub(crate) fn recover(
    arch: &M68k,
    eng: &Engine<'_>,
    writes: &mut BTreeSet<Access>,
) -> (Vec<Run>, Vec<Upload<Moment>>) {
    let rom = arch.bytes();
    upload::recover_definite(
        arch,
        eng,
        regs::DECLS.len(),
        &|| Genesis {
            rom,
            vdp: 0,
            reset_held: false,
        },
        writes,
    )
}
