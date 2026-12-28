use relift_ir::{Block, Exit, Flow, Next, Reg, RegDecl, RegFile, Width};

struct Builder {
    ir: relift_ir::Builder,
    writes: Vec<(Reg, relift_ir::Value)>,
}

impl std::ops::Deref for Builder {
    type Target = relift_ir::Builder;
    fn deref(&self) -> &Self::Target {
        &self.ir
    }
}

impl std::ops::DerefMut for Builder {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.ir
    }
}

impl Builder {
    fn get(&mut self, reg: Reg) -> relift_ir::Value {
        self.writes
            .iter()
            .find(|(r, _)| *r == reg)
            .map_or_else(|| self.ir.get(reg), |x| x.1)
    }
    fn set(&mut self, reg: Reg, v: relift_ir::Value) {
        if let Some(entry) = self.writes.iter_mut().find(|(r, _)| *r == reg) {
            entry.1 = v;
        } else {
            self.writes.push((reg, v));
        }
    }
    fn merge(&mut self, (condition, before): (relift_ir::Value, Vec<(Reg, relift_ir::Value)>)) {
        let updates = std::mem::replace(&mut self.writes, before);
        for (r, v) in updates {
            let old = self.get(r);
            if old != v {
                let merged = self.select(condition, v, old);
                self.set(r, merged);
            }
        }
    }
    fn next_word(&mut self, next: Next) -> relift_ir::Value {
        match next {
            Next::Const(x) => self.konst(Width::W32, x.into()),
            Next::Dynamic(pc) => pc,
            _ => unreachable!(),
        }
    }
}

mod alu;
mod control;

mod rt {
    pub(super) fn lshr(value: u128, amount: i128) -> u128 {
        let shift = u32::try_from(amount).unwrap_or(u32::MAX);
        value.checked_shr(shift).unwrap_or(0)
    }

    pub(super) fn shl(value: u128, amount: i128, width: u32) -> u128 {
        let shift = u32::try_from(amount).unwrap_or(u32::MAX);
        value.checked_shl(shift).unwrap_or(0) & (u128::MAX >> (128 - width))
    }

    pub(super) fn sext(value: u128, from: u32, to: u32) -> u128 {
        let shift = 128 - from;
        let signed = ((value << shift) as i128) >> shift;
        (signed as u128) & (u128::MAX >> (128 - to))
    }
}

const PS0: Reg = Reg(0);
const PS1: Reg = Reg(1);
const STEPI: Reg = Reg(2);
const STEPJ: Reg = Reg(3);
const PAGE: Reg = Reg(4);
const MODI: Reg = Reg(5);
const MODJ: Reg = Reg(6);
const PCMHI: Reg = Reg(7);
const IE: Reg = Reg(8);
const EXT0: Reg = Reg(9);
const EXT1: Reg = Reg(10);
const EXT2: Reg = Reg(11);
const EXT3: Reg = Reg(12);
const SV: Reg = Reg(13);
const PRPAGE: Reg = Reg(14);
const VTR0: Reg = Reg(15);
const VTR1: Reg = Reg(16);
const P0: Reg = Reg(17);
const P1: Reg = Reg(18);
const PE0: Reg = Reg(19);
const PE1: Reg = Reg(20);
const R6: Reg = Reg(21);
const REPC: Reg = Reg(22);
const STEPI0: Reg = Reg(23);
const STEPJ0: Reg = Reg(24);
const FLAGS: Reg = Reg(25);
const R7: Reg = Reg(26);
const SP: Reg = Reg(27);
const A0: Reg = Reg(28);
const A1: Reg = Reg(29);
const B0: Reg = Reg(30);
const B1: Reg = Reg(31);
const R0: Reg = Reg(32);
const R1: Reg = Reg(33);
const R2: Reg = Reg(34);
const R3: Reg = Reg(35);
const R4: Reg = Reg(36);
const R5: Reg = Reg(37);
const Y0: Reg = Reg(38);
const X0: Reg = Reg(39);
const LC: Reg = Reg(40);
const M0: Reg = Reg(41);
const M1: Reg = Reg(42);
const M2: Reg = Reg(43);
const M3: Reg = Reg(44);
const STT2: Reg = Reg(45);
const FC1: Reg = Reg(46);
const X1: Reg = Reg(47);
const Y1: Reg = Reg(48);
const AR0: Reg = Reg(49);
const AR1: Reg = Reg(50);
const ARP0: Reg = Reg(51);
const ARP1: Reg = Reg(52);
const ARP2: Reg = Reg(53);
const ARP3: Reg = Reg(54);
const MIXP: Reg = Reg(55);
const CBS: Reg = Reg(56);

