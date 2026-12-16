//! The register state the commands load: what a draw is drawn with.
//!
//! - BP: 256 24-bit registers; register 0xFE is a mask that limits the next
//!   BP load to the bits it sets, then resets to all ones.
//! - CP: 256 registers (vertex formats, array bases and strides).
//! - XF: 0x1000 words of memory (position and texture matrices from 0x000,
//!   normal matrices from 0x400, post-transform matrices from 0x500, lights
//!   from 0x600) and the registers from 0x1000 (channels, viewport,
//!   projection, texgens).
//!
//! Display lists and the indexed XF loads read guest memory, which the
//! caller gives as a function from a physical address and a length to
//! bytes.

use alloc::vec;
use alloc::vec::Vec;

use crate::{Command, Decoder, Error};

/// The first XF register address.
pub const XF_REGS: u16 = 0x1000;
/// XF registers 0x1000 to 0x1057.
pub const XF_REG_COUNT: usize = 0x58;
/// Bytes of palette memory kept (offsets are `addr << 9`, 10 bits).
pub const TLUT_BYTES: usize = 1 << 19;
/// The BP mask register.
pub const BP_MASK: u8 = 0xFE;
/// The CP register of array `n`'s base (0xA0 + n) and stride (0xB0 + n).
pub const CP_ARRAY_BASE: u8 = 0xA0;
/// The CP register of array `n`'s stride.
pub const CP_ARRAY_STRIDE: u8 = 0xB0;

/// The register files.
#[derive(Clone, Debug)]
pub struct State {
    /// BP registers, 24 bits each.
    pub bp: [u32; 256],
    /// CP registers.
    pub cp: [u32; 256],
    /// XF memory.
    pub xf_mem: Vec<u32>,
    /// XF registers 0x1000 to 0x1057.
    pub xf_regs: [u32; XF_REG_COUNT],
    /// The TEV constant colours: BP 0xE0 to 0xE7 loads with bit 23 set
    /// (the same addresses with it clear are the colour registers, kept
    /// in `bp`).
    pub konst: [u32; 8],
    /// The palette memory (TLUT): BP 0x65 copies `count` 32-byte lines
    /// from the address BP 0x64 holds (<< 5) to byte offset `addr << 9`.
    pub tlut: Vec<u8>,
    /// TMEM's lower half. The upper half is the palette memory above.
    texture_ram: Vec<u8>,
    pub(crate) tmem_generation: [u64; 2],
    // Gpu's private state changes only through apply, including list replay.
    // Matrix memory is draw data; Config reads only CP, BP and XF registers.
    pub(crate) config_epoch: u64,
    bp_mask: u32,
    pub(crate) hollywood: bool,
}

/// Where the register buffer the generated programs read keeps each file
/// (in 32-bit words): XF memory and registers from 0, BP from
/// [`REGS_BP`], the TEV constant colours from [`REGS_KONST`].
pub const REGS_BP: u32 = 0x1100;
/// The TEV constant colours' first word.
pub const REGS_KONST: u32 = 0x1200;
/// The buffer's length in words.
pub const REGS_WORDS: usize = 0x1208;

impl Default for State {
    fn default() -> Self {
        State {
            bp: [0; 256],
            cp: [0; 256],
            xf_mem: vec![0; 0x1000],
            xf_regs: [0; XF_REG_COUNT],
            konst: [0; 8],
            tlut: vec![0; TLUT_BYTES],
            texture_ram: vec![0; TLUT_BYTES],
            tmem_generation: [0; 2],
            config_epoch: 0,
            bp_mask: 0xFF_FFFF,
            hollywood: false,
        }
    }
}

impl State {
    /// The register buffer the generated programs read (see [`REGS_BP`]).
    pub fn regs_words(&self) -> Vec<u32> {
        self.regs_with_records(&[])
    }

    /// Size the whole draw once. Only the hole between XF and BP needs zeroes.
    pub(crate) fn regs_with_records(&self, records: &[u32]) -> Vec<u32> {
        let mut w = Vec::with_capacity(REGS_WORDS + records.len());
        w.extend_from_slice(&self.xf_mem);
        w.extend_from_slice(&self.xf_regs);
        w.resize(REGS_BP as usize, 0);
        w.extend_from_slice(&self.bp);
        w.extend_from_slice(&self.konst);
        w.extend_from_slice(records);
        w
    }

