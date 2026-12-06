//! The guest memory of a GameCube as the IR interpreter sees it: MEM1 at
//! 0x80000000 and 0xC0000000, the locked cache at 0xE0000000, and the EXI channels with the IPL chip's
//! debug UART (channel 0, device 1, address 0x20010000), the path libogc's
//! `SYS_Report` and Nintendo's `OSReport` take. Any other address faults.
//!
//! EXI registers (YAGCD): per channel at 0xCC006800 + 0x14 * channel,
//! CSR (+0x0; chip selects in bits 7-9, the clock in bits 4-6), MAR (+0x4),
//! LENGTH (+0x8), CR (+0xC; TSTART bit 0, DMA bit 1, RW bits 2-3, TLEN
//! bits 4-5) and DATA (+0x10). An immediate transfer moves TLEN + 1 bytes
//! of DATA, from its high byte down. The first transfer after a select is
//! the IPL chip's command word: bit 31 set for a write, then the address.

use relift_ir::interp::{Fault, GuestMemory};

use crate::boot::mem1_offset;

const EXI_BASE: u32 = 0xCC00_6800;
const EXI_END: u32 = EXI_BASE + 3 * 0x14;
/// The IPL chip's address of the debug UART, as the command word holds it.
pub const UART_ADDR: u32 = 0x2001_0000;
/// Chip select of device 1 in CSR.
const CS1: u32 = 0x100;
const CS_MASK: u32 = 0x380;

#[derive(Default)]
struct Chan {
    csr: u32,
    mar: u32,
    len: u32,
    cr: u32,
    data: u32,
}

/// The processor interface's interrupt cause (INTSR) and mask (INTMR)
/// registers (YAGCD): bit n of INTSR is a raised source (1 RSW, 3 DI, 5 AI,
/// 6 EXI, 7 MI, 8 DSP, 9 VI, ...), and the CPU's external interrupt line is
/// raised while INTSR & INTMR is not zero.
pub const PI_INTSR: u32 = 0xCC00_3000;
/// See [`PI_INTSR`].
pub const PI_INTMR: u32 = 0xCC00_3004;

/// The locked cache's base address and size (HID2[LCE], DBAT3).
const LC_BASE: u32 = 0xE000_0000;
const LC_SIZE: u32 = 0x4000;

/// A GameCube bus with MEM1, the locked cache and the EXI UART.
pub struct Bus {
    /// MEM1, physical address 0 upward.
    pub mem1: Vec<u8>,
    /// The locked cache, its own 16 KiB store at 0xE0000000.
    pub lc: Vec<u8>,
    exi: [Chan; 3],
    /// The IPL chip's command word since the last select.
    ipl_cmd: Option<u32>,
    /// Bytes the guest wrote to the UART.
    pub uart: Vec<u8>,
    /// PI INTSR: the raised interrupt sources.
    pub intsr: u32,
    /// PI INTMR: the enabled ones.
    pub intmr: u32,
    /// Registers of devices relift does not model yet (VI 0xCC002000, MI
    /// 0xCC004000, DSP 0xCC005000, DI 0xCC006000, SI 0xCC006400, AI
    /// 0xCC006C00). DICFG (0xCC006024) reads 0: YAGCD 5.7 says its low byte
    /// latches the DIDD bus at reset and only bit 0 is used; bit 0's value
    /// on a retail console is not documented (inferred 0). libogc's UART
    /// output skips only when the low byte is 0xFF: writes are stored and read back
    /// (inferred: none of them is read back with a changed value by the
    /// programs tested; a device that changes one is a missing model).
    pub stored: std::collections::BTreeMap<u32, u8>,
    /// The time base now, set by whoever runs the CPU (for the devices
    /// whose answers depend on time).
    pub now: u64,
    /// The DSP's mail to the CPU and the time base it arrives at.
    pub dsp_mail: Option<(u64, u32)>,
    /// The build-time trace's fixed answers ([`crate::trace`]): every
    /// hardware register outside the EXI channels (0xCC000000 to
    /// 0xCC00FFFF) reads 0 and takes writes without effect, instead of
    /// faulting.
    pub neutral: bool,
    /// The hardware registers the guest touched under `neutral`, by
    /// address, with whether it wrote.
    pub touched: std::collections::BTreeMap<u32, bool>,
    /// Per VI display interrupt (DI0 to DI3), the time base of the
    /// guest's last write to its high half: the line events after it
    /// raise the interrupt.
    vi_ack: [u64; 4],
}