const R0B: Reg = Reg(57);
const R1B: Reg = Reg(58);
const R4B: Reg = Reg(59);
const R7B: Reg = Reg(60);
const STEPIB: Reg = Reg(61);
const STEPJB: Reg = Reg(62);
const MODIB: Reg = Reg(63);
const MODJB: Reg = Reg(64);
const STEPI0B: Reg = Reg(65);
const STEPJ0B: Reg = Reg(66);
const REPCS: Reg = Reg(67);
const A1S: Reg = Reg(68);
const B1S: Reg = Reg(69);
const SFLAGS: Reg = Reg(70);
const SFC1: Reg = Reg(71);
const SPCMHI: Reg = Reg(72);
const SPS0: Reg = Reg(73);
const SPS1: Reg = Reg(74);
const SPAGE: Reg = Reg(75);
const SM0: Reg = Reg(76);
const SM1: Reg = Reg(77);
const SM2: Reg = Reg(78);
const SM3: Reg = Reg(79);
const SAR0: Reg = Reg(80);
const SAR1: Reg = Reg(81);
const SARP0: Reg = Reg(82);
const SARP1: Reg = Reg(83);
const SARP2: Reg = Reg(84);
const SARP3: Reg = Reg(85);

const REP: Reg = Reg(86);
const LOOP0START: Reg = Reg(87);
const LOOP0END: Reg = Reg(88);
const LOOP0HIGH: Reg = Reg(89);
const LOOP1START: Reg = Reg(90);
const LOOP1END: Reg = Reg(91);
const LOOP1HIGH: Reg = Reg(92);
const LOOP1COUNT: Reg = Reg(93);
const LOOP2START: Reg = Reg(94);
const LOOP2END: Reg = Reg(95);
const LOOP2HIGH: Reg = Reg(96);
const LOOP2COUNT: Reg = Reg(97);
const LOOP3START: Reg = Reg(98);
const LOOP3END: Reg = Reg(99);
const LOOP3HIGH: Reg = Reg(100);
const LOOP3COUNT: Reg = Reg(101);

