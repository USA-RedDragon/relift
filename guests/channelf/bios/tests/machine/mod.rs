//! A Channel F as the BIOS sees it, run through relift's F8 lifter and the
//! IR interpreter one instruction block at a time: the image at
//! `0x0000-0x07FF`, cartridge space reading 0xFF unless preloaded, the
//! 64-byte scratchpad, the port latches with the F3850 wire-AND read
//! (complement of latch OR pressed bits), the console buttons and hand
//! controllers, and the VRAM written on a rising edge of port 0 bit 5.
//! Every port access and every data read through DC0 is logged with its
//! clock.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};

use relift_cpu_f8::{Options, lift_bytes, regs};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{AddrClass, Block, IoMap};

/// The return address the runner calls routines from.
pub const RETURN: u16 = 0x0FF0;

/// A port access: clock, write, port, value.
pub type PortAccess = (u64, bool, u8, u8);

/// The bus state the devices see while a block runs.
pub struct Bus {
    /// The 2 KiB BIOS image.
    pub rom: Vec<u8>,
    /// Cartridge-space bytes; anything else reads 0xFF.
    pub cart: BTreeMap<u16, u8>,
    /// Substitute drawings only on BLIT's data bus, never on instruction fetch.
    pub bitmap_source: Option<&'static [u8; 2048]>,
    /// Data reads in BLIT that addressed code rather than the font or cart.
    pub code_reads: usize,
    in_blit: bool,
    /// The scratchpad.
    pub scratch: [u8; 64],
    /// The output latches by port number.
    pub latch: [u8; 256],
    /// Bits held for the whole run, by port.
    pub pressed: [u8; 256],
    /// Bits held while the clock is in `[t0, t1)`: (t0, t1, port, bits).
    pub script: Vec<(u64, u64, u8, u8)>,
    /// The clock.
    pub clock: u64,
    /// The clock at the start of the running instruction.
    pub start: u64,
    /// Every port access in order.
    pub ports: Vec<PortAccess>,
    /// Every data read through DC0: clock and address.
    pub reads: Vec<(u64, u16)>,
    /// VRAM colour by row and column.
    pub vram: Vec<[u8; 128]>,
    /// Every pixel write: clock, x, y, colour.
    pub writes: Vec<(u64, u8, u8, u8)>,
}

impl Bus {
    fn held(&self, port: u8) -> u8 {
        if matches!(port, 1 | 4) && self.latch[0] & 0x40 != 0 {
            return 0;
        }
        let t = self.start;
        self.script
            .iter()
            .filter(|s| s.2 == port && s.0 <= t && t < s.1)
            .fold(self.pressed[usize::from(port)], |b, s| b | s.3)
    }

    /// The byte at `addr` in memory.
    pub fn byte(&self, addr: u16) -> u8 {
        if addr < 0x0800 {
            self.rom[usize::from(addr)]
        } else {
            self.cart.get(&addr).copied().unwrap_or(0xFF)
        }
    }

    fn out(&mut self, port: u8, v: u8) {
        let old = self.latch[usize::from(port)];
        self.latch[usize::from(port)] = v;
        self.ports.push((self.clock, true, port, v));
        if port == 0 && old & 0x20 == 0 && v & 0x20 != 0 {
            let c = !self.latch[1] >> 6;
            let x = !self.latch[4] & 0x7F;
            let y = !self.latch[5] & 0x3F;
            self.vram[usize::from(y)][usize::from(x)] = c;
            self.writes.push((self.clock, x, y, c));
        }
    }
}

struct Dev<'a> {
    bus: &'a RefCell<Bus>,
    map: &'a IoMap,
}

struct NoMem;

impl GuestMemory for NoMem {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        })
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: data.len() as u32,
            write: true,
        })
    }
}

