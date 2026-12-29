//! Exact startup evidence for generated Sega CD Sub call-table entries.

use std::collections::BTreeMap;

use relift_cpu_m68k::{RESET, regs};
use relift_discover::upload::{Bytes, Map, PrefixEnd, startup_prefix};
use relift_ir::interp::State;
use relift_ir::{Block, Flow, Next, Op, Order, Value, Width};

use crate::arch::{Arch, M68k, PRG_RAM_LEN, SP_BASE};

pub(crate) const BASE: u32 = 0x5ee0;

fn cartridge_commands(cart: &[u8]) -> Option<[Option<u16>; 8]> {
    if cart.len() != 0x1000 {
        return None;
    }
    let pc = u32::from_be_bytes(cart[4..8].try_into().ok()?) as usize;
    if pc & 1 != 0 {
        return None;
    }
    let words: Vec<_> = cart
        .get(pc..)?
        .as_chunks::<2>()
        .0
        .iter()
        .copied()
        .map(u16::from_be_bytes)
        .collect();
    let mut code = words.strip_prefix(&[0x13fc, 2, 0xa1, 0x2001, 0x41f9, 0, 0x1000])?;
    for bank in 0..4 {
        code = code.strip_prefix(&[0x33fc, bank << 6, 0xa1, 0x2002])?;
        code = code.strip_prefix(&[0x43f9, 0x42, 0, 0x303c, 0xffff, 0x32d8, 0x51c8, 0xfffc])?;
    }
    code = code.strip_prefix(&[0x33fc, 0, 0xa1, 0x2002])?;
    let mut commands = [None; 8];
    while let [0x33fc, value, 0xa1, port @ 0x2010..=0x201f, rest @ ..] = code {
        if port & 1 != 0 {
            return None;
        }
        commands[usize::from((port - 0x2010) / 2)] = Some(*value);
        code = rest;
    }
    code = code.strip_prefix(&[0x13fc, 1, 0xa1, 0x2001])?;
    let start = code.len();
    while let [0x33f9, 0xa1, src @ 0x2020..=0x202f, 0xff, dst, rest @ ..] = code {
        if (src | dst) & 1 != 0 {
            return None;
        }
        code = rest;
    }
    let back = u8::try_from(2 * (start - code.len() + 1)).ok()?;
    (back <= 128 && *code.first()? == 0x6000 | u16::from(back.wrapping_neg())).then_some(commands)
}

struct SubBoot<'a> {
    commands: [Option<u16>; 8],
    image: &'a [u8],
    mask: &'a [bool],
    devices: StartupDevices,
    refused_device: &'a mut Option<&'static str>,
    rmw_pc: &'a mut Option<u32>,
}

#[derive(Clone, Copy)]
struct StartupDevices {
    status: [Option<u16>; 8],
    irq_possible: u8,
    clock_started: bool,
    cdc_select: Option<u8>,
    cdc_destination: Option<u8>,
    cdc_may_be_active: bool,
}

impl Default for StartupDevices {
    fn default() -> Self {
        Self {
            status: [None; 8],
            irq_possible: 0x7e,
            clock_started: false,
            cdc_select: None,
            cdc_destination: None,
            cdc_may_be_active: false,
        }
    }
}

fn device_class(addr: u32, size: usize) -> &'static str {
    let end = addr + size as u32 - 1;
    if addr <= 0xff8037 && end >= 0xff8036 {
        return match (addr, size) {
            (0xff8036, 1) => "CDD clock: byte even",
            (0xff8037, 1) => "CDD clock: byte odd",
            (0xff8036, 2) => "CDD clock: value not admitted",
            (0xff8034, 4) => "CDD clock: long fader then clock",
            (0xff8036, 4) => "CDD clock: long clock then status",
            _ => "CDD clock: width",
        };
    }
    if addr >> 1 != end >> 1 || end > 0xff_ffff {
        return "multiple registers";
    }
    match addr {
        0xff0000..=0xff7fff => "PCM",
        0xff8000..=0xffffff => match addr & 0x1fe {
            0x000 => "reset and LEDs",
            0x002 => "memory control",
            0x004..=0x00a => "CDC",
            0x00c | 0x030 => "timer",
            0x00e..=0x02e => "communication",
            0x032 => "interrupt mask",
            0x034 => "fader",
            0x036 => "CDD clock",
            0x038..=0x040 => "CDD status",
            0x042..=0x04a => "CDD command",
            0x04c | 0x04e => "font",
            0x058..=0x066 => "graphics",
            _ => "other gate",
        },
        _ => "unmapped",
    }
}

impl StartupDevices {
    fn write(&mut self, addr: u32, data: &[u8]) -> Result<(), &'static str> {
        if !matches!(data.len(), 1 | 2 | 4) || (data.len() > 1 && addr & 1 != 0) {
            return Err("unaligned device write");
        }
        let end = addr + data.len() as u32 - 1;
        match (addr, end) {
            (0x080000..=0x0dffff, 0x080000..=0x0dffff)
            | (0xfe0000..=0xfeffff, 0xfe0000..=0xfeffff)
            | (0xff0000..=0xff0011, 0xff0000..=0xff0011)
            | (0xff2000..=0xff3fff, 0xff2000..=0xff3fff) => return Ok(()),
            (0xff8010..=0xff801e, _) if data.len() == 2 => return Ok(()),
            (0xff8036, 0xff8036) if data == [0] => return Ok(()),
            (0xff8036 | 0xff8037, 0xff8037) if matches!(data, [0 | 4] | [0, 0 | 4]) => {
                self.clock_started |= data.last() == Some(&4);
                return Ok(());
            }
            (0xff8000..=0xff8033, 0xff8000..=0xff8033) => {}
            _ => return Err("unmodeled device write"),
        }
        let mut staged = *self;
        for (offset, &value) in data.iter().enumerate() {
            staged.gate_byte(addr + offset as u32, value)?;
        }
        if let [high, low] = data
            && (0xff8020..=0xff802e).contains(&addr)
        {
            staged.status[((addr - 0xff8020) / 2) as usize] =
                Some(u16::from_be_bytes([*high, *low]));
        }
        *self = staged;
        Ok(())
    }

    fn gate_byte(&mut self, addr: u32, value: u8) -> Result<(), &'static str> {
        match addr {
            0xff8001 if value & 1 == 0 => return Err("peripheral reset"),
            0xff8002 if value != 0 => return Err("PRG protection"),
            0xff8003 if value & !0x1d != 0 => return Err("Word RAM control"),
            0xff8004 => {
                if self.cdc_may_be_active {
                    return Err("CDC");
                }
                self.cdc_destination = Some(value & 7);
            }
            0xff8005 => self.cdc_select = Some(value & 15),
            0xff8007 => {
                let selector = self.cdc_select.ok_or("CDC")?;
                match selector {
                    1 => {
                        if value & 2 == 0 {
                            self.cdc_may_be_active = false;
                        }
                    }
                    2..=5 | 7..=9 => {}
                    6 if matches!(self.cdc_destination, Some(2 | 3 | 4 | 7)) => {
                        self.cdc_may_be_active = true;
                    }
                    _ => return Err("CDC"),
                }
                self.cdc_select = Some((selector + 1) & 15);
            }
            0xff8020..=0xff802f => self.status[((addr - 0xff8020) / 2) as usize] = None,
            0xff8033 if self.clock_started => self.irq_possible |= value & 0x7e,
            0xff8033 => self.irq_possible = value & 0x7e,
            0xff8000..=0xff8003 | 0xff8006 | 0xff800a..=0xff800f | 0xff8030..=0xff8032 => {}
            _ => return Err("unmodeled gate write"),
        }
        Ok(())
    }
}