/// VI register DI0's high half (DI1 to DI3 follow every 4 bytes): bit 15
/// the interrupt status, bit 12 the enable, bits 9-0 the line (YAGCD 5.2).
const VI_DI0: u32 = 0xCC00_2030;
/// Time base ticks per NTSC field: 40.5 MHz / 59.94 Hz (YAGCD: the time
/// base runs at a quarter of the 162 MHz bus).
pub const VI_FIELD: u64 = 675_675;
/// Time base ticks per line: a field of 262.5 lines.
const VI_LINE: u64 = 2_574;
/// Lines per field, the period of a display interrupt's line count (one
/// interrupt per field; which field of an interlaced frame is not modelled).
const VI_LINES: u64 = 263;
/// PI INTSR's VI source.
const PI_VI: u32 = 1 << 8;
/// PI INTSR bit 16, RSWST (YAGCD 5.6): the reset switch's state, 1 while it
/// is released (libogc's SYS_ResetButtonDown and SYS_MainLoop read 0 as
/// pressed). Nobody presses it.
const PI_RSWST: u32 = 1 << 16;

impl Bus {
    /// A bus over `mem1`.
    pub fn new(mem1: Vec<u8>) -> Bus {
        Bus {
            mem1,
            lc: vec![0; LC_SIZE as usize],
            exi: Default::default(),
            ipl_cmd: None,
            uart: Vec::new(),
            intsr: 0,
            intmr: 0,
            stored: std::collections::BTreeMap::new(),
            now: 0,
            dsp_mail: None,
            neutral: false,
            touched: std::collections::BTreeMap::new(),
            vi_ack: [0; 4],
        }
    }

    /// Whether VI display interrupt `n` is raised: enabled, and its line
    /// passed in some field since the guest last wrote it.
    fn vi_di(&self, n: usize) -> bool {
        let hi = self.stored_u16(VI_DI0 + 4 * n as u32);
        if hi & 1 << 12 == 0 {
            return false;
        }
        let at = (u64::from(hi & 0x3FF) % VI_LINES) * VI_LINE;
        // The first event after the acknowledge.
        let since = self.vi_ack[n];
        let field = since / VI_FIELD;
        let mut t = field * VI_FIELD + at;
        if t <= since {
            t += VI_FIELD;
        }
        t <= self.now
    }

    fn vi_raised(&self) -> bool {
        (0..4).any(|n| self.vi_di(n))
    }

    fn stored_u16(&self, a: u32) -> u16 {
        let b = |k: u32| u16::from(self.stored.get(&(a + k)).copied().unwrap_or(0));
        b(0) << 8 | b(1)
    }

    /// The UART output as lines, split at carriage returns and line feeds
    /// as Dolphin's log splits it.
    pub fn uart_lines(&self) -> Vec<String> {
        String::from_utf8_lossy(&self.uart)
            .split(['\r', '\n'])
            .filter(|l| !l.is_empty())
            .map(str::to_owned)
            .collect()
    }

    /// The locked-cache DMA of a DMAL write (`runtime/guests/gc`'s
    /// `rl_gc_lc_dma`): 32-byte lines between MEM1 and the locked cache.
    pub fn lc_dma(&mut self, dmau: u32, dmal: u32) {
        if dmal & 2 == 0 {
            return;
        }
        let lines = match (dmau & 0x1F) << 2 | (dmal >> 2 & 3) {
            0 => 128,
            n => n,
        };
        let n = lines as usize * 32;
        let mem = (dmau & !31) as usize & 0x0FFF_FFFF;
        let lc = (dmal & !31) as usize & (LC_SIZE as usize - 1);
        assert!(mem + n <= self.mem1.len(), "DMA outside MEM1");
        for i in 0..n {
            let k = (lc + i) & (LC_SIZE as usize - 1);
            if dmal & 0x10 != 0 {
                self.lc[k] = self.mem1[mem + i];
            } else {
                self.mem1[mem + i] = self.lc[k];
            }
        }
    }