/// Control register slots. The architectural field widths are enforced by the model.
pub fn registers() -> RegFile {
    static DECLS: [RegDecl; 102] = [
        RegDecl {
            name: "ps0",
            width: Width::W16,
        },
        RegDecl {
            name: "ps1",
            width: Width::W16,
        },
        RegDecl {
            name: "stepi",
            width: Width::W16,
        },
        RegDecl {
            name: "stepj",
            width: Width::W16,
        },
        RegDecl {
            name: "page",
            width: Width::W16,
        },
        RegDecl {
            name: "modi",
            width: Width::W16,
        },
        RegDecl {
            name: "modj",
            width: Width::W16,
        },
        RegDecl {
            name: "pcmhi",
            width: Width::W16,
        },
        RegDecl {
            name: "ie",
            width: Width::W16,
        },
        RegDecl {
            name: "ext0",
            width: Width::W16,
        },
        RegDecl {
            name: "ext1",
            width: Width::W16,
        },
        RegDecl {
            name: "ext2",
            width: Width::W16,
        },
        RegDecl {
            name: "ext3",
            width: Width::W16,
        },
        RegDecl {
            name: "sv",
            width: Width::W16,
        },
        RegDecl {
            name: "prpage",
            width: Width::W16,
        },
        RegDecl {
            name: "vtr0",
            width: Width::W16,
        },
        RegDecl {
            name: "vtr1",
            width: Width::W16,
        },
        RegDecl {
            name: "p0",
            width: Width::W32,
        },
        RegDecl {
            name: "p1",
            width: Width::W32,
        },
        RegDecl {
            name: "pe0",
            width: Width::W16,
        },
        RegDecl {
            name: "pe1",
            width: Width::W16,
        },
        RegDecl {
            name: "r6",
            width: Width::W16,
        },
        RegDecl {
            name: "repc",
            width: Width::W16,
        },
        RegDecl {
            name: "stepi0",
            width: Width::W16,
        },
        RegDecl {
            name: "stepj0",
            width: Width::W16,
        },
        RegDecl {
            name: "flags",
            width: Width::W16,
        },
        RegDecl {
            name: "r7",
            width: Width::W16,
        },
        RegDecl {
            name: "sp",
            width: Width::W16,
        },
        RegDecl {
            name: "a0",
            width: Width::W64,
        },
        RegDecl {
            name: "a1",
            width: Width::W64,
        },
        RegDecl {
            name: "b0",
            width: Width::W64,
        },
        RegDecl {
            name: "b1",
            width: Width::W64,
        },
        RegDecl {
            name: "r0",
            width: Width::W16,
        },
        RegDecl {
            name: "r1",
            width: Width::W16,
        },
        RegDecl {
            name: "r2",
            width: Width::W16,
        },
        RegDecl {
            name: "r3",
            width: Width::W16,
        },
        RegDecl {
            name: "r4",
            width: Width::W16,
        },
        RegDecl {
            name: "r5",
            width: Width::W16,
        },
        RegDecl {
            name: "y0",
            width: Width::W16,
        },
        RegDecl {
            name: "x0",
            width: Width::W16,
        },
        RegDecl {
            name: "lc",
            width: Width::W16,
        },
        RegDecl {
            name: "m0",
            width: Width::W16,
        },
        RegDecl {
            name: "m1",
            width: Width::W16,
        },
        RegDecl {
            name: "m2",
            width: Width::W16,
        },
        RegDecl {
            name: "m3",
            width: Width::W16,
        },
        RegDecl {
            name: "stt2",
            width: Width::W16,
        },
        RegDecl {
            name: "fc1",
            width: Width::W16,
        },
        RegDecl {
            name: "x1",
            width: Width::W16,
        },
        RegDecl {
            name: "y1",
            width: Width::W16,
        },
        RegDecl {
            name: "ar0",
            width: Width::W16,
        },
        RegDecl {
            name: "ar1",
            width: Width::W16,
        },
        RegDecl {
            name: "arp0",
            width: Width::W16,
        },
        RegDecl {
            name: "arp1",
            width: Width::W16,
        },
        RegDecl {
            name: "arp2",
            width: Width::W16,
        },
        RegDecl {
            name: "arp3",
            width: Width::W16,
        },
        RegDecl {
            name: "mixp",
            width: Width::W16,
        },
        RegDecl {
            name: "p0h_cbs",
            width: Width::W16,
        },
        RegDecl {
            name: "r0b",
            width: Width::W16,
        },
        RegDecl {
            name: "r1b",
            width: Width::W16,
        },
        RegDecl {
            name: "r4b",
            width: Width::W16,
        },
        RegDecl {
            name: "r7b",
            width: Width::W16,
        },
        RegDecl {
            name: "stepib",
            width: Width::W16,
        },
        RegDecl {
            name: "stepjb",
            width: Width::W16,
        },
        RegDecl {
            name: "modib",
            width: Width::W16,
        },
        RegDecl {
            name: "modjb",
            width: Width::W16,
        },
        RegDecl {
            name: "stepi0b",
            width: Width::W16,
        },
        RegDecl {
            name: "stepj0b",
            width: Width::W16,
        },
        RegDecl {
            name: "repcs",
            width: Width::W16,
        },
        RegDecl {
            name: "a1s",
            width: Width::W64,
        },
        RegDecl {
            name: "b1s",
            width: Width::W64,
        },
        RegDecl {
            name: "sflags",
            width: Width::W16,
        },
        RegDecl {
            name: "sfc1",
            width: Width::W16,
        },
        RegDecl {
            name: "spcmhi",
            width: Width::W16,
        },
        RegDecl {
            name: "sps0",
            width: Width::W16,
        },
        RegDecl {
            name: "sps1",
            width: Width::W16,
        },
        RegDecl {
            name: "spage",
            width: Width::W16,
        },
        RegDecl {
            name: "sm0",
            width: Width::W16,
        },
        RegDecl {
            name: "sm1",
            width: Width::W16,
        },
        RegDecl {
            name: "sm2",
            width: Width::W16,
        },
        RegDecl {
            name: "sm3",
            width: Width::W16,
        },
        RegDecl {
            name: "sar0",
            width: Width::W16,
        },
        RegDecl {
            name: "sar1",
            width: Width::W16,
        },
        RegDecl {
            name: "sarp0",
            width: Width::W16,
        },
        RegDecl {
            name: "sarp1",
            width: Width::W16,
        },
        RegDecl {
            name: "sarp2",
            width: Width::W16,
        },
        RegDecl {
            name: "sarp3",
            width: Width::W16,
        },
        RegDecl {
            name: "rep",
            width: Width::W16,
        },
        RegDecl {
            name: "loop0start",
            width: Width::W16,
        },
        RegDecl {
            name: "loop0end",
            width: Width::W16,
        },
        RegDecl {
            name: "loop0high",
            width: Width::W16,
        },
        RegDecl {
            name: "loop1start",
            width: Width::W16,
        },
        RegDecl {
            name: "loop1end",
            width: Width::W16,
        },
        RegDecl {
            name: "loop1high",
            width: Width::W16,
        },
        RegDecl {
            name: "loop1count",
            width: Width::W16,
        },
        RegDecl {
            name: "loop2start",
            width: Width::W16,
        },
        RegDecl {
            name: "loop2end",
            width: Width::W16,
        },
        RegDecl {
            name: "loop2high",
            width: Width::W16,
        },
        RegDecl {
            name: "loop2count",
            width: Width::W16,
        },
        RegDecl {
            name: "loop3start",
            width: Width::W16,
        },
        RegDecl {
            name: "loop3end",
            width: Width::W16,
        },
        RegDecl {
            name: "loop3high",
            width: Width::W16,
        },
        RegDecl {
            name: "loop3count",
            width: Width::W16,
        },
    ];
    RegFile::new("teak", &DECLS)
}

