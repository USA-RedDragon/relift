use relift_ir::{Block, Builder, Exit, Flow, Next, Reg, RegDecl, RegFile, Width};

mod control;

mod rt {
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

/// Control register slots. The architectural field widths are enforced by the model.
pub fn registers() -> RegFile {
    static DECLS: [RegDecl; 28] = [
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
    ];
    RegFile::new("teak", &DECLS)
}

fn offset(b: &mut Builder, base: relift_ir::Value, imm: u128) -> relift_ir::Value {
    let off = b.konst(Width::W16, imm);
    b.add(base, off)
}

fn paged(b: &mut Builder, base: relift_ir::Value, imm: u128) -> relift_ir::Value {
    let page = b.extract(base, 0, Width::W8);
    let off = b.konst(Width::W8, imm);
    b.concat(page, off)
}

fn data_read(b: &mut Builder, addr: relift_ir::Value) -> relift_ir::Value {
    b.intrinsic("teak_data_read", &[addr], Some(Width::W16))
}

fn data_write(b: &mut Builder, addr: relift_ir::Value, val: relift_ir::Value) {
    b.intrinsic("teak_data_write", &[addr, val], None);
}

fn branch(
    b: &mut Builder,
    next: Next,
    address: u128,
    relative: u128,
    mask: u128,
    clear: bool,
) -> Next {
    let Next::Const(not_taken) = next else {
        unreachable!()
    };
    let taken = (address as u64 + relative as u64 * not_taken) & 0x3ffff;
    if mask == 0 {
        return Next::Const(taken);
    }
    let flags = b.get(FLAGS);
    let test = b.konst(Width::W16, mask);
    let bits = b.and(flags, test);
    let zero = b.konst(Width::W16, 0);
    let op = if clear {
        relift_ir::CmpOp::Eq
    } else {
        relift_ir::CmpOp::Ne
    };
    let cond = b.cmp(op, bits, zero);
    Next::Select {
        cond,
        taken,
        not_taken,
    }
}

fn write(b: &mut Builder, reg: Reg, bits: u128) {
    let value = b.konst(b.regs().width(reg), bits);
    b.set(reg, value);
}

/// Lift a single-word instruction at a program word address; reject unknown forms.
pub fn lift(pc: u32, word: u16) -> Result<Block, u16> {
    lift_words(pc, &[word])
}

/// Lift one instruction, rejecting a missing extension before creating any IR.
pub fn lift_words(pc: u32, words: &[u16]) -> Result<Block, u16> {
    let word = *words.first().ok_or(0u16)?;
    let (id, _, len) = crate::decode(word).ok_or(word)?;
    let raw = match len {
        1 => u32::from(word),
        2 => (u32::from(word) << 16) | u32::from(*words.get(1).ok_or(word)?),
        _ => return Err(word),
    };
    let mut b = Builder::new(registers(), Width::W32, u64::from(pc));
    let mut next = Next::Const(u64::from(pc.wrapping_add(len as u32) & 0x3ffff));
    if !control::control(&mut b, id, raw, &mut next) {
        return Err(word);
    }
    Ok(b.finish(
        len as u32,
        Exit {
            next,
            flow: Flow::Jump,
        },
    ))
}
