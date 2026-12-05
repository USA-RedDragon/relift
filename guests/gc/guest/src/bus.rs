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
    /// The build-time trace's fixed answers ([`crate::trace`]): every
    /// hardware register outside the EXI channels (0xCC000000 to
    /// 0xCC00FFFF) reads 0 and takes writes without effect, instead of
    /// faulting.
    pub neutral: bool,
    /// The hardware registers the guest touched under `neutral`, by
    /// address, with whether it wrote.
    pub touched: std::collections::BTreeMap<u32, bool>,
}

impl Bus {
    /// A bus over `mem1`.
    pub fn new(mem1: Vec<u8>) -> Bus {
        Bus {
            mem1,
            lc: vec![0; LC_SIZE as usize],
            exi: Default::default(),
            ipl_cmd: None,
            uart: Vec::new(),
            neutral: false,
            touched: std::collections::BTreeMap::new(),
        }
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
        if let Some(off) = lc_offset(a, buf.len()) {
            buf.copy_from_slice(&self.lc[off..off + buf.len()]);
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
        if let Some(off) = lc_offset(a, data.len()) {
            self.lc[off..off + data.len()].copy_from_slice(data);
            return Ok(());
        }
        if self.neutral && a >> 16 == 0xCC00 {
            self.touched.insert(a, true);
            return Ok(());
        }
        Err(fault(addr, data.len(), true))
    }
}