fn read_class(addr: u32) -> &'static str {
    match addr {
        0x080000..=0x0dffff => "Word RAM",
        0xfe0000..=0xfeffff => "backup RAM",
        0xff8000..=0xffffff => match addr & 0x1fe {
            0x004 => "CDC mode",
            0x006 => "CDC register",
            0x008 => "CDC host",
            0x00a => "CDC DMA",
            0x00c => "stopwatch",
            0x00e => "communication flags",
            0x010..=0x01e => "Main command",
            0x020..=0x02e => "Sub status",
            0x036 => "CDD clock",
            0x050..=0x056 => "font",
            0x068 | 0x100..=0x1fe => "subcode",
            _ => device_class(addr, 1),
        },
        _ => device_class(addr, 1),
    }
}

fn next_flags(arch: &M68k, pc: u64) -> Option<&'static str> {
    let current = arch.lift(pc)?;
    let next = arch.lift(pc + u64::from(current.len))?;
    let mut flags = 0u32;
    for inst in &current.block.insts {
        if let Op::Set(r @ (regs::X | regs::N | regs::Z | regs::C | regs::V), _) = inst.op {
            flags |= 1 << r.index();
        }
    }
    if flags == 0 {
        return None;
    }
    for inst in &next.block.insts {
        match inst.op {
            Op::Get(r) if r.index() < 32 && flags & (1 << r.index()) != 0 => {
                return Some(": next reads flags");
            }
            Op::Set(r, _) if r.index() < 32 => flags &= !(1 << r.index()),
            _ => (),
        }
    }
    (flags == 0).then_some(": next replaces flags")
}

impl SubBoot<'_> {
    fn reset_read_form(&mut self, pc: u32, addr: u32) -> Option<&'static str> {
        let op = u16::from_be_bytes([self.byte(pc)?, self.byte(pc + 1)?]);
        Some(match op {
            0x0800..=0x083f => match (addr & 1, self.byte(pc + 3)? & 7) {
                (0, 0..=1) => "reset and LEDs: bit test LED",
                (1, 0) => "reset and LEDs: bit test RES0",
                (1, 4..=7) => "reset and LEDs: bit test version",
                _ => "reset and LEDs: bit test zero",
            },
            0x1000..=0x1fff | 0x3000..=0x3fff if op & 0x01c0 >= 0x80 => {
                "reset and LEDs: stored read"
            }
            0x1000..=0x1fff | 0x4a00..=0x4a3f => "reset and LEDs: byte read",
            0x3000..=0x3fff | 0x4a40..=0x4a7f => "reset and LEDs: word read",
            0x2000..=0x2fff if op & 0x01c0 >= 0x80 => "reset and LEDs: long move to memory",
            0x2000..=0x2fff => "reset and LEDs: long move to register",
            _ => match relift_cpu_m68k::decode(op).ast() {
                "MOVEM" => "reset and LEDs: MOVEM",
                "CMP" | "CMPA" | "CMPI" | "CMPM" => "reset and LEDs: compare",
                "AND" if op & 0x100 == 0 => "reset and LEDs: masked read",
                "OR" if op & 0x100 == 0 => "reset and LEDs: logic",
                "ADD" | "SUB" if op & 0x100 == 0 => "reset and LEDs: arithmetic",
                "ADDA" | "SUBA" | "DIVS_W" | "DIVU_W" | "MULS_W" | "MULU_W" => {
                    "reset and LEDs: arithmetic"
                }
                ast => {
                    let form = match ast {
                        "BITOP_D" | "BITOP_S" => match op & 0xc0 {
                            0x40 => "reset and LEDs: bit change",
                            0x80 => "reset and LEDs: bit clear",
                            0xc0 => "reset and LEDs: bit set",
                            _ => return Some("reset and LEDs: other read"),
                        },
                        "TAS" => "reset and LEDs: TAS",
                        "AND" | "ANDI" => "reset and LEDs: masked read",
                        "OR" | "ORI" | "EOR" | "EORI" | "NOT" => "reset and LEDs: logic",
                        "ADD" | "SUB" | "ADDI" | "SUBI" | "ADDQ" | "SUBQ" | "NEG" | "NEGX" => {
                            "reset and LEDs: arithmetic"
                        }
                        _ => return Some("reset and LEDs: other read"),
                    };
                    *self.rmw_pc = Some(pc);
                    form
                }
            },
        })
    }

    fn startup_read(&self, pc: u32, addr: u32, startup: bool) -> Option<u8> {
        if !startup || !(0xff8010..=0xff802f).contains(&addr) {
            return None;
        }
        let opcode = u16::from_be_bytes([self.byte(pc)?, self.byte(pc + 1)?]);
        if opcode & 0xf1ff != 0x3039 || self.long(pc + 2)? != addr & !1 {
            return None;
        }
        let word = if addr < 0xff8020 {
            self.commands[((addr - 0xff8010) / 2) as usize]?
        } else {
            self.devices.status[((addr - 0xff8020) / 2) as usize]?
        };
        Some(word.to_be_bytes()[(addr & 1) as usize])
    }

    fn byte(&self, addr: u32) -> Option<u8> {
        let i = addr as usize;
        self.mask
            .get(i)
            .copied()
            .unwrap_or(false)
            .then(|| self.image[i])
    }

    fn long(&self, addr: u32) -> Option<u32> {
        Some(u32::from_be_bytes([
            self.byte(addr)?,
            self.byte(addr + 1)?,
            self.byte(addr + 2)?,
            self.byte(addr + 3)?,
        ]))
    }
}

