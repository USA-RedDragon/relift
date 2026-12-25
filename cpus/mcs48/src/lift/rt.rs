//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its bus accesses, its clock and its exit. The
//! hand-written side of the cut line (`cpus/mcs48/gen/src/cut.rs`); it
//! holds no instruction semantics.

use relift_ir::{BinOp, Builder, Endian, Flow, IoKind, Next, Op, Reg, UnOp, Value, Width};

use crate::regs;

/// Why a template did not lift: never, as the model throws no exception.
pub type LiftError = core::convert::Infallible;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u16),
    /// A computed address.
    Dynamic(Value),
}

/// The kind of a branch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A jump.
    Jump,
    /// A call returning to the next instruction.
    Call,
    /// A return.
    Return,
}

enum Active {
    Always,
    Never,
    If(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    bytes: [u8; 2],
    pc: u16,
    ram_mask: u8,
    elapsed: u32,
    guarded: Vec<(u32, Value)>,
    cur: Vec<Option<Value>>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    /// The instruction bytes fetched: offset from PC and machine cycle.
    pub fetches: Vec<(u16, u32)>,
    len: u16,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The instruction length in bytes.
    pub len: u16,
}

/// What `g` is when the block's operations fix it.
fn known(b: &Builder, g: Value) -> Option<bool> {
    match b.op(g)? {
        Op::Const(k) => Some(k.get() & 1 != 0),
        Op::Un(UnOp::Not, x) => known(b, *x).map(|v| !v),
        Op::Bin(BinOp::And, x, y) => match (known(b, *x), known(b, *y)) {
            (Some(false), _) | (_, Some(false)) => Some(false),
            (Some(true), Some(true)) => Some(true),
            _ => None,
        },
        Op::Bin(BinOp::Or, x, y) => match (known(b, *x), known(b, *y)) {
            (Some(true), _) | (_, Some(true)) => Some(true),
            (Some(false), Some(false)) => Some(false),
            _ => None,
        },
        _ => None,
    }
}

/// The address `n` bytes after `pc` in its 2 KiB bank.
pub fn advance(pc: u16, n: u16) -> u16 {
    (pc & 0x800) | (pc.wrapping_add(n) & 0x7FF)
}

impl St {
    /// The state for the instruction `bytes` at `pc` on a CPU whose
    /// internal RAM is `ram_mask` plus one bytes.
    pub fn new(bytes: [u8; 2], pc: u16, ram_mask: u8) -> St {
        St {
            bytes,
            pc,
            ram_mask,
            elapsed: 0,
            guarded: Vec::new(),
            cur: Vec::new(),
            exit: None,
            bad: None,
            fetches: Vec::new(),
            len: 1,
        }
    }

    /// The address an interrupt entry returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::PC)
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The internal RAM size less one.
    pub fn ram_mask(&self) -> u128 {
        u128::from(self.ram_mask)
    }

    fn off(&self, addr: u128) -> u16 {
        (addr as u16).wrapping_sub(self.pc) & 0x7FF
    }

    /// The instruction byte at `addr`.
    pub fn fetch(&self, addr: u128) -> u128 {
        let off = self.off(addr);
        u128::from(self.bytes.get(usize::from(off)).copied().unwrap_or(0))
    }

    /// Records the fetch of the instruction byte at `addr` in cycle `k`.
    pub fn fetched(&mut self, addr: u128, k: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an instruction fetch under a run-time condition");
        }
        let off = self.off(addr);
        self.len = self.len.max(off + 1);
        self.fetches.push((off, k));
    }

    fn active(&mut self, b: &Builder, g: Option<Value>) -> Active {
        let Some(g) = g else {
            return Active::Always;
        };
        match known(b, g) {
            Some(true) => Active::Always,
            Some(false) => Active::Never,
            None => Active::If(g),
        }
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, under the condition `g` when given.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match self.active(b, g) {
            Active::Always => v,
            Active::Never => return,
            Active::If(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        b.set(r, v);
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    fn charge_to(&mut self, b: &mut Builder, k: u32) {
        if k > self.elapsed {
            b.tick(k - self.elapsed);
            self.elapsed = k;
        }
    }

    fn bus(&mut self, b: &mut Builder, k: u32, g: Option<Value>) -> bool {
        match self.active(b, g) {
            Active::Always => {
                self.charge_to(b, k);
                true
            }
            Active::Never => false,
            Active::If(_) => {
                self.bad = Some("a bus access under a run-time condition");
                false
            }
        }
    }

    /// Reads the byte at `addr` in machine cycle `k`.
    pub fn read(&mut self, b: &mut Builder, addr: Value, k: u32, g: Option<Value>) -> Value {
        if !self.bus(b, k, g) {
            return b.konst(Width::W8, 0);
        }
        b.io_load(addr, Width::W8, Endian::Little, IoKind::Any)
    }

    /// Writes the byte `v` to `addr` in machine cycle `k`.
    pub fn write(&mut self, b: &mut Builder, addr: Value, v: Value, k: u32, g: Option<Value>) {
        if self.bus(b, k, g) {
            b.io_store(addr, v, Endian::Little, IoKind::Any);
        }
    }

    /// The instruction takes `n` machine cycles in all.
    pub fn cycles(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.charge_to(b, n),
            Active::If(g) => self.guarded.push((n, g)),
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        match self.active(b, g) {
            Active::Never => {}
            Active::Always => self.exit = Some((t, None, k)),
            Active::If(g) => self.exit = Some((t, Some(g), k)),
        }
    }

    /// Charges the run-time part of the clock and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(mut self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let at = self.elapsed;
        for (n, g) in std::mem::take(&mut self.guarded) {
            if n > at {
                b.tick_if(g, n - at);
            }
        }
        let after = u64::from(advance(self.pc, self.len));
        let exit = self.exit.map(|(t, g, k)| match t {
            Target::Dynamic(v) if b.width(v) != Width::W16 => {
                (Target::Dynamic(b.zext(v, Width::W16)), g, k)
            }
            t => (t, g, k),
        });
        let (next, kind) = match exit {
            None => (Next::Const(after), Kind::Jump),
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c & 0xFFF)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(v), k),
            Some((Target::Const(c), Some(g), k)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c & 0xFFF),
                    not_taken: after,
                },
                k,
            ),
            Some((Target::Dynamic(v), Some(g), Kind::Jump)) => {
                let n = b.konst(Width::W16, u128::from(after));
                (Next::Dynamic(b.select(g, v, n)), Kind::Jump)
            }
            Some((Target::Dynamic(_), Some(_), _)) => {
                return Err("a computed call or return under a run-time condition");
            }
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(Finished {
            next,
            flow,
            len: self.len,
        })
    }
}