    /// Whether the CPU's external interrupt line is raised.
    pub fn external(&self) -> bool {
        self.intsr_now() & self.intmr != 0
    }

    /// PI INTSR as read: the latched sources plus the VI's.
    fn intsr_now(&self) -> u32 {
        self.intsr | if self.vi_raised() { PI_VI } else { 0 }
    }

    fn exi_read(&self, addr: u32) -> u32 {
        let c = &self.exi[((addr - EXI_BASE) / 0x14) as usize];
        match (addr - EXI_BASE) % 0x14 {
            0x0 => c.csr,
            0x4 => c.mar,
            0x8 => c.len,
            0xC => c.cr,
            _ => c.data,
        }
    }

    fn exi_write(&mut self, addr: u32, v: u32) {
        let ch = ((addr - EXI_BASE) / 0x14) as usize;
        match (addr - EXI_BASE) % 0x14 {
            0x0 => {
                let was = self.exi[ch].csr & CS_MASK;
                self.exi[ch].csr = v;
                if ch == 0 && v & CS_MASK != was {
                    self.ipl_cmd = None;
                }
            }
            0x4 => self.exi[ch].mar = v,
            0x8 => self.exi[ch].len = v,
            0xC => {
                self.exi[ch].cr = v;
                if v & 1 != 0 {
                    self.transfer(ch, v);
                    // An immediate transfer finishes at once here.
                    self.exi[ch].cr &= !1;
                }
            }
            _ => self.exi[ch].data = v,
        }
    }

    fn transfer(&mut self, ch: usize, cr: u32) {
        let ipl = ch == 0 && self.exi[0].csr & CS_MASK == CS1;
        let immediate = cr & 2 == 0;
        let write = (cr >> 2) & 3 == 1;
        if !(ipl && immediate && write) {
            return;
        }
        let n = ((cr >> 4) & 3) as usize + 1;
        let bytes = self.exi[0].data.to_be_bytes();
        match self.ipl_cmd {
            None => self.ipl_cmd = Some(self.exi[0].data),
            Some(cmd) => {
                if cmd & 0x8000_0000 != 0 && cmd & 0x7FFF_FF00 == UART_ADDR {
                    self.uart.extend_from_slice(&bytes[..n]);
                }
            }
        }
    }
}

/// The low byte of the DSP control register (big-endian 16 bits at
/// 0xCC00500A).
const DSP_CSR_LO: u32 = 0xCC00_500B;
/// The DSP's mailbox to the CPU: its high half (bit 15 set while a mail
/// waits) and low half (reading it takes the mail).
const DSP_MAIL_HI: u32 = 0xCC00_5004;
const DSP_MAIL_LO: u32 = 0xCC00_5006;

/// The mail the DSP's boot ROM sends after a reset. Source: the SDK's own
/// check in `__DSP_boot_task` (`mail == 0x8071FEED`, "Failed to sync DSP on
/// boot"), in the matching decompilation zeldaret/tww,
/// libs/dolphin/src/dsp/dsp_task.c. The boot ROM is console firmware and
/// is modelled only by this observable effect (high-level only, like the
/// GBA BIOS).
pub const DSP_BOOT_MAIL: u32 = 0x8071_FEED;

/// Time base ticks (40.5 MHz) from a DSP reset to its boot mail: inferred,
/// no public measurement of the boot ROM's start-up time exists; 100 us, so
/// a program that polls sees the mailbox empty first, as on hardware.
pub const DSP_BOOT_DELAY: u64 = 4050;

/// Whether `n` bytes at `a` are in the register blocks [`Bus::stored`]
/// keeps.
fn stored_regs(a: u32, n: usize) -> bool {
    let end = u64::from(a) + n as u64;
    [
        (0xCC00_2000u32, 0x100u32),
        (0xCC00_4000, 0x80),
        (0xCC00_5000, 0x200),
        (0xCC00_6000, 0x40),
        (0xCC00_6400, 0x100),
        (0xCC00_6C00, 0x20),
    ]
    .iter()
    .any(|&(lo, len)| a >= lo && end <= u64::from(lo) + u64::from(len))
}