fn prg_access(block: &Block, addr: Value, width: Width) -> Option<std::ops::Range<usize>> {
    let Op::Const(address) = block.insts[addr.index()].op else {
        return None;
    };
    let start = (address.get() & 0xff_ffff) as usize;
    let size = match width.bits() {
        8 => 1,
        16 => 2,
        32 => 4,
        _ => return None,
    };
    let end = start + size;
    (end <= PRG_RAM_LEN as usize && (size == 1 || start & 1 == 0)).then_some(start..end)
}

fn dead_outputs(
    boot: &SubBoot<'_>,
    arch: &dyn Arch,
    block: &Block,
    known: &[bool],
    ram: &[Option<u8>],
) -> Option<()> {
    let mut outputs = 0u32;
    let mut store = None;
    let mut unknown = false;
    for inst in &block.insts {
        match inst.op {
            Op::Const(_) | Op::Tick(_) | Op::Extract(..) | Op::Ext(..) | Op::Cmp(..) => (),
            Op::Get(r) if r.index() < 8 => unknown |= !known[r.index()],
            Op::Set(r, _)
                if r.index() < 8 || matches!(r, regs::N | regs::Z | regs::C | regs::V) =>
            {
                outputs |= 1 << r.index();
            }
            Op::Load {
                addr,
                order: Order::Plain,
                ..
            } if store.is_none() => {
                let lanes = prg_access(block, addr, inst.width?)?;
                unknown |= ram.get(lanes)?.contains(&None);
            }
            Op::Store {
                addr,
                value,
                order: Order::Plain,
                ..
            } if store.is_none() => {
                store = Some(prg_access(block, addr, block.width_of(value)?)?);
            }
            _ => return None,
        }
    }
    if !unknown || block.exit.flow != Flow::Jump {
        return None;
    }
    let Next::Const(next) = block.exit.next else {
        return None;
    };
    let kill = arch.lift(next)?;
    let end = next.checked_add(u64::from(kill.len))?;
    if kill.len == 0
        || end > u64::from(PRG_RAM_LEN)
        || (next..end).any(|pc| {
            boot.byte(pc as u32)
                .is_none_or(|byte| ram.get(pc as usize) != Some(&Some(byte)))
        })
        || kill.block.exit.flow != Flow::Jump
        || kill.block.exit.next != Next::Const(end)
        || store
            .as_ref()
            .is_some_and(|s| s.start < end as usize && s.end > block.pc as usize)
    {
        return None;
    }
    for inst in &kill.block.insts {
        match inst.op {
            Op::Const(_) | Op::Tick(_) => (),
            Op::Set(r, _)
                if r.index() < 8 || matches!(r, regs::N | regs::Z | regs::C | regs::V) =>
            {
                outputs &= !(1 << r.index());
            }
            Op::Store {
                addr,
                value,
                order: Order::Plain,
                ..
            } => {
                if store.take()? != prg_access(&kill.block, addr, kill.block.width_of(value)?)? {
                    return None;
                }
            }
            _ => return None,
        }
    }
    (outputs == 0 && store.is_none()).then_some(())
}

impl Map for SubBoot<'_> {
    type Moment = ();

    fn end(&self) {}

    fn addr(&self, a: u32) -> u32 {
        a & 0xff_ffff
    }
    fn rom(&self, _: u32) -> Option<u8> {
        None
    }
    fn ram_len(&self) -> usize {
        PRG_RAM_LEN as usize
    }
    fn ram(&self, a: u32) -> Option<usize> {
        (a < PRG_RAM_LEN).then_some(a as usize)
    }
    fn window_len(&self) -> usize {
        (SP_BASE - BASE) as usize
    }
    fn window(&self, a: u32) -> Option<usize> {
        (BASE..SP_BASE).contains(&a).then(|| (a - BASE) as usize)
    }
    fn device_read(&mut self, _: u32) -> Option<u8> {
        None
    }
    fn device_read_at(&mut self, pc: u32, addr: u32, startup: bool) -> Option<u8> {
        let byte = self.startup_read(pc, addr, startup);
        if startup && byte.is_none() {
            *self.refused_device = Some(match read_class(addr) {
                "reset and LEDs" => self.reset_read_form(pc, addr).unwrap_or("reset and LEDs"),
                class => class,
            });
        }
        byte
    }
    fn device_write(&mut self, _: u32, _: u8) -> Option<()> {
        None
    }
    fn startup(&self) -> Option<(u32, Option<u32>)> {
        let sp = self.long(0)? & 0xff_ffff;
        let pc = self.long(4)? & 0xff_ffff;
        ((4..=PRG_RAM_LEN).contains(&sp) && sp & 1 == 0 && pc < PRG_RAM_LEN && pc & 1 == 0)
            .then_some((pc, Some(sp)))
    }
    fn startup_only(&self) -> bool {
        true
    }
    fn startup_ram(&self, write: &mut dyn FnMut(u32, u8)) {
        for (i, (&byte, &known)) in self.image.iter().zip(self.mask).enumerate() {
            if known {
                write(i as u32, byte);
            }
        }
    }
    fn startup_regs(&self) -> &[usize] {
        &[
            regs::T1.0 as usize,
            regs::S.0 as usize,
            regs::IPL.0 as usize,
            regs::PSTATE.0 as usize,
        ]
    }
    fn startup_device_write(&mut self, addr: u32, data: &[u8]) -> Result<(), &'static str> {
        let result = self.devices.write(addr, data);
        if result == Err("unmodeled device write") {
            *self.refused_device = Some(device_class(addr, data.len()));
        }
        result
    }
    fn startup_unknown_register(&mut self, block: &Block, known: &[bool], partial: &[u128]) {
        for inst in &block.insts {
            if let Op::Store { addr, value, .. } = inst.op
                && let Op::Const(a) = block.insts[addr.index()].op
                && self.addr(a.get() as u32) == 0xff8036
                && block.width_of(value).is_some_and(|w| w.bits() == 16)
                && let Op::Extract(source, 0) = block.insts[value.index()].op
                && let Op::Get(r) = block.insts[source.index()].op
                && r.index() < 8
                && !known[r.index()]
                && partial[r.index()] & 0xffff != 0xffff
            {
                *self.refused_device = Some("CDD clock: value unknown");
            }
        }
    }
    fn startup_partial_register(&self, slot: usize) -> bool {
        slot < 8
    }
    fn startup_dead(
        &self,
        arch: &dyn Arch,
        block: &Block,
        known: &[bool],
        ram: &[Option<u8>],
    ) -> bool {
        dead_outputs(self, arch, block, known, ram).is_some()
    }
    fn startup_intrinsic_stop(&self, name: &'static str) -> Option<&'static str> {
        (name == RESET).then_some("CPU reset")
    }
    fn startup_boundary(&self, state: &State) -> Option<&'static str> {
        let mask = (1u16 << (state.regs[regs::IPL.index()].min(7) + 1)) - 1;
        (u16::from(self.devices.irq_possible) & !mask != 0).then_some("interrupt")
    }
    fn startup_code_byte(&self, addr: u32) -> Option<u8> {
        self.byte(addr)
    }
    fn intrinsic(
        name: &'static str,
        args: &[u128],
        bus: &mut dyn Bytes,
    ) -> Result<u128, Option<String>> {
        if name == relift_cpu_m68k::TAS
            && let [addr] = args
            && read_class(*addr as u32 & 0xff_ffff) == "reset and LEDs"
        {
            let _ = bus.rbyte(*addr as u32);
        }
        Err(None)
    }
    fn sentinel(&self) -> u64 {
        u64::MAX
    }
    fn start(&self, st: &mut State, _: &mut dyn FnMut(u32, u8)) {
        regs::set_sr(&mut st.regs, 0x2700);
    }
    fn next(&self, next: u64) -> u64 {
        next
    }
}