fn data_read(b: &mut Builder, addr: relift_ir::Value) -> relift_ir::Value {
    b.intrinsic("teak_data_read", &[addr], Some(Width::W16))
}

fn data_write(b: &mut Builder, addr: relift_ir::Value, val: relift_ir::Value) {
    b.intrinsic("teak_data_write", &[addr, val], None);
}

fn static_next(next: Next) -> u128 {
    if let Next::Const(pc) = next {
        u128::from(pc)
    } else {
        0
    }
}

fn transfer(
    b: &mut Builder,
    next: Next,
    address: u128,
    target: relift_ir::Value,
    cond: relift_ir::Value,
    always: bool,
) -> Next {
    match next {
        Next::Const(not_taken) => {
            let taken = address as u64;
            if always {
                Next::Const(taken)
            } else {
                Next::Select {
                    cond,
                    taken,
                    not_taken,
                }
            }
        }
        Next::Dynamic(pc) => Next::Dynamic(if always {
            target
        } else {
            b.select(cond, target, pc)
        }),
        _ => unreachable!(),
    }
}

fn write(b: &mut Builder, reg: Reg, bits: u128) {
    let width = b.regs().width(reg);
    let value = b.konst(width, bits);
    b.set(reg, value);
}

/// Lift a single-word instruction at a program word address; reject unknown forms.
pub fn lift(pc: u32, word: u16) -> Result<Block, u16> {
    lift_words(pc, &[word])
}