impl Devices for Dev<'_> {
    fn tick(&mut self, cycles: u64) {
        self.bus.borrow_mut().clock += cycles;
    }

    fn map(&self) -> &IoMap {
        self.map
    }

    fn io_read(
        &mut self,
        _m: &mut dyn GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let fault = Fault {
            addr,
            size: buf.len() as u32,
            write: false,
        };
        let [v] = buf else {
            return Err(fault);
        };
        if let Ok(a) = u16::try_from(addr) {
            *v = b.byte(a);
            if b.in_blit {
                if (relift_channelf_bios::DRAW_CHAR..relift_channelf_bios::FONT).contains(&a) {
                    b.code_reads += 1;
                }
                if let Some(source) = b.bitmap_source
                    && (relift_channelf_bios::DRAW_CHAR..0x0800).contains(&a)
                {
                    *v = source[usize::from(a)];
                }
            }
            let t = b.clock;
            b.reads.push((t, a));
        } else if (regs::SCRATCH..regs::SCRATCH + 64).contains(&addr) {
            *v = b.scratch[(addr - regs::SCRATCH) as usize];
        } else if (regs::PORT..regs::PORT + 256).contains(&addr) {
            let p = (addr - regs::PORT) as u8;
            *v = !(b.latch[usize::from(p)] | b.held(p));
            let t = b.clock;
            b.ports.push((t, false, p, *v));
        } else {
            return Err(fault);
        }
        Ok(())
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut b = self.bus.borrow_mut();
        let fault = Fault {
            addr,
            size: data.len() as u32,
            write: true,
        };
        let [v] = data else {
            return Err(fault);
        };
        if let Ok(a) = u16::try_from(addr) {
            if a < 0x0800 {
                return Err(fault);
            }
            b.cart.insert(a, *v);
        } else if (regs::SCRATCH..regs::SCRATCH + 64).contains(&addr) {
            b.scratch[(addr - regs::SCRATCH) as usize] = *v;
        } else if (regs::PORT..regs::PORT + 256).contains(&addr) {
            b.out((addr - regs::PORT) as u8, *v);
        } else {
            return Err(fault);
        }
        Ok(())
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Intr;

impl Intrinsics for Intr {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// The CPU registers the runner sets and reads.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Cpu {
    /// The accumulator.
    pub a: u8,
    /// W in relift's bit order (S, C, Z, O, ICB).
    pub w: u8,
    /// ISAR.
    pub is: u8,
    /// The data counter.
    pub dc0: u16,
    /// The alternate data counter.
    pub dc1: u16,
    /// The stack register.
    pub pc1: u16,
}

/// A machine: CPU, bus and the lifted blocks of the image.
pub struct Machine {
    /// The bus.
    pub bus: RefCell<Bus>,
    state: State,
    blocks: HashMap<u16, Block>,
    map: IoMap,
    opts: Options,
}

impl Machine {
    /// A machine with `rom` (2048 bytes), registers and scratchpad zero,
    /// latches zero and VRAM colour 0.
    pub fn new(rom: &[u8]) -> Machine {
        let map = IoMap {
            ranges: Vec::new(),
            default: AddrClass::Device,
        };
        Machine {
            bus: RefCell::new(Bus {
                rom: rom.to_vec(),
                cart: BTreeMap::new(),
                bitmap_source: None,
                code_reads: 0,
                in_blit: false,
                scratch: [0; 64],
                latch: [0; 256],
                pressed: [0; 256],
                script: Vec::new(),
                clock: 0,
                start: 0,
                ports: Vec::new(),
                reads: Vec::new(),
                vram: vec![[0; 128]; 64],
                writes: Vec::new(),
            }),
            state: State::new(regs::DECLS.len()),
            blocks: HashMap::new(),
            opts: Options::new(map.clone()),
            map,
        }
    }

    /// A machine with the same image and lifted blocks as this one and
    /// fresh state, as [`Machine::new`] gives.
    pub fn fresh(&self) -> Machine {
        let mut m = Machine::new(&self.bus.borrow().rom);
        m.blocks = self.blocks.clone();
        m
    }

    /// Sets the CPU registers.
    pub fn set_cpu(&mut self, c: Cpu) {
        let r = &mut self.state.regs;
        r[regs::A.index()] = u128::from(c.a);
        r[regs::IS.index()] = u128::from(c.is & 0x3F);
        r[regs::DC0.index()] = u128::from(c.dc0);
        r[regs::DC1.index()] = u128::from(c.dc1);
        r[regs::PC1.index()] = u128::from(c.pc1);
        for (reg, bit) in regs::W_BITS {
            r[reg.index()] = u128::from((c.w >> bit) & 1);
        }
    }

    /// The CPU registers.
    pub fn cpu(&self) -> Cpu {
        let r = &self.state.regs;
        let w = regs::W_BITS.iter().fold(0u8, |w, (reg, bit)| {
            w | (((r[reg.index()] & 1) as u8) << bit)
        });
        Cpu {
            a: r[regs::A.index()] as u8,
            w,
            is: r[regs::IS.index()] as u8,
            dc0: r[regs::DC0.index()] as u16,
            dc1: r[regs::DC1.index()] as u16,
            pc1: r[regs::PC1.index()] as u16,
        }
    }

    fn lift(&self, pc: u16) -> Result<Block, String> {
        let window: Vec<u8> = {
            let bus = self.bus.borrow();
            (0..3u16).map(|o| bus.byte(pc.wrapping_add(o))).collect()
        };
        lift_bytes(&window, u64::from(pc), &self.opts)
            .map(|l| l.block)
            .map_err(|e| format!("lift at {pc:#06x}: {e}"))
    }

    /// Runs from `pc` until control reaches `stop` or the clock passes
    /// `limit`; gives the clocks run.
    ///
    /// # Errors
    ///
    /// A lift or run failure, or the limit.
    pub fn run(&mut self, pc: u16, stop: u16, limit: u64) -> Result<u64, String> {
        let begin = self.bus.borrow().clock;
        let mut pc = pc;
        let mut returns = vec![stop];
        while pc != stop {
            let fresh;
            let block = if pc < 0x07FE {
                if !self.blocks.contains_key(&pc) {
                    let b = self.lift(pc)?;
                    self.blocks.insert(pc, b);
                }
                &self.blocks[&pc]
            } else {
                fresh = self.lift(pc)?;
                &fresh
            };
            {
                let mut b = self.bus.borrow_mut();
                b.start = b.clock;
                b.in_blit = (relift_channelf_bios::BLIT..relift_channelf_bios::FONT).contains(&pc);
                if b.clock - begin > limit {
                    if matches!(pc, relift_channelf_bios::DRAW_CHAR | 0x00C1) {
                        return Err(format!(
                            "clock limit at {} on entry to {pc:#06x}",
                            b.clock - begin
                        ));
                    }
                    if b.clock - begin > limit + 17_000_000 {
                        return Err("no call boundary within the clock budget".into());
                    }
                }
            }
            self.state.regs[regs::PC.index()] = u128::from(pc);
            let mut dev = Dev {
                bus: &self.bus,
                map: &self.map,
            };
            let o = interp::run_verified(block, &mut self.state, &mut NoMem, &mut Intr, &mut dev)
                .map_err(|e| format!("run at {pc:#06x}: {e}"))?;
            let next = o.next as u16;
            let bus = self.bus.borrow();
            match bus.byte(pc) {
                0x28 => returns.push(pc.wrapping_add(3)),
                0x0C | 0x1C if returns.pop() != Some(next) => {
                    return Err(format!(
                        "corrupt return to {next:#06x} at {}",
                        bus.clock - begin
                    ));
                }
                _ => {}
            }
            pc = next;
        }
        Ok(self.bus.borrow().clock - begin)
    }

    /// Calls `entry` as a cartridge does with `PI`, from [`RETURN`]: PC1 is
    /// the return address; runs until control is back there.
    ///
    /// # Errors
    ///
    /// As [`Machine::run`].
    pub fn call(&mut self, entry: u16, limit: u64) -> Result<u64, String> {
        let mut c = self.cpu();
        c.pc1 = RETURN;
        self.set_cpu(c);
        self.run(entry, RETURN, limit)
    }

    /// The scratchpad register `r`.
    pub fn r(&self, r: usize) -> u8 {
        self.bus.borrow().scratch[r]
    }

    /// Sets the scratchpad register `r`.
    pub fn set_r(&self, r: usize, v: u8) {
        self.bus.borrow_mut().scratch[r] = v;
    }
}

/// The port log as text: `clock:wP=VV` and `clock:rP=VV`, space-separated.
pub fn port_text(ports: &[PortAccess]) -> String {
    let v: Vec<String> = ports
        .iter()
        .map(|&(t, w, p, v)| format!("{t}:{}{p}={v:02X}", if w { 'w' } else { 'r' }))
        .collect();
    v.join(" ")
}