fn lc_offset(a: u32, n: usize) -> Option<usize> {
    let off = a.checked_sub(LC_BASE)? as usize;
    (off + n <= LC_SIZE as usize).then_some(off)
}

fn exi_word(a: u32, n: usize) -> bool {
    (EXI_BASE..EXI_END).contains(&a) && n == 4 && a.is_multiple_of(4)
}

fn fault(addr: u64, size: usize, write: bool) -> Fault {
    Fault {
        addr,
        size: size as u32,
        write,
    }
}

impl GuestMemory for Bus {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let a = addr as u32;
        if let Some(off) = mem1_offset(a, buf.len() as u32) {
            buf.copy_from_slice(&self.mem1[off..off + buf.len()]);
            return Ok(());
        }
        if exi_word(a, buf.len()) {
            buf.copy_from_slice(&self.exi_read(a).to_be_bytes());
            return Ok(());
        }
        if buf.len() == 4 && (a == PI_INTSR || a == PI_INTMR) {
            let v = if a == PI_INTSR {
                self.intsr_now() | PI_RSWST
            } else {
                self.intmr
            };
            buf.copy_from_slice(&v.to_be_bytes());
            return Ok(());
        }
        if let Some(off) = lc_offset(a, buf.len()) {
            buf.copy_from_slice(&self.lc[off..off + buf.len()]);
            return Ok(());
        }
        if !self.neutral && buf.len() == 2 && (a == DSP_MAIL_HI || a == DSP_MAIL_LO) {
            let mail = self.dsp_mail.filter(|&(at, _)| self.now >= at).map(|m| m.1);
            let v = match (a, mail) {
                (DSP_MAIL_HI, Some(m)) => (m >> 16) as u16,
                (_, Some(m)) => {
                    self.dsp_mail = None;
                    m as u16
                }
                _ => 0,
            };
            buf.copy_from_slice(&v.to_be_bytes());
            return Ok(());
        }
        if !self.neutral && stored_regs(a, buf.len()) {
            for (i, b) in buf.iter_mut().enumerate() {
                let k = a + i as u32;
                *b = self.stored.get(&k).copied().unwrap_or(0);
                // A display interrupt's status bit (bit 15 of its high half).
                if (VI_DI0..VI_DI0 + 16).contains(&k) && (k - VI_DI0).is_multiple_of(4) {
                    let n = ((k - VI_DI0) / 4) as usize;
                    *b = *b & 0x7F | if self.vi_di(n) { 0x80 } else { 0 };
                }
            }
            return Ok(());
        }
        if self.neutral && a >> 16 == 0xCC00 {
            self.touched.entry(a).or_insert(false);
            buf.fill(0);
            return Ok(());
        }
        Err(fault(addr, buf.len(), false))
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let a = addr as u32;
        if let Some(off) = mem1_offset(a, data.len() as u32) {
            self.mem1[off..off + data.len()].copy_from_slice(data);
            return Ok(());
        }
        if exi_word(a, data.len()) {
            let v = u32::from_be_bytes([data[0], data[1], data[2], data[3]]);
            self.exi_write(a, v);
            return Ok(());
        }
        if data.len() == 4 && (a == PI_INTSR || a == PI_INTMR) {
            let v = u32::from_be_bytes([data[0], data[1], data[2], data[3]]);
            if a == PI_INTMR {
                self.intmr = v;
            } else {
                // Writing a 1 acknowledges the edge-triggered sources (the
                // reset switch, bit 1); the others clear at their device.
                self.intsr &= !(v & 2);
            }
            return Ok(());
        }
        if let Some(off) = lc_offset(a, data.len()) {
            self.lc[off..off + data.len()].copy_from_slice(data);
            return Ok(());
        }
        if !self.neutral && stored_regs(a, data.len()) {
            // A write to a display interrupt's high half acknowledges it.
            for n in 0..4u32 {
                let k = VI_DI0 + 4 * n;
                if a <= k && k < a + data.len() as u32 {
                    self.vi_ack[n as usize] = self.now;
                }
            }
            for (i, b) in data.iter().enumerate() {
                self.stored.insert(a + i as u32, *b);
            }
            // The DSP control register (0xCC00500A, 16 bits): a write with
            // its reset bit (bit 0) resets the DSP. The bit reads back clear
            // (the reset itself is not timed), and the boot ROM's mail
            // arrives DSP_BOOT_DELAY later.
            if let Some(lo) = self.stored.get_mut(&DSP_CSR_LO)
                && *lo & 1 != 0
            {
                *lo &= !1;
                self.dsp_mail = Some((self.now + DSP_BOOT_DELAY, DSP_BOOT_MAIL));
            }
            return Ok(());
        }
        if self.neutral && a >> 16 == 0xCC00 {
            self.touched.insert(a, true);
            return Ok(());
        }
        Err(fault(addr, data.len(), true))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read16(b: &mut Bus, a: u32) -> u16 {
        let mut v = [0u8; 2];
        b.read(u64::from(a), &mut v).expect("a register");
        u16::from_be_bytes(v)
    }

