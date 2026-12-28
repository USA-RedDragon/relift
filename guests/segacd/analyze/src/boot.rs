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
use relift_discover::upload::{self, Bytes, Map, ReleaseFailures, Upload};
use relift_ir::interp::State;

use crate::arch::{BIOS_LEN, IP_BASE, M68k, MAIN_WORD_RAM, PRG_RAM_LEN, PRG_WINDOW};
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

/// When the Genesis Z80 image was observed during Sega CD boot.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Z80Moment {
    /// The 68000 released Z80 reset.
    ResetRelease,
    /// The 68000 returned the bus to the running Z80.
    BusRelease,
    /// The replay ended without a release.
    End,
}

impl Z80Moment {
    /// The name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Self::ResetRelease => "reset-release",
            Self::BusRelease => "bus-release",
            Self::End => "end",
        }
    }
}

#[derive(Clone, Copy)]
enum Event {
    Boot(Moment),
    Z80(Z80Moment),
}

struct Boot<'r> {
    bios: &'r [u8],
    ip: Option<(u32, &'r [u8])>,
    gate: [u8; 0x40],
    bank: Option<u32>,
    vdp: u8,
    z80: bool,
    z80_bus_request: Option<bool>,
    z80_reset_released: Option<bool>,
}

impl Boot<'_> {
    fn bank_offset(&self, a: u32) -> Option<usize> {
        if !(PRG_WINDOW.0..PRG_WINDOW.1).contains(&a) {
            return None;
        }
        Some((self.bank? * 0x2_0000 + (a - PRG_WINDOW.0)) as usize)
    }

    fn z80_grant(&self) -> Option<bool> {
        match (self.z80_bus_request, self.z80_reset_released) {
            (Some(false), _) | (_, Some(false)) => Some(false),
            (Some(true), Some(true)) => Some(true),
            _ => None,
        }
    }
}

fn z80_ram(a: u32) -> bool {
    (0xA0_0000..0xA1_0000).contains(&a) && a & 0x4000 == 0
}