pub(crate) fn recover(
    arch: &M68k,
    image: &[u8],
    mask: &[bool],
    cart: &[u8],
    counts: &mut BTreeMap<&'static str, usize>,
    evidence: &mut Vec<u8>,
) -> BTreeMap<u32, [u8; 6]> {
    let mut refused_device = None;
    let mut rmw_pc = None;
    let Some(prefix) = startup_prefix(
        arch,
        SubBoot {
            image,
            mask,
            commands: cartridge_commands(cart).unwrap_or_default(),
            devices: StartupDevices::default(),
            refused_device: &mut refused_device,
            rmw_pc: &mut rmw_pc,
        },
        regs::DECLS.len(),
    ) else {
        counts.insert("reset vector or stack unknown", 1);
        evidence.extend_from_slice(b"SCT1\nreset vector or stack unknown\n");
        return BTreeMap::new();
    };
    let reason = match prefix.reason {
        PrefixEnd::UnknownRegister => "unknown register or count",
        PrefixEnd::UnknownSource => "unknown PRG source",
        PrefixEnd::DeviceRead if refused_device == Some("reset and LEDs: TAS") => {
            "unsupported startup path"
        }
        PrefixEnd::DeviceRead => "hardware or external input",
        PrefixEnd::DeviceWrite(reason) | PrefixEnd::UnsafeStartup(reason) => reason,
        PrefixEnd::ChangedCode => "startup instruction changed",
        PrefixEnd::WatchedTransfer => "transfer into startup table",
        PrefixEnd::Budget => "startup proof budget",
        PrefixEnd::Unsupported => "unsupported startup path",
        PrefixEnd::End => "startup ended",
    };
    counts.insert(reason, 1);
    if let Some(device) = refused_device {
        let flags = rmw_pc.map_or("", |pc| {
            next_flags(arch, u64::from(pc)).unwrap_or(": flags unresolved")
        });
        evidence.extend_from_slice(format!("SCT2\n{reason}\n{device}{flags}\n").as_bytes());
    } else {
        evidence.extend_from_slice(format!("SCT1\n{reason}\n").as_bytes());
    }
    let mut entries = BTreeMap::new();
    let mut next = 0;
    for i in prefix.anchors {
        if i < next || i & 1 != 0 || i + 6 > prefix.bytes.len() {
            continue;
        }
        let part = &prefix.bytes[i..i + 6];
        let pc = BASE + i as u32;
        if part[..2] != [Some(0x4e), Some(0xf9)] {
            continue;
        }
        if part.contains(&None) {
            *counts.entry("incomplete entry").or_default() += 1;
            continue;
        }
        let bytes: [u8; 6] = std::array::from_fn(|k| part[k].unwrap());
        let target = destination(bytes);
        if target < 0x100
            || target & 1 != 0
            || (BASE..SP_BASE).contains(&target)
            || arch.lift(u64::from(target)).is_none()
        {
            *counts.entry("destination not liftable").or_default() += 1;
            continue;
        }
        entries.insert(pc, bytes);
        next = i + 6;
    }
    entries
}