    /// An XF word: memory below 0x1000, registers from there.
    pub fn xf(&self, addr: u16) -> u32 {
        match addr {
            a if a < XF_REGS => self.xf_mem[a as usize],
            a if usize::from(a - XF_REGS) < XF_REG_COUNT => self.xf_regs[usize::from(a - XF_REGS)],
            _ => 0,
        }
    }

    fn set_xf(&mut self, addr: u16, v: u32) {
        match addr {
            a if a < XF_REGS => self.xf_mem[a as usize] = v,
            a if usize::from(a - XF_REGS) < XF_REG_COUNT => {
                self.config_epoch = self.config_epoch.wrapping_add(1);
                self.xf_regs[usize::from(a - XF_REGS)] = v;
            }
            // Past the last register: the hardware ignores it (YAGCD).
            _ => {}
        }
    }

    /// A line is wholly in one half of TMEM. A chain extending past the end
    /// reads zeros rather than indexing outside the GPU's storage.
    pub(crate) fn tmem_line(&self, line: usize) -> &[u8] {
        let at = line * 32;
        match at / TLUT_BYTES {
            0 => &self.texture_ram[at..at + 32],
            1 => &self.tlut[at - TLUT_BYTES..at - TLUT_BYTES + 32],
            _ => &[0; 32],
        }
    }

    /// BP 60-63: snapshot whole tiles on the trigger, not when a texture is
    /// sampled. Type 3 alternates AR and GB lines between two destinations.
    fn preload(&mut self, mem: &mut dyn FnMut(u32, usize) -> Vec<u8>) {
        let mode = self.bp[0x63];
        let planes = if mode >> 15 & 3 == 3 { 2 } else { 1 };
        let mut count = (mode & 0x7fff) as usize;
        let starts = [self.bp[0x61] as usize, self.bp[0x62] as usize];
        for &line in &starts[..planes] {
            count = count.min((2 * TLUT_BYTES / 32).saturating_sub(line));
        }
        if count == 0 {
            return;
        }
        let bytes = mem(self.bp[0x60] << 5, count * planes * 32);
        for (i, src) in bytes.as_chunks::<32>().0.iter().enumerate() {
            let at = (starts[i % planes] + i / planes) * 32;
            let bank = at / TLUT_BYTES;
            let dst = if bank == 0 {
                &mut self.texture_ram
            } else {
                &mut self.tlut
            };
            let offset = at % TLUT_BYTES;
            dst[offset..offset + 32].copy_from_slice(src);
            self.tmem_generation[bank] = self.tmem_generation[bank].wrapping_add(1);
        }
    }

    /// Applies `cmd`. Each draw it makes and each BP load (after it is
    /// applied) is given to `on_event` with the state of its point in the
    /// stream: a plain command at once, a display list's in order, each
    /// after the loads before it in the list.
    pub fn apply(
        &mut self,
        cmd: &Command,
        dec: &mut Decoder,
        mem: &mut dyn FnMut(u32, usize) -> Vec<u8>,
        on_event: &mut dyn FnMut(&State, &Command),
    ) -> Result<(), Error> {
        if matches!(cmd, Command::Cp { .. } | Command::Bp { .. }) {
            self.config_epoch = self.config_epoch.wrapping_add(1);
        }
        match cmd {
            Command::Cp { reg, value } => self.cp[*reg as usize] = *value,
            Command::Bp { reg, value } => {
                if *reg == BP_MASK {
                    self.bp_mask = *value;
                } else if (0xE0..0xE8).contains(reg) && value >> 23 & 1 != 0 {
                    let k = &mut self.konst[usize::from(reg - 0xE0)];
                    *k = (*k & !self.bp_mask) | (value & self.bp_mask);
                    self.bp_mask = 0xFF_FFFF;
                } else {
                    let r = &mut self.bp[*reg as usize];
                    *r = (*r & !self.bp_mask) | (value & self.bp_mask);
                    self.bp_mask = 0xFF_FFFF;
                }
                if *reg == 0x63 {
                    self.preload(mem);
                } else if *reg == 0x65 {
                    let v = self.bp[0x65];
                    let (dst, n) = (
                        ((v & 0x3FF) << 9) as usize,
                        ((v >> 10 & 0x7FF) * 32) as usize,
                    );
                    let n = n.min(TLUT_BYTES.saturating_sub(dst));
                    // Flipper decodes only 25 byte-address bits on TLUT DMA.
                    // The upper four line bits can be garbage; Hollywood uses
                    // them to reach MEM2. Keep the actual BP latch intact.
                    let mask = if self.hollywood { 0xFF_FFFF } else { 0xF_FFFF };
                    let bytes = mem((self.bp[0x64] & mask) << 5, n);
                    self.tlut[dst..dst + n].copy_from_slice(&bytes);
                    if n != 0 {
                        self.tmem_generation[1] = self.tmem_generation[1].wrapping_add(1);
                    }
                }
                on_event(self, cmd);
            }
            Command::Xf { addr, values } => {
                for (k, v) in values.iter().enumerate() {
                    self.set_xf(addr.wrapping_add(k as u16), *v);
                }
            }
            Command::XfIndexed {
                array,
                index,
                len,
                addr,
            } => {
                let n = 12 + *array;
                let base = self.cp[(CP_ARRAY_BASE + n) as usize];
                let stride = self.cp[(CP_ARRAY_STRIDE + n) as usize];
                let at = base.wrapping_add(u32::from(*index) * stride);
                let bytes = mem(at, 4 * usize::from(*len));
                for k in 0..usize::from(*len) {
                    let w = u32::from_be_bytes([
                        bytes[4 * k],
                        bytes[4 * k + 1],
                        bytes[4 * k + 2],
                        bytes[4 * k + 3],
                    ]);
                    self.set_xf(addr + k as u16, w);
                }
            }
            Command::CallList { addr, size } => {
                let bytes = mem(*addr, *size as usize);
                dec.replay_list(*addr, bytes, |dec, c| self.apply(c, dec, mem, on_event))?;
            }
            Command::Draw { .. } | Command::Metrics => on_event(self, cmd),
            Command::Nop | Command::InvalidateVertexCache => {}
        }
        Ok(())
    }
}

