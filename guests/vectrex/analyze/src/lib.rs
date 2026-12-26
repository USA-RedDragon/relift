//! Vectrex code discovery over the lifted 6809 IR.
//!
//! The bus is one 64 KiB space ([`Image`]): the cartridge at `0x0000`
//! (two PB6-selected banks for a 64 KiB image), RAM at `0xC800`, and the
//! system ROM at `0xE000` only when the user supplies one. Paths of
//! abstract states (each register and RAM byte a known constant or
//! unknown, and the PB6 bank) run from the cartridge entry of each bank,
//! the `code_start` the executive jumps to, and, with a system ROM, from
//! its seven vectors at `0xFFF2`-`0xFFFF`. Each address keeps up to
//! [`Config::states`] distinct states, then joins them, so a subroutine
//! called from a few places returns to each, `RTS` and `RTI` reach the
//! addresses the path pushed, and `JMP [,X]` reaches the entries of a
//! table at a known address. A path that copies code to RAM and jumps
//! there has its bytes from the state; the RAM jump slots the executive
//! reaches IRQ, FIRQ, SWI and NMI through are roots once the cartridge
//! writes a `JMP` there. A write to VIA port B moves the bank. With no
//! system ROM, a transfer into `0xE000`-`0xFFFF` (and the vector of an SWI)
//! is recorded as an external target: the system ROM is the user's own and
//! is lifted when supplied, so with none such a transfer is a named stop at
//! run time, not emulated. A return whose address is not known goes back to the
//! instruction after one of the calls found; any other transfer with no
//! known target, a target with no fixed bytes, an unknown bank, RAM code
//! that changes and bytes that do not lift are reported, never run.

mod eval;
mod image;

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use relift_cpu_m6809::{ENTRY, Group, HALF, LiftError, OTHER, decode, lift_bytes};
use relift_ir::{Block, Flow, Next};

pub use eval::{State, Step, step};
pub use image::{
    FIRST_BANK, Image, Loc, RAM_FIRST, RAM_LAST, RAM_LEN, VIA_FIRST, VIA_LAST, WINDOW, frontend,
    io_map, options, ram_offset,
};

/// The RAM slots the executive jumps through for SWI2 and SWI3, FIRQ, IRQ
/// and SWI and NMI, each a three-byte `JMP` the program may write (the
/// public Vectrex programming notes name them `Vec_SWI2_Vector`,
/// `Vec_FIRQ_Vector`, `Vec_IRQ_Vector` and `Vec_SWI_Vector`).
pub const RAM_VECTORS: [u16; 4] = [0xCBF2, 0xCBF5, 0xCBF8, 0xCBFB];

/// The first address of the system ROM.
pub const SYSTEM_BASE: u16 = 0xE000;

/// The vector addresses of SWI3, SWI2, FIRQ, IRQ, SWI, NMI and RESET.
pub const VECTORS: [u16; 7] = [0xFFF2, 0xFFF4, 0xFFF6, 0xFFF8, 0xFFFA, 0xFFFC, 0xFFFE];

/// The `JMP` extended opcode.
const JMP_EXT: u8 = 0x7E;

/// The lifted instruction at a key, as discovery and the guest share it.
#[derive(Clone, Debug)]
pub struct Found {
    /// The block.
    pub block: Block,
    /// The instruction's length (0 for a block after a decision).
    pub len: u16,
    /// For SWI, SWI2 and SWI3, the address of the vector it jumps through.
    pub vector: Option<u16>,
}

/// Lifts the block at `key` (an address, or an address plus [`HALF`] or
/// [`OTHER`]) from `bytes`. SWI, SWI2, SWI3 and CWAI are calls that return
/// to the instruction after them, which is where the handler's `RTI` goes.
///
/// # Errors
///
/// The bytes end inside an instruction or the key names no block.
pub fn lift_at(bytes: &[u8], key: u64, banked: bool) -> Result<Found, LiftError> {
    let mut l = lift_bytes(bytes, key, &options(banked))?;
    let mut vector = None;
    if key & !0xFFFF == 0 {
        let call = match decode(bytes) {
            Ok((Group::Base, 0x3F, _)) => {
                vector = Some(0xFFFA);
                true
            }
            Ok((Group::Page2, 0x3F, _)) => {
                vector = Some(0xFFF4);
                true
            }
            Ok((Group::Page3, 0x3F, _)) => {
                vector = Some(0xFFF2);
                true
            }
            Ok((Group::Base, 0x3C, _)) => true,
            _ => false,
        };
        if call {
            l.block.exit.flow = Flow::Call {
                ret: (key + u64::from(l.len)) & 0xFFFF,
            };
        }
    }
    Ok(Found {
        block: l.block,
        len: l.len,
        vector,
    })
}