pub(crate) fn destination(bytes: [u8; 6]) -> u32 {
    u32::from_be_bytes([0, bytes[3], bytes[4], bytes[5]])
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::rc::Rc;

    #[test]
    fn accepts_a_complete_entry_beside_refused_entries() {
        let mut bytes = vec![0; PRG_RAM_LEN as usize];
        let mut mask = vec![false; bytes.len()];
        for (at, words) in [
            (0, &[0, 0x5e00, 0, 0x0200][..]),
            (
                0x0200,
                &[
                    0x31fc, 0x4ef9, 0x5f28, 0x21fc, 0, 0x0300, 0x5f2a, 0x31fc, 0x4ef9, 0x5f2e,
                    0x21fc, 0, 0x0301, 0x5f30, 0x31fc, 0x4ef9, 0x5f34, 0x7000, 0x3039, 0x00ff,
                    0x8010,
                ][..],
            ),
            (0x0300, &[0x4e75][..]),
        ] {
            for (i, &word) in words.iter().enumerate() {
                let at = at + 2 * i;
                bytes[at..at + 2].copy_from_slice(&u16::to_be_bytes(word));
                mask[at..at + 2].fill(true);
            }
        }
        let arch = M68k::sub(Rc::from(bytes.as_slice()), Rc::from(mask.as_slice()));
        let mut counts = BTreeMap::new();
        assert_eq!(
            recover(&arch, &bytes, &mask, &[], &mut counts, &mut Vec::new()),
            BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])])
        );
        assert_eq!(
            counts,
            BTreeMap::from([
                ("hardware or external input", 1),
                ("destination not liftable", 1),
                ("incomplete entry", 1)
            ])
        );
    }

    fn recover_after(startup: &[u16]) -> (BTreeMap<u32, [u8; 6]>, BTreeMap<&'static str, usize>) {
        recover_evidence(startup, &[], &mut Vec::new())
    }

    fn recover_evidence(
        startup: &[u16],
        cart: &[u8],
        evidence: &mut Vec<u8>,
    ) -> (BTreeMap<u32, [u8; 6]>, BTreeMap<&'static str, usize>) {
        let body: Vec<u16> = startup
            .iter()
            .copied()
            .chain([
                0x31fc, 0x4ef9, 0x5f28, 0x21fc, 0, 0x0300, 0x5f2a, 0x7000, 0x3039, 0x00ff, 0x8010,
            ])
            .collect();
        let mut bytes = vec![0; PRG_RAM_LEN as usize];
        let mut mask = vec![false; bytes.len()];
        for (at, words) in [
            (0, &[0, 0x5e00, 0, 0x0200][..]),
            (0x0200, body.as_slice()),
            (0x0300, &[0x4e75][..]),
        ] {
            for (i, &word) in words.iter().enumerate() {
                let at = at + 2 * i;
                bytes[at..at + 2].copy_from_slice(&word.to_be_bytes());
                mask[at..at + 2].fill(true);
            }
        }
        let arch = M68k::sub(Rc::from(bytes.as_slice()), Rc::from(mask.as_slice()));
        let mut counts = BTreeMap::new();
        let table = recover(&arch, &bytes, &mask, cart, &mut counts, evidence);
        (table, counts)
    }

    fn expect_startup_entry(program: &[u16]) {
        let (table, counts) = recover_after(program);
        assert_eq!(
            table,
            BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])]),
            "{counts:?}"
        );
        assert_eq!(counts, BTreeMap::from([("hardware or external input", 1)]));
    }

    fn expect_startup_stop(program: &[u16], reason: &'static str) {
        let (table, counts) = recover_after(program);
        assert!(table.is_empty(), "{table:?}");
        assert_eq!(counts, BTreeMap::from([(reason, 1)]));
    }

    #[test]
    fn discarded_clear_read_still_stops_at_the_reset_write() {
        expect_startup_stop(&[0x4239, 0xff, 0x8001], "peripheral reset");
    }

    #[test]
    fn locked_tas_still_stops_at_the_intrinsic() {
        for port in [0x8000, 0x8002] {
            let mut evidence = Vec::new();
            let (table, counts) =
                recover_evidence(&[0x4af9, 0xff, port, 0x6b02], &[], &mut evidence);
            assert!(table.is_empty());
            assert_eq!(counts, BTreeMap::from([("unsupported startup path", 1)]));
            if port == 0x8000 {
                assert_eq!(
                    evidence,
                    b"SCT2\nunsupported startup path\nreset and LEDs: TAS: next reads flags\n"
                );
            } else {
                assert_eq!(evidence, b"SCT1\nunsupported startup path\n");
            }
        }
    }

    #[test]
    fn reset_read_forms_only_classify_the_refusal() {
        for (words, form) in [
            (&[0x0839, 2, 0xff, 0x8000][..], "bit test zero"),
            (&[0x0838, 3, 0x8001], "bit test zero"),
            (&[0x0839, 1, 0xff, 0x8000], "bit test LED"),
            (&[0x0839, 7, 0xff, 0x8001], "bit test version"),
            (&[0x0839, 0, 0xff, 0x8001], "bit test RES0"),
            (&[0x0839, 8, 0xff, 0x8001], "bit test RES0"),
            (&[0x4a39, 0xff, 0x8001], "byte read"),
            (&[0x4a79, 0xff, 0x8000], "word read"),
            (&[0x7000, 0x1039, 0xff, 0x8001], "byte read"),
            (&[0x31f9, 0xff, 0x8000, 0x0400], "stored read"),
            (&[0x7001, 0xc039, 0xff, 0x8001], "masked read"),
            (
                &[0x0239, 1, 0xff, 0x8001, 0x6702],
                "masked read: next reads flags",
            ),
            (&[0x2039, 0xff, 0x8000], "long move to register"),
            (&[0x21f9, 0xff, 0x8000, 0x0400], "long move to memory"),
            (&[0x4cf9, 1, 0xff, 0x8000], "MOVEM"),
            (
                &[0x08f9, 0, 0xff, 0x8001, 0x6702],
                "bit set: next reads flags",
            ),
            (
                &[0x08b9, 0, 0xff, 0x8001, 0x7000],
                "bit clear: next replaces flags",
            ),
            (
                &[0x0879, 0, 0xff, 0x8001, 0x4e71],
                "bit change: flags unresolved",
            ),
            (
                &[0x7000, 0x01f9, 0xff, 0x8001, 0x6b02],
                "bit set: flags unresolved",
            ),
            (
                &[0x5239, 0xff, 0x8001, 0x7000],
                "arithmetic: flags unresolved",
            ),
            (&[0x0c39, 1, 0xff, 0x8001], "compare"),
            (&[0x7001, 0x8039, 0xff, 0x8001], "logic"),
            (
                &[0x0039, 1, 0xff, 0x8001, 0x7000],
                "logic: next replaces flags",
            ),
            (&[0x7001, 0xd039, 0xff, 0x8001], "arithmetic"),
            (
                &[0x5239, 0xff, 0x8001, 0x6602],
                "arithmetic: next reads flags",
            ),
            (&[0x4ab9, 0xff, 0x8000], "other read"),
        ] {
            let mut evidence = Vec::new();
            let (table, counts) = recover_evidence(words, &[], &mut evidence);
            assert!(table.is_empty());
            assert_eq!(
                counts,
                BTreeMap::from([("hardware or external input", 1)]),
                "{form}"
            );
            assert_eq!(
                evidence,
                format!("SCT2\nhardware or external input\nreset and LEDs: {form}\n").as_bytes(),
                "{form}"
            );
        }
    }

    #[test]
    fn startup_read_labels_describe_the_first_unproved_lane_only() {
        for (bank, port, label) in [
            (8, 0, "Word RAM"),
            (0x10, 0, "unmapped"),
            (0xfe, 0, "backup RAM"),
            (0xff, 0x2000, "PCM"),
            (0xff, 0x8000, "reset and LEDs: word read"),
            (0xff, 0x8002, "memory control"),
            (0xff, 0x8004, "CDC mode"),
            (0xff, 0x8006, "CDC register"),
            (0xff, 0x8008, "CDC host"),
            (0xff, 0x800a, "CDC DMA"),
            (0xff, 0x800c, "stopwatch"),
            (0xff, 0x800e, "communication flags"),
            (0xff, 0x801e, "Main command"),
            (0xff, 0x802e, "Sub status"),
            (0xff, 0x8030, "timer"),
            (0xff, 0x8032, "interrupt mask"),
            (0xff, 0x8034, "fader"),
            (0xff, 0x8036, "CDD clock"),
            (0xff, 0x8038, "CDD status"),
            (0xff, 0x8042, "CDD command"),
            (0xff, 0x8056, "font"),
            (0xff, 0x8058, "graphics"),
            (0xff, 0x8068, "subcode"),
            (0xff, 0x81fe, "subcode"),
            (0xff, 0x8070, "other gate"),
            (0xff, 0x8236, "CDD clock"),
        ] {
            let mut evidence = Vec::new();
            let (table, counts) =
                recover_evidence(&[0x7000, 0x3039, bank, port], &[], &mut evidence);
            assert!(table.is_empty());
            assert_eq!(counts, BTreeMap::from([("hardware or external input", 1)]));
            assert_eq!(
                evidence,
                format!("SCT2\nhardware or external input\n{label}\n").as_bytes()
            );
        }
        let mut evidence = Vec::new();
        let (_, counts) = recover_evidence(
            &[
                0x33fc, 1, 0xff, 0x8020, 0x7000, 0x3039, 0xff, 0x8020, 0x3038, 0x0400,
            ],
            &[],
            &mut evidence,
        );
        assert_eq!(counts, BTreeMap::from([("unknown PRG source", 1)]));
        assert_eq!(evidence, b"SCT1\nunknown PRG source\n");
    }

    #[test]
    fn cdd_clock_allows_only_masked_plain_control_writes() {
        for value in [0, 4] {
            expect_startup_entry(&[0x33fc, value, 0x00ff, 0x8036]);
            expect_startup_entry(&[
                0x33fc, 0, 0x00ff, 0x8032, 0x46fc, 0x2000, 0x33fc, value, 0x00ff, 0x8036,
            ]);
        }
        expect_startup_entry(&[
            0x33fc, 0x10, 0x00ff, 0x8032, 0x46fc, 0x2400, 0x33fc, 4, 0x00ff, 0x8036,
        ]);
    }

    #[test]
    fn cdd_clock_preserves_pending_interrupts_and_opaque_reads() {
        expect_startup_stop(
            &[
                0x33fc, 0x10, 0x00ff, 0x8032, 0x33fc, 4, 0x00ff, 0x8036, 0x33fc, 0, 0x00ff, 0x8036,
                0x33fc, 0, 0x00ff, 0x8032, 0x46fc, 0x2300,
            ],
            "interrupt",
        );
        for level in [4, 5, 6] {
            expect_startup_stop(
                &[
                    0x33fc,
                    1 << level,
                    0x00ff,
                    0x8032,
                    0x33fc,
                    4,
                    0x00ff,
                    0x8036,
                    0x33fc,
                    0,
                    0x00ff,
                    0x8032,
                    0x46fc,
                    0x2000,
                ],
                "interrupt",
            );
        }
        expect_startup_stop(
            &[
                0x33fc, 0x10, 0x00ff, 0x8032, 0x46fc, 0x2300, 0x33fc, 4, 0x00ff, 0x8036,
            ],
            "interrupt",
        );
        expect_startup_stop(
            &[
                0x33fc, 0, 0x00ff, 0x8032, 0x33fc, 4, 0x00ff, 0x8036, 0x33fc, 0x10, 0x00ff, 0x8032,
                0x33fc, 0, 0x00ff, 0x8032, 0x46fc, 0x2300,
            ],
            "interrupt",
        );
        for port in [0x8004, 0x8006, 0x8036, 0x8038, 0x8042] {
            expect_startup_stop(
                &[0x33fc, 4, 0x00ff, 0x8036, 0x7000, 0x3039, 0x00ff, port],
                "hardware or external input",
            );
        }
    }

    #[test]
    fn cdd_clock_bytes_preserve_lane_and_interrupt_boundaries() {
        for (port, value) in [(0x8036, 0), (0x8037, 0), (0x8037, 4)] {
            expect_startup_entry(&[0x13fc, value, 0x00ff, port]);
            expect_startup_stop(
                &[0x13fc, value, 0x00ff, port, 0x7000, 0x1039, 0x00ff, port],
                "hardware or external input",
            );
        }
        expect_startup_stop(
            &[
                0x33fc, 0x10, 0x00ff, 0x8032, 0x13fc, 4, 0x00ff, 0x8037, 0x13fc, 0, 0x00ff, 0x8036,
                0x33fc, 0, 0x00ff, 0x8032, 0x46fc, 0x2300,
            ],
            "interrupt",
        );
        expect_startup_stop(&[0x13c1, 0x00ff, 0x8037], "unknown register or count");
        expect_startup_stop(&[0x13fc, 4, 0x00ff, 0x8237], "unmodeled device write");
    }

    #[test]
    fn cdd_clock_refusals_report_only_categories() {
        let device = "unmodeled device write";
        for (body, boundary, label) in [
            (
                &[0x33c1, 0x00ff, 0x8036][..],
                "unknown register or count",
                "CDD clock: value unknown",
            ),
            (
                &[0x33fc, 1, 0x00ff, 0x8036],
                device,
                "CDD clock: value not admitted",
            ),
            (
                &[0x33fc, 0x0104, 0x00ff, 0x8036],
                device,
                "CDD clock: value not admitted",
            ),
            (&[0x13fc, 1, 0x00ff, 0x8037], device, "CDD clock: byte odd"),
            (&[0x13fc, 4, 0x00ff, 0x8036], device, "CDD clock: byte even"),
            (
                &[0x23fc, 0, 4, 0x00ff, 0x8034],
                device,
                "CDD clock: long fader then clock",
            ),
            (
                &[0x23fc, 4, 0, 0x00ff, 0x8036],
                device,
                "CDD clock: long clock then status",
            ),
            (&[0x33fc, 4, 0x00ff, 0x8236], device, "CDD clock"),
        ] {
            let mut evidence = Vec::new();
            let (table, counts) = recover_evidence(body, &[], &mut evidence);
            assert!(table.is_empty());
            assert_eq!(counts, BTreeMap::from([(boundary, 1)]));
            assert_eq!(evidence, format!("SCT2\n{boundary}\n{label}\n").as_bytes());
        }
    }

    #[test]
    fn command_word_writes_never_supply_sub_readback() {
        for port in (0x8010..=0x801e).step_by(2) {
            expect_startup_entry(&[0x33fc, 0x1357, 0x00ff, port]);
            expect_startup_stop(
                &[0x33fc, 0x1357, 0x00ff, port, 0x7000, 0x3039, 0x00ff, port],
                "hardware or external input",
            );
        }
    }

    #[test]
    fn command_word_keeps_the_pre_release_cartridge_value() {
        let mut words: Vec<u16> = vec![0x13fc, 2, 0xa1, 0x2001, 0x41f9, 0, 0x1000];
        for bank in 0..4 {
            words.extend([
                0x33fc,
                bank << 6,
                0xa1,
                0x2002,
                0x43f9,
                0x42,
                0,
                0x303c,
                0xffff,
                0x32d8,
                0x51c8,
                0xfffc,
            ]);
        }
        words.extend([
            0x33fc, 0, 0xa1, 0x2002, 0x33fc, 0x2468, 0xa1, 0x2012, 0x13fc, 1, 0xa1, 0x2001, 0x60fe,
        ]);
        let mut cart = vec![0; 0x1000];
        cart[4..8].copy_from_slice(&0x200u32.to_be_bytes());
        for (slot, value) in cart[0x200..].as_chunks_mut::<2>().0.iter_mut().zip(words) {
            slot.copy_from_slice(&value.to_be_bytes());
        }
        let program = [
            0x33fc, 0x1357, 0x00ff, 0x8012, 0x7000, 0x3039, 0x00ff, 0x8012, 0x0c40, 0x2468, 0x6702,
            0x60fe,
        ];
        let (table, counts) = recover_evidence(&program, &cart, &mut Vec::new());
        assert_eq!(
            table,
            BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])]),
            "{counts:?}"
        );
    }

    #[test]
    fn command_word_rejects_other_lanes_and_unknown_data() {
        assert_eq!(
            StartupDevices::default().write(0xff8011, &[0, 4]),
            Err("unaligned device write")
        );
        for program in [
            &[0x13fc, 0x12, 0x00ff, 0x8010][..],
            &[0x13fc, 0x12, 0x00ff, 0x8011],
            &[0x23fc, 1, 2, 0x00ff, 0x800e],
            &[0x23fc, 1, 2, 0x00ff, 0x8010],
            &[0x23fc, 1, 2, 0x00ff, 0x801e],
            &[0x33fc, 0x1357, 0x00ff, 0x8008],
        ] {
            expect_startup_stop(program, "unmodeled gate write");
        }
        expect_startup_stop(&[0x33fc, 0x1357, 0x00ff, 0x8210], "unmodeled device write");
        expect_startup_stop(&[0x33c1, 0x00ff, 0x8010], "unknown register or count");
    }

    #[test]
    fn next_table_reads_only_the_last_complete_sub_status_word() {
        for port in (0x8020..=0x802e).step_by(2) {
            expect_startup_entry(&[
                0x33fc, 0x0246, 0x00ff, port, 0x33fc, 0x1357, 0x00ff, port, 0x7000, 0x3039, 0x00ff,
                port, 0x0c40, 0x1357, 0x6702, 0x60fe,
            ]);
        }
    }

    #[test]
    fn next_table_refuses_unproven_status_reads() {
        for (intervening, port, reason) in [
            (&[][..], 0x8010, "hardware or external input"),
            (&[], 0x8022, "hardware or external input"),
            (&[], 0x800e, "hardware or external input"),
            (&[], 0x8220, "hardware or external input"),
            (&[0x4e70], 0x8020, "CPU reset"),
            (
                &[0x33c1, 0x00ff, 0x8020],
                0x8020,
                "unknown register or count",
            ),
            (
                &[0x23fc, 0x1357, 0, 0x00ff, 0x802e],
                0x802e,
                "hardware or external input",
            ),
            (
                &[0x13fc, 0x13, 0x00ff, 0x8020],
                0x8020,
                "hardware or external input",
            ),
            (
                &[0x13fc, 0x57, 0x00ff, 0x8021],
                0x8020,
                "hardware or external input",
            ),
            (
                &[0x23fc, 0x1357, 0x2468, 0x00ff, 0x8020],
                0x8020,
                "hardware or external input",
            ),
            (&[0x33fc, 0, 0x00ff, 0x8000], 0x8020, "peripheral reset"),
            (&[0x46fc, 0x2000], 0x8020, "interrupt"),
        ] {
            let mut program = vec![0x33fc, 0x1357, 0x00ff, 0x8020];
            program.extend_from_slice(intervening);
            program.extend([0x7000, 0x3039, 0x00ff, port]);
            expect_startup_stop(&program, reason);
        }
    }

    #[test]
    fn next_table_refuses_nonword_status_accesses() {
        for opcode in [0x1039, 0x2039] {
            expect_startup_stop(
                &[
                    0x33fc, 0x1357, 0x00ff, 0x8020, 0x33fc, 0x2468, 0x00ff, 0x8022, 0x7000, opcode,
                    0x00ff, 0x8020,
                ],
                "hardware or external input",
            );
        }
        expect_startup_stop(
            &[
                0x33fc, 0x1357, 0x00ff, 0x8220, 0x7000, 0x3039, 0x00ff, 0x8020,
            ],
            "unmodeled device write",
        );
        expect_startup_stop(
            &[0x7000, 0x3039, 0x00ff, 0x8020],
            "hardware or external input",
        );
    }

    #[test]
    fn next_table_accepts_partial_register_word() {
        expect_startup_entry(&[0x303c, 0x0300, 0x0c40, 0x0300, 0x6602, 0x6002, 0x60fe]);
    }

    #[test]
    fn next_table_refuses_partial_register_word() {
        expect_startup_stop(
            &[
                0x303c, 0x0300, 0x0c80, 0x0000, 0x0300, 0x6602, 0x6002, 0x60fe,
            ],
            "unknown register or count",
        );
    }

    #[test]
    fn next_table_refuses_unknown_high_lanes() {
        expect_startup_stop(
            &[0x123c, 0x12, 0x0c41, 0x12, 0x6702, 0x60fe],
            "unknown register or count",
        );
        expect_startup_stop(
            &[0x323c, 0x1234, 0x21c1, 0x0400],
            "unknown register or count",
        );
        expect_startup_stop(
            &[0x323c, 0x1234, 0x2041, 0x3010],
            "unknown register or count",
        );
    }

    #[test]
    fn next_table_checks_index_width_and_sign_extension() {
        let mut program = [
            0x41f8, 0x0304, 0x303c, 0xfffc, 0x7200, 0x3230, 0x0000, 0x0c41, 0x4e75, 0x6702, 0x60fe,
        ];
        expect_startup_entry(&program);
        program[6] = 0x0800;
        expect_startup_stop(&program, "unknown register or count");
    }

    #[test]
    fn next_table_refuses_undefined_flag_consumers() {
        for suffix in [
            &[0x4840, 0x0c40, 0x0000, 0x6702, 0x60fe][..],
            &[0x0680, 0x0000, 0x0001, 0x6502, 0x60fe],
            &[0x4a80, 0x57c1],
            &[0x4a80, 0x57c9, 0x0004],
            &[0x7200, 0xd301],
            &[0x7200, 0x9301],
            &[0x7200, 0xe351],
        ] {
            let mut body = vec![0x303c, 0xffff];
            body.extend_from_slice(suffix);
            expect_startup_stop(&body, "unknown register or count");
        }
    }

    #[test]
    fn next_table_checks_defined_bits_after_transformations() {
        for body in [
            &[0x103c, 0x0081, 0x4880, 0x48c0, 0x0c80, 0xffff, 0xff81][..],
            &[0x303c, 0x1234, 0x0280, 0, 0x0fff, 0x0c80, 0, 0x0234],
            &[0x303c, 0x1234, 0x4280, 0x0c80, 0, 0],
            &[0x303c, 0x1234, 0x70ff, 0x0c80, 0xffff, 0xffff],
            &[0x303c, 0x1234, 0x103c, 0x0056, 0x0c40, 0x1256],
        ] {
            let mut program = body.to_vec();
            program.extend([0x6702, 0x60fe]);
            expect_startup_entry(&program);
        }
    }

    #[test]
    fn next_table_accepts_dead_prg_load() {
        expect_startup_entry(&[0x2038, 0x0400, 0x7000, 0x6702, 0x60fe]);
    }

    #[test]
    fn next_table_refuses_dead_prg_load() {
        expect_startup_stop(
            &[0x2038, 0x0400, 0x4a80, 0x6702, 0x60fe],
            "unknown PRG source",
        );
    }

    fn mixed_writer_case(opcode: u16, value: u16) -> Vec<u16> {
        use crate::engine::{Engine, Limits};

        let words = vec![
            0x31c0, 0x5f28, opcode, value, 0x5f28, 0x21fc, 0, 0x0300, 0x5f2a, 0x7000, 0x3039,
            0x00ff, 0x8010, 0x60fe,
        ];
        let mut bytes = vec![0; PRG_RAM_LEN as usize];
        let mut mask = vec![false; bytes.len()];
        for (i, word) in words.iter().enumerate() {
            let at = 0x200 + 2 * i;
            bytes[at..at + 2].copy_from_slice(&word.to_be_bytes());
            mask[at..at + 2].fill(true);
        }
        let arch = M68k::sub(Rc::from(bytes), Rc::from(mask));
        let mut walk = Engine::new(&arch, Vec::new(), Limits { steps: 100 });
        walk.watch_writes(BASE - 3, BASE, SP_BASE - 1);
        walk.root(0x200, "mixed startup");
        walk.run_round(&mut Default::default());
        assert!(!walk.truncated);
        let mut evidence = 0;
        for access in walk.accesses.iter().filter(|a| a.write && a.addr == 0x5f28) {
            evidence |= if access.value.is_some() { 1 } else { 2 };
        }
        assert_eq!(evidence, 3);
        words
    }

    #[test]
    fn next_table_accepts_overwritten_unknown_word() {
        expect_startup_entry(&mixed_writer_case(0x31fc, 0x4ef9));
    }

    #[test]
    fn next_table_refuses_surviving_unknown_lane() {
        expect_startup_stop(
            &mixed_writer_case(0x11fc, 0x004e),
            "unknown register or count",
        );
    }

    #[test]
    fn next_table_refuses_live_flags_and_device_aliases() {
        expect_startup_stop(
            &[0x31fc, 0x4e71, 0x020a, 0x2038, 0x0400, 0x7000],
            "unknown PRG source",
        );
        expect_startup_stop(
            &[0x31c1, 0x0204, 0x31fc, 0x4ef9, 0x0204],
            "unknown register or count",
        );
        expect_startup_stop(&[0x2010, 0x7000], "unknown register or count");
        expect_startup_stop(
            &[0x2238, 0x0400, 0x6702, 0x60fe, 0x7200],
            "unknown PRG source",
        );
        expect_startup_stop(
            &[0x7000, 0x2039, 0x00ff, 0x8020, 0x7000],
            "hardware or external input",
        );
        expect_startup_stop(
            &[0x31c1, 0x8020, 0x31fc, 0x4ef9, 0x8020],
            "unknown register or count",
        );
    }

    #[test]
    fn checked_startup_keeps_external_writes_opaque_and_continues() {
        let (table, counts) = recover_after(&[
            0x33fc, 0x0004, 0x00ff, 0x8002, 0x33fc, 0x2468, 0x00ff, 0x8020, 0x33fc, 0x0080, 0x00ff,
            0x800e, 0x33fc, 0x0055, 0x00ff, 0x2000, 0x33fc, 0x1357, 0x0008, 0x0000, 0x33fc, 0x005a,
            0x00fe, 0x0000, 0x33fc, 0x0404, 0x00ff, 0x8004, 0x33fc, 0x0010, 0x00ff, 0x8006, 0x33fc,
            0x0008, 0x00ff, 0x8032,
        ]);
        assert_eq!(table, BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])]));
        assert_eq!(counts.get("hardware or external input"), Some(&1));
        let (table, counts) = recover_after(&[
            0x33fc, 0x0055, 0x00ff, 0x2000, 0x7000, 0x3039, 0x00ff, 0x2000,
        ]);
        assert!(table.is_empty());
        assert_eq!(counts.get("hardware or external input"), Some(&1));
    }

    #[test]
    fn refused_device_labels_do_not_change_the_startup_proof() {
        for (address, label) in [
            (0x0012, "PCM"),
            (0x8034, "fader"),
            (0x8236, "CDD clock"),
            (0x8038, "CDD status"),
            (0x804a, "CDD command"),
            (0x824e, "font"),
            (0x8258, "graphics"),
            (0x8204, "CDC"),
            (0x8202, "memory control"),
            (0x8200, "reset and LEDs"),
            (0x8232, "interrupt mask"),
            (0x8230, "timer"),
            (0x8210, "communication"),
            (0x8070, "other gate"),
        ] {
            assert_eq!(device_class(0xff0000 | u32::from(address), 2), label);
            let (table, counts) = recover_after(&[0x33fc, 0x1234, 0x00ff, address]);
            assert!(table.is_empty());
            assert_eq!(counts, BTreeMap::from([("unmodeled device write", 1)]));
        }
        assert_eq!(device_class(0xff804a, 4), "multiple registers");
        assert_eq!(device_class(0x0e0000, 1), "unmapped");
    }

    #[test]
    fn checked_startup_budget_accepts_a_long_authored_prefix() {
        let (table, counts) = recover_after(&[0x72ff, 0x4e71, 0x51c9, 0xfffc]);
        assert_eq!(table, BTreeMap::from([(0x5f28, [0x4e, 0xf9, 0, 0, 3, 0])]));
        assert_eq!(counts, BTreeMap::from([("hardware or external input", 1)]));
    }

    #[test]
    fn checked_startup_refuses_prg_dma_deliverable_interrupt_and_reset() {
        for (body, reason) in [
            (
                &[0x33fc, 0x0506, 0x00ff, 0x8004, 0x33fc, 0, 0x00ff, 0x8006][..],
                "CDC",
            ),
            (
                &[0x33fc, 0x0008, 0x00ff, 0x8032, 0x46fc, 0x2000][..],
                "interrupt",
            ),
            (&[0x33fc, 0x0104, 0x00ff, 0x8002][..], "PRG protection"),
            (&[0x4e70][..], "CPU reset"),
        ] {
            let (table, counts) = recover_after(body);
            assert!(table.is_empty(), "{reason}");
            assert_eq!(counts, BTreeMap::from([(reason, 1)]));
        }
    }
}