#[cfg(test)]
mod tlut_tests {
    use super::*;

    #[test]
    fn flipper_tlut_fetch_ignores_the_upper_four_source_bits() {
        let mut st = State::default();
        let mut dec = Decoder::default();
        for high in 0..16 {
            st.bp[0x64] = high << 20 | 0x9_1234;
            st.apply(
                &Command::Bp {
                    reg: 0x65,
                    value: 1 << 10,
                },
                &mut dec,
                &mut |addr, n| {
                    assert_eq!(addr, 0x9_1234 << 5);
                    vec![0xab; n]
                },
                &mut |_, _| {},
            )
            .unwrap();
            assert_eq!(st.bp[0x64], high << 20 | 0x9_1234);
            assert_eq!(&st.tlut[..32], &[0xab; 32]);
        }
    }

    #[test]
    fn hollywood_tlut_fetch_reaches_mem2() {
        let mut gpu = crate::Gpu::default();
        gpu.set_hollywood(true);
        let mut st = gpu.state().clone();
        st.bp[0x64] = 0x80_0123;
        st.apply(
            &Command::Bp {
                reg: 0x65,
                value: 1 << 10,
            },
            &mut Decoder::default(),
            &mut |addr, n| {
                assert_eq!(addr, 0x80_0123 << 5);
                vec![0xcd; n]
            },
            &mut |_, _| {},
        )
        .unwrap();
        assert_eq!(&st.tlut[..32], &[0xcd; 32]);
    }

    #[test]
    fn bp_0x65_copies_lines_into_palette_memory() {
        let mut st = State::default();
        let mut dec = Decoder::default();
        let mem = |a: u32, n: usize| -> Vec<u8> {
            assert_eq!(a, 0x100 << 5);
            (0..n).map(|i| i as u8).collect()
        };
        let mut m = mem;
        st.apply(
            &Command::Bp {
                reg: 0x64,
                value: 0x100,
            },
            &mut dec,
            &mut m,
            &mut |_, _| {},
        )
        .unwrap();
        // 2 lines of 32 bytes to offset 3 << 9.
        st.apply(
            &Command::Bp {
                reg: 0x65,
                value: 2 << 10 | 3,
            },
            &mut dec,
            &mut m,
            &mut |_, _| {},
        )
        .unwrap();
        assert_eq!(&st.tlut[3 << 9..(3 << 9) + 4], &[0, 1, 2, 3]);
        assert_eq!(st.tlut[(3 << 9) + 63], 63);
        assert_eq!(st.tlut[(3 << 9) + 64], 0, "only the lines asked for");
    }
}