/// The blocks after a decision or a stop that `block` exits to: the keys
/// with [`HALF`] or [`OTHER`] set.
#[must_use]
pub fn continuations(block: &Block) -> Vec<u64> {
    let keys: Vec<u64> = match block.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => Vec::new(),
    };
    keys.into_iter()
        .filter(|k| matches!(k & !0xFFFF, HALF | OTHER))
        .collect()
}

/// Whether `key` names an interrupt entry block.
#[must_use]
pub fn is_entry(key: u64) -> bool {
    key & !0xFFFF == ENTRY
}

/// Discovery limits.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Distinct states kept at one address before they are joined.
    pub states: usize,
    /// Blocks run before discovery gives up.
    pub steps: usize,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            states: 512,
            steps: 1_000_000,
        }
    }
}

/// Why a transfer is in the report.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Miss {
    /// A computed target that is not known.
    Computed,
    /// A target whose bytes are not fixed (open bus, RAM the path did not
    /// fill, the system ROM when none was supplied is not a miss).
    NoCode(u16),
    /// A target in a banked cartridge's window while the bank is not known.
    BankUnknown(u16),
    /// The bytes there do not lift.
    Unlifted,
    /// A write to VIA port B with a value not known: the bank is not.
    BankSwitch,
    /// RAM code reached with bytes other than those found there before.
    RamChanged,
}

/// What discovery found.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// Each instruction found: address and length. Bank 0 holds everything
    /// outside a banked cartridge's window.
    pub instructions: BTreeMap<Loc, u8>,
    /// The bytes of each instruction found in RAM, by address.
    pub ram_code: BTreeMap<u16, Vec<u8>>,
    /// The roots, call targets and installed vectors: the functions' entries.
    pub functions: BTreeSet<Loc>,
    /// Transfers and accesses discovery could not follow, by the location
    /// of the instruction.
    pub unresolved: BTreeMap<Loc, BTreeSet<Miss>>,
    /// The JMP targets the program wrote to each RAM vector slot.
    pub ram_vectors: BTreeMap<u16, BTreeSet<u16>>,
    /// Transfers into `0xE000`-`0xFFFF` with no system ROM, and the vector
    /// addresses SWI instructions jump through, by target: where from.
    pub external: BTreeMap<u16, BTreeSet<Loc>>,
    /// The instructions after a call, where unknown returns go.
    pub returns: BTreeSet<Loc>,
    /// Blocks run.
    pub steps: usize,
    /// Discovery stopped at its step budget.
    pub truncated: bool,
}

impl Report {
    /// Whether discovery found every transfer's targets.
    #[must_use]
    pub fn complete(&self) -> bool {
        self.unresolved.is_empty() && !self.truncated
    }

    /// The banks that hold code.
    #[must_use]
    pub fn banks(&self) -> BTreeSet<u8> {
        self.instructions
            .keys()
            .filter(|l| l.addr < WINDOW)
            .map(|l| l.bank)
            .collect()
    }

    fn miss(&mut self, at: Loc, m: Miss) {
        self.unresolved.entry(at).or_default().insert(m);
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
struct Pos {
    bank: u8,
    key: u64,
}

struct Seen {
    states: Vec<State>,
    joined: Option<State>,
}

struct Walk<'a> {
    img: &'a Image,
    cfg: Config,
    seen: BTreeMap<Pos, Seen>,
    work: VecDeque<(Pos, State)>,
    report: Report,
    returns_pending: Vec<Pos>,
    unknown_return: bool,
    slots_wanted: BTreeSet<u16>,
}

impl Walk<'_> {
    fn pos(&self, addr: u16, st: &State) -> Option<Pos> {
        let bank = if self.img.banked() && addr < WINDOW {
            st.bank?
        } else {
            0
        };
        Some(Pos {
            bank,
            key: u64::from(addr),
        })
    }