impl Map for Boot<'_> {
    type Moment = Event;

    fn end(&self) -> Event {
        if self.z80 {
            Event::Z80(Z80Moment::End)
        } else {
            Event::Boot(Moment::End)
        }
    }

    fn addr(&self, a: u32) -> u32 {
        a & 0xFF_FFFF
    }

    fn rom(&self, a: u32) -> Option<u8> {
        (a < BIOS_LEN).then(|| self.bios.get(a as usize).copied())?
    }

    fn ram_len(&self) -> usize {
        let base = 0x1_0000 + (MAIN_WORD_RAM.1 - MAIN_WORD_RAM.0) as usize;
        if self.z80 {
            base + PRG_RAM_LEN as usize
        } else {
            base
        }
    }

    fn ram(&self, a: u32) -> Option<usize> {
        if a >= 0xE0_0000 {
            return Some((a & 0xFFFF) as usize);
        }
        if (MAIN_WORD_RAM.0..MAIN_WORD_RAM.1).contains(&a) {
            return Some(0x1_0000 + (a - MAIN_WORD_RAM.0) as usize);
        }
        if self.z80 {
            return self
                .bank_offset(a)
                .map(|pos| 0x1_0000 + (MAIN_WORD_RAM.1 - MAIN_WORD_RAM.0) as usize + pos);
        }
        None
    }

    fn window_len(&self) -> usize {
        if self.z80 {
            0x2000
        } else {
            PRG_RAM_LEN as usize
        }
    }

    fn window(&self, a: u32) -> Option<usize> {
        if self.z80 {
            return (self.z80_grant() == Some(true) && z80_ram(a)).then_some((a & 0x1FFF) as usize);
        }
        self.bank_offset(a)
    }

    fn read_lane(&self, start: u32, size: usize, lane: usize) -> u32 {
        let lane = if self.z80 && z80_ram(self.addr(start)) && size > 1 {
            lane & !1
        } else {
            lane
        };
        start.wrapping_add(lane as u32)
    }

    fn store_lane(&self, start: u32, size: usize, lane: usize) -> bool {
        !self.z80 || !z80_ram(start) || size == 1 || lane.is_multiple_of(2)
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

    fn device_read_at(&mut self, pc: u32, a: u32, startup: bool) -> Option<u8> {
        if self.z80 && a & 0xFFFF00 == 0xA1_1100 {
            let bytes = if let Some((_, ip)) = self.ip
                && pc >= IP_BASE
            {
                ip.get((pc - IP_BASE) as usize..)?
            } else {
                self.bios.get(pc as usize..)?
            };
            if a & 1 == 0 && relift_cpu_m68k::absolute_byte_test(bytes, a, 0) {
                return self.z80_grant().map(|grant| u8::from(!grant));
            }
            return None;
        }
        if startup { None } else { self.device_read(a) }
    }

    fn startup(&self) -> Option<(u32, Option<u32>)> {
        if let Some((entry, _)) = self.ip {
            return Some((entry, None));
        }
        if !self.z80 {
            return None;
        }
        let sp = u32::from_be_bytes(self.bios.get(..4)?.try_into().ok()?);
        let pc = u32::from_be_bytes(self.bios.get(4..8)?.try_into().ok()?) & 0xFF_FFFF;
        Some((pc, Some(sp)))
    }

    fn startup_only(&self) -> bool {
        self.ip.is_some()
    }

    fn startup_ram(&self, write: &mut dyn FnMut(u32, u8)) {
        if let Some((_, ip)) = self.ip {
            for (i, &byte) in ip.iter().take(0x1_0000).enumerate() {
                write(IP_BASE + i as u32, byte);
            }
        }
    }

    fn startup_regs(&self) -> &[usize] {
        if self.ip.is_some() {
            return &[];
        }
        const KNOWN: &[usize] = &[
            regs::S.0 as usize,
            regs::IPL.0 as usize,
            regs::T1.0 as usize,
        ];
        KNOWN
    }

    fn device_write(&mut self, a: u32, v: u8) -> Option<Event> {
        if self.z80 {
            let active = v & 1 != 0;
            match a & 0xFFFF01 {
                0xA1_1100 => {
                    let released = self.z80_grant() == Some(true) && !active;
                    self.z80_bus_request = Some(active);
                    return released.then_some(Event::Z80(Z80Moment::BusRelease));
                }
                0xA1_1200 => {
                    let released = self.z80_reset_released == Some(false) && active;
                    self.z80_reset_released = Some(active);
                    return released.then_some(Event::Z80(Z80Moment::ResetRelease));
                }
                _ => {}
            }
        }
        if !(GATE..GATE + 0x40).contains(&a) {
            return None;
        }
        let i = (a - GATE) as usize;
        let was = self.gate[i];
        self.gate[i] = v;
        match i {
            1 if !self.z80 && v & 1 == 1 && was & 1 == 0 => Some(Event::Boot(Moment::SubRelease)),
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

fn boot(bios: &[u8], bank: Option<u32>, z80: bool) -> Boot<'_> {
    Boot {
        bios,
        ip: None,
        gate: [0; 0x40],
        bank,
        vdp: 0,
        z80,
        z80_bus_request: Some(false),
        z80_reset_released: Some(false),
    }
}

fn event_upload<T>(u: Upload<Event>, moment: T) -> Upload<T> {
    Upload {
        bytes: u.bytes,
        mask: u.mask,
        moment,
        run: u.run,
        rom_reads: u.rom_reads,
        ram_reads: u.ram_reads,
        write_runs: u.write_runs,
        writer_sites: u.writer_sites,
    }
}

fn boot_uploads(ups: Vec<Upload<Event>>) -> Vec<Upload<Moment>> {
    ups.into_iter()
        .filter_map(|u| match u.moment {
            Event::Boot(moment) => Some(event_upload(u, moment)),
            Event::Z80(_) => None,
        })
        .collect()
}

pub(crate) fn recover_z80(
    arch: &M68k,
    eng: &Engine<'_>,
    bios: &[u8],
    ip: Option<(u32, &[u8])>,
    failures: &mut ReleaseFailures,
) -> (Vec<Run>, Vec<Upload<Z80Moment>>) {
    let (runs, ups) = upload::recover_at_release_with_failures(
        arch,
        eng,
        regs::DECLS.len(),
        &|| {
            let mut m = boot(bios, Some(0), true);
            if ip.is_some() {
                m.ip = ip;
                m.bank = None;
                m.z80_bus_request = None;
                m.z80_reset_released = None;
            }
            m
        },
        failures,
    );
    let ups = ups
        .into_iter()
        .filter_map(|u| match u.moment {
            Event::Z80(moment) => Some(event_upload(u, moment)),
            Event::Boot(_) => None,
        })
        .collect();
    (runs, ups)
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
    let mk = |bank: Option<u32>| move || boot(bios, bank, false);
    let (runs, ups) = upload::recover(arch, eng, regs::DECLS.len(), &mk(None), None);
    if !ups.is_empty() {
        return (runs, boot_uploads(ups), false);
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
    (all, boot_uploads(ups), true)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn z80_mirrored_controls_drive_grant_and_release_on_the_upper_lane() {
        let mut image = [0x08, 0x39, 0, 0, 0, 0xA1, 0x11, 0x10];
        let mut m = boot(&image, Some(0), true);
        assert_eq!(m.device_read_at(0, 0xA1_1110, true), Some(1));
        assert!(m.device_write(0xA1_1110, 1).is_none());
        assert_eq!(m.window(0xA0_0000), None);
        assert!(m.device_write(0xA1_1211, 1).is_none());
        assert_eq!(m.window(0xA0_0000), None);
        assert!(matches!(
            m.device_write(0xA1_1210, 1),
            Some(Event::Z80(Z80Moment::ResetRelease))
        ));
        assert_eq!(m.window(0xA0_0000), Some(0));
        assert_eq!(m.device_read_at(0, 0xA1_1110, true), Some(0));
        assert!(matches!(
            m.device_write(0xA1_1110, 0),
            Some(Event::Z80(Z80Moment::BusRelease))
        ));
        assert_eq!(m.window(0xA0_0000), None);
        assert!(m.device_write(0xA1_1110, 1).is_none());
        assert!(m.device_write(0xA1_1210, 0).is_none());
        assert_eq!(m.window(0xA0_0000), None);
        assert_eq!(m.device_read_at(0, 0xA1_1110, true), Some(1));

        image[3] = 1;
        let mut m = boot(&image, Some(0), true);
        assert_eq!(m.device_read_at(0, 0xA1_1110, true), None);
    }
}
