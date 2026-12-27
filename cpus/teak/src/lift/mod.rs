use relift_ir::{Block, Builder, Exit, Flow, Next, Reg, RegDecl, RegFile, Width};

mod control;

const PS0: Reg = Reg(0);
const PS1: Reg = Reg(1);
const STEPI: Reg = Reg(2);
const STEPJ: Reg = Reg(3);
const PAGE: Reg = Reg(4);
const MODI: Reg = Reg(5);
const MODJ: Reg = Reg(6);
const PCMHI: Reg = Reg(7);
const IE: Reg = Reg(8);

/// Control register slots. The architectural field widths are enforced by the model.
pub fn registers() -> RegFile {
    static DECLS: [RegDecl; 9] = [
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
    ];
    RegFile::new("teak", &DECLS)
}

fn write(b: &mut Builder, reg: Reg, bits: u128) {
    let value = b.konst(Width::W16, bits);
    b.set(reg, value);
}

/// Lift a single-word instruction at a program word address; reject unknown forms.
pub fn lift(pc: u32, word: u16) -> Result<Block, u16> {
    let (id, _, 1) = crate::decode(word).ok_or(word)? else {
        return Err(word);
    };
    let mut b = Builder::new(registers(), Width::W32, u64::from(pc));
    if !control::control(&mut b, id, word) {
        return Err(word);
    }
    Ok(b.finish(
        1,
        Exit {
            next: Next::Const(u64::from(pc.wrapping_add(1) & 0x3ffff)),
            flow: Flow::Jump,
        },
    ))
}
