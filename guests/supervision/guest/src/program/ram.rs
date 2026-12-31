//! Independent, opcode-checked JMPs in work RAM. An installation of one
//! trampoline does not imply that its neighbor has been installed.

use relift_guest::{Frontend, LiftFailure};
use relift_ir::{Block, Endian, Inst, Next, Op, Order, Value, Width};
use relift_ramcode::{AllBytes, RamImage, Run, Versions};

/// Keep the frontend's timing and interrupt poll. Both operand bytes are
/// ordinary work RAM, so one little-endian load before the poll observes
/// exactly the pair present at entry, including a partly rewritten word.
pub(super) fn lift(
    fe: &dyn Frontend,
    addr: u16,
    bytes: &[u8],
    versions: &mut Versions,
) -> Result<Block, LiftFailure> {
    if addr > 0x1FFD || !matches!(bytes, [0x4C, _, _]) {
        return Err(LiftFailure {
            insn: super::raw(bytes),
            message: "expected an absolute jump wholly in work RAM".into(),
        });
    }
    let pc = u64::from(addr);
    let mut block = fe.lift(&super::padded(bytes), pc)?;
    let poll = block.insts.pop().expect("JMP ends in a sync point");
    assert_eq!(poll.op, Op::Sync);
    let slot = Value(block.insts.len() as u32);
    block.insts.push(Inst {
        op: Op::konst(u128::from(addr + 1)),
        width: Some(block.addr_width),
    });
    let target = Value(block.insts.len() as u32);
    block.insts.push(Inst {
        op: Op::Load {
            addr: slot,
            endian: Endian::Little,
            order: Order::Plain,
        },
        width: Some(Width::W16),
    });
    block.insts.push(poll);
    block.exit.next = Next::Dynamic(target);
    versions.add_image(
        &RamImage {
            src: 0,
            off: pc,
            bytes: bytes.to_vec(),
            label: "work RAM".into(),
        },
        &[Run {
            ctx: 0,
            addr: pc,
            off: 0,
            len: 3,
            skips: vec![(1, 2)],
        }],
        &AllBytes,
    );
    Ok(block)
}