    #[test]
    fn the_dsp_boot_mail_arrives_after_its_delay() {
        let mut b = Bus::new(vec![0; 0x100]);
        b.now = 1000;
        b.write(0xCC00_500A, &[0x08, 0xAD]).expect("DSP control");
        assert_eq!(
            read16(&mut b, 0xCC00_500A) & 1,
            0,
            "the reset bit reads back clear"
        );
        assert_eq!(read16(&mut b, DSP_MAIL_HI), 0, "no mail yet");
        b.now = 1000 + DSP_BOOT_DELAY - 1;
        assert_eq!(read16(&mut b, DSP_MAIL_HI), 0, "no mail before the delay");
        b.now = 1000 + DSP_BOOT_DELAY;
        assert_eq!(read16(&mut b, DSP_MAIL_HI), 0x8071);
        assert_eq!(read16(&mut b, DSP_MAIL_LO), 0xFEED);
        assert_eq!(
            read16(&mut b, DSP_MAIL_HI),
            0,
            "reading the low half took the mail"
        );
    }

    fn intsr(b: &mut Bus) -> u32 {
        let mut v = [0u8; 4];
        b.read(u64::from(PI_INTSR), &mut v).expect("PI INTSR");
        u32::from_be_bytes(v)
    }

    #[test]
    fn a_display_interrupt_fires_once_per_field_at_its_line_until_written() {
        let mut b = Bus::new(vec![0; 0x100]);
        b.write(u64::from(PI_INTMR), &PI_VI.to_be_bytes())
            .expect("INTMR");
        // DI0: enabled, line 10.
        b.write(u64::from(VI_DI0), &[0x10, 10]).expect("DI0");
        b.now = 10 * VI_LINE - 1;
        assert!(!b.external(), "not before its line");
        assert_eq!(read16(&mut b, VI_DI0) & 0x8000, 0);
        b.now = 10 * VI_LINE;
        assert!(b.external(), "raised at its line");
        assert_eq!(read16(&mut b, VI_DI0) & 0x8000, 0x8000, "status bit set");
        assert_eq!(intsr(&mut b) & PI_VI, PI_VI, "PI sees the VI");
        // The handler clears the status bit by writing the high half.
        b.write(u64::from(VI_DI0), &[0x10, 10]).expect("DI0");
        assert!(!b.external(), "acknowledged");
        b.now = VI_FIELD + 10 * VI_LINE - 1;
        assert!(!b.external(), "not again in the same field");
        b.now = VI_FIELD + 10 * VI_LINE;
        assert!(b.external(), "again in the next field");
        // Disabled: never.
        b.write(u64::from(VI_DI0), &[0x00, 10]).expect("DI0");
        b.now += 4 * VI_FIELD;
        assert!(!b.external(), "disabled");
    }

    #[test]
    fn the_reset_switch_reads_released() {
        let mut b = Bus::new(vec![0; 0x100]);
        assert_eq!(intsr(&mut b) & PI_RSWST, PI_RSWST);
        assert!(!b.external(), "the switch's state is not an interrupt");
    }
}