    fn push(&mut self, at: Pos, st: State) {
        let limit = self.cfg.states;
        let seen = self.seen.entry(at).or_insert(Seen {
            states: Vec::new(),
            joined: None,
        });
        if let Some(j) = &seen.joined {
            let n = j.join(&st);
            if n == *j {
                return;
            }
            seen.joined = Some(n.clone());
            self.work.push_back((at, n));
            return;
        }
        if seen.states.contains(&st) {
            return;
        }
        if seen.states.len() < limit {
            seen.states.push(st.clone());
            self.work.push_back((at, st));
            return;
        }
        let mut j = st;
        for s in &seen.states {
            j = j.join(s);
        }
        seen.joined = Some(j.clone());
        self.work.push_back((at, j));
    }

    fn resume(&mut self, from: Loc, ret: u64, st: &State) {
        let addr = (ret & 0xFFFF) as u16;
        let Some(p) = self.pos(addr, st) else {
            self.report.miss(from, Miss::BankUnknown(addr));
            return;
        };
        self.push(p, State::unknown(st.bank));
    }

    fn target(&mut self, from: Loc, flow: Flow, t: u64, st: &State) {
        if is_entry(t) {
            return;
        }
        if matches!(t & !0xFFFF, HALF | OTHER) {
            let bank = self.pos(from.addr, st).map_or(from.bank, |p| p.bank);
            self.push(Pos { bank, key: t }, st.clone());
            return;
        }
        let a = (t & 0xFFFF) as u16;
        if a >= SYSTEM_BASE && !self.img.has_system() {
            self.report.external.entry(a).or_default().insert(from);
            if let Flow::Call { ret } = flow {
                self.resume(from, ret, st);
            }
            return;
        }
        if self.img.banked() && a < WINDOW && st.bank.is_none() {
            self.report.miss(from, Miss::BankUnknown(a));
            return;
        }
        let Some(p) = self.pos(a, st) else {
            self.report.miss(from, Miss::BankUnknown(a));
            return;
        };
        let known = if ram_offset(a).is_some() {
            st.ram.contains_key(&ram_offset(a).unwrap_or(0))
        } else {
            self.img
                .fixed(Loc {
                    bank: p.bank,
                    addr: a,
                })
                .is_some()
        };
        if !known {
            if RAM_VECTORS.contains(&a) && ram_offset(a).is_some() {
                self.slots_wanted.insert(a);
            } else {
                self.report.miss(from, Miss::NoCode(a));
            }
            return;
        }
        if matches!(flow, Flow::Call { .. }) {
            self.report.functions.insert(Loc {
                bank: p.bank,
                addr: a,
            });
        }
        self.push(p, st.clone());
    }

    fn bytes(&self, pos: Pos, st: &State) -> Vec<u8> {
        let addr = (pos.key & 0xFFFF) as u16;
        if let Some(o) = ram_offset(addr) {
            return (0..5u16)
                .map_while(|i| {
                    let off = (o + i) % RAM_LEN;
                    (o + i < RAM_LEN)
                        .then_some(off)
                        .and_then(|k| st.ram.get(&k))
                })
                .copied()
                .collect();
        }
        self.img.window(Loc {
            bank: pos.bank,
            addr,
        })
    }

    fn slots(&mut self, st: &State) {
        for slot in RAM_VECTORS {
            let o = slot - RAM_FIRST;
            let b: Vec<Option<u8>> = (0..3).map(|i| st.ram.get(&(o + i)).copied()).collect();
            if let [Some(JMP_EXT), Some(h), Some(l)] = b[..] {
                let to = u16::from_be_bytes([h, l]);
                if self.report.ram_vectors.entry(slot).or_default().insert(to) {
                    self.report.functions.insert(Loc {
                        bank: 0,
                        addr: slot,
                    });
                    self.push(
                        Pos {
                            bank: 0,
                            key: u64::from(slot),
                        },
                        st.clone(),
                    );
                    if let Some(p) = self.pos(to, st) {
                        self.report.functions.insert(Loc {
                            bank: p.bank,
                            addr: to,
                        });
                    }
                }
            }
        }
    }