/// Lift one instruction, rejecting a missing extension before creating any IR.
pub fn lift_words(pc: u32, words: &[u16]) -> Result<Block, u16> {
    build(pc, words, false)
}

/// Lift a full step including repeat sequencing. The result is an unpaged PC;
/// bind it with the updated PRPAGE through rl_teak_fetch before dispatch.
pub fn lift_sequenced(pc: u32, words: &[u16]) -> Result<Block, u16> {
    build(pc, words, true)
}

/// Emit one shared post-instruction interrupt block at a reserved host dispatch key.
/// The unpaged return PC and latched vector are supplied by the runtime.
#[must_use]
pub fn lift_interrupt(entry: u64) -> Block {
    let mut b = Builder {
        ir: relift_ir::Builder::new(registers(), Width::W32, entry),
        writes: Vec::new(),
    };
    let mut next = Next::Dynamic(b.intrinsic("teak_irq_return", &[], Some(Width::W32)));
    control::interrupt(&mut b, &mut next);
    for (reg, v) in b.writes {
        b.ir.set(reg, v);
    }
    b.ir.finish(
        1,
        Exit {
            next,
            flow: Flow::Jump,
        },
    )
}

fn build(pc: u32, words: &[u16], sequenced: bool) -> Result<Block, u16> {
    let word = *words.first().ok_or(0u16)?;
    let (id, _, len) = crate::decode(word).ok_or(word)?;
    let raw = match len {
        1 => u32::from(word),
        2 => (u32::from(word) << 16) | u32::from(*words.get(1).ok_or(word)?),
        _ => return Err(word),
    };
    let mut b = Builder {
        ir: relift_ir::Builder::new(registers(), Width::W32, u64::from(pc)),
        writes: Vec::new(),
    };
    let mut next = Next::Const(u64::from(pc.wrapping_add(len as u32)));
    if sequenced {
        control::sequence(&mut b, &mut next);
    }
    if crate::named_stop_words(words).is_some() {
        return Err(word);
    }
    if !control::control(&mut b, id, raw, &mut next) {
        return Err(word);
    }
    for (reg, v) in b.writes {
        b.ir.set(reg, v);
    }
    Ok(b.ir.finish(
        len as u32,
        Exit {
            next,
            flow: Flow::Jump,
        },
    ))
}
#[test]
fn reads_forward_pending_fields_without_changing_prior_reads() {
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};
    let mut b = Builder {
        ir: relift_ir::Builder::new(registers(), Width::W32, 0),
        writes: Vec::new(),
    };
    for (reg, start, before, after, value) in [
        (FLAGS, 3, EXT0, EXT1, 8),
        (R0, 0, EXT2, EXT3, 0xfffe),
        (A0, 16, X0, X1, 0xbeef1234),
    ] {
        let old = b.get(reg);
        let width = b.regs().width(reg);
        let update = b.konst(width, value);
        b.set(reg, update);
        let new = b.get(reg);
        for (v, out) in [(old, before), (new, after)] {
            let n = if reg == FLAGS { 1 } else { 16 };
            let field = b.extract(v, start, Width::new(n));
            let field = if n == 1 {
                b.zext(field, Width::W16)
            } else {
                field
            };
            b.set(out, field);
        }
    }
    for (reg, v) in b.writes {
        b.ir.set(reg, v);
    }
    let block = b.ir.finish(
        1,
        Exit {
            next: Next::Const(1),
            flow: Flow::Jump,
        },
    );
    let mut state = State::new(102);
    state.regs[R0.0 as usize] = 17;
    state.regs[A0.0 as usize] = 0xcafe4567;
    run(
        &block,
        &mut state,
        &mut FlatMemory {
            base: 0,
            bytes: vec![],
        },
        &mut NoIntrinsics,
    )
    .unwrap();
    assert_eq!(
        [EXT0, EXT1, EXT2, EXT3, X0, X1].map(|r| state.regs[r.0 as usize]),
        [0, 1, 17, 0xfffe, 0xcafe, 0xbeef]
    );
}