    fn run(&mut self) {
        while let Some((pos, st)) = self.work.pop_front() {
            if self.report.steps >= self.cfg.steps {
                self.report.truncated = true;
                return;
            }
            self.report.steps += 1;
            let addr = (pos.key & 0xFFFF) as u16;
            let at = Loc {
                bank: pos.bank,
                addr,
            };
            let bytes = self.bytes(pos, &st);
            let found = match lift_at(&bytes, pos.key, self.img.banked()) {
                Ok(f) => f,
                Err(_) => {
                    self.report.miss(at, Miss::Unlifted);
                    continue;
                }
            };
            if pos.key & !0xFFFF == 0 {
                let len = found.len as usize;
                if ram_offset(addr).is_some() {
                    let code = bytes[..len.min(bytes.len())].to_vec();
                    match self.report.ram_code.get(&addr) {
                        Some(old) if *old != code => {
                            self.report.miss(at, Miss::RamChanged);
                            continue;
                        }
                        _ => {
                            self.report.ram_code.insert(addr, code);
                        }
                    }
                }
                self.report.instructions.insert(at, found.len as u8);
            }
            let s = step(&found.block, &st, self.img);
            if s.bank_unknown {
                self.report.miss(at, Miss::BankSwitch);
            }
            self.slots(&s.state);
            let flow = found.block.exit.flow;
            if let Flow::Call { ret } = flow {
                let p = Pos {
                    bank: self.pos(addr, &st).map_or(pos.bank, |p| p.bank),
                    key: ret & 0xFFFF,
                };
                self.returns_pending.push(p);
                self.report.returns.insert(Loc {
                    bank: p.bank,
                    addr: p.key as u16,
                });
            }
            if let Some(v) = found.vector {
                let k = match self.img.vectors {
                    Some(_) => None,
                    None => Some(v),
                };
                if let Some(v) = k {
                    self.report.external.entry(v).or_default().insert(at);
                    if let Flow::Call { ret } = flow {
                        self.resume(at, ret, &s.state);
                    }
                }
            }
            for n in &s.next {
                match n {
                    Some(t) => self.target(at, flow, *t, &s.state),
                    None if matches!(flow, Flow::Return) => self.unknown_return = true,
                    None if found.vector.is_some() => {}
                    None => self.report.miss(at, Miss::Computed),
                }
            }
        }
    }
}

/// Discovers the code of `img` from the cartridge entry of each bank, the
/// vectors of its system ROM (when it has one) and the `extra` roots.
#[must_use]
pub fn analyze(img: &Image, extra: &[Loc], cfg: Config) -> Report {
    let mut w = Walk {
        img,
        cfg,
        seen: BTreeMap::new(),
        work: VecDeque::new(),
        report: Report::default(),
        returns_pending: Vec::new(),
        unknown_return: false,
        slots_wanted: BTreeSet::new(),
    };
    let mut roots: Vec<(Loc, Option<u8>)> = Vec::new();
    for e in &img.entries {
        roots.push((*e, Some(e.bank)));
    }
    if let Some(v) = img.vectors {
        for a in v {
            roots.push((Loc { bank: 0, addr: a }, Some(FIRST_BANK)));
        }
    }
    for e in extra {
        roots.push((*e, Some(e.bank)));
    }
    for (loc, bank) in roots {
        let known = if ram_offset(loc.addr).is_some() {
            false
        } else {
            img.fixed(loc).is_some()
        };
        if !known {
            w.report.miss(loc, Miss::NoCode(loc.addr));
            continue;
        }
        w.report.functions.insert(loc);
        w.push(
            Pos {
                bank: loc.bank,
                key: u64::from(loc.addr),
            },
            State::unknown(bank),
        );
    }
    loop {
        w.run();
        if w.report.truncated {
            break;
        }
        let mut more = false;
        if w.unknown_return {
            for p in std::mem::take(&mut w.returns_pending) {
                if !w.seen.contains_key(&p) {
                    let bank = img.banked().then_some(p.bank);
                    w.push(p, State::unknown(bank));
                    more = true;
                }
            }
        }
        if !more && w.work.is_empty() {
            break;
        }
    }
    for slot in std::mem::take(&mut w.slots_wanted) {
        if !w.report.ram_vectors.contains_key(&slot) {
            w.report.miss(
                Loc {
                    bank: 0,
                    addr: slot,
                },
                Miss::NoCode(slot),
            );
        }
    }
    w.report
}
