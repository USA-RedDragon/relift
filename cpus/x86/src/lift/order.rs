//! x86-TSO on weakly ordered hosts: the lifted block with every guest load
//! an [`Order::AcquirePc`] load and every guest store an [`Order::Release`]
//! store, so that on an arm64 host the guest's threads see memory in an
//! order x86 allows.
//!
//! An access wider than 8 bytes (an SSE or AVX move, which the emitter
//! cannot order) stays [`Order::Plain`] with a fence beside it: an acquire
//! fence after a load, a release fence before a store. A masked access
//! ([`LOAD_IF`], [`STORE_IF`]) is fenced the same way, and a string
//! instruction ([`STR`], [`STRV`]: one block copy, fill or scan in the
//! runtime) has a full fence before and after it. Locked instructions are
//! sequentially consistent compare-and-swaps already and fences keep their
//! order, so both stay as they are.

use relift_ir::{Block, Inst, Next, Op, Order, Value};

use relift_cpu_x86_rt::lift::{LOAD_IF, STORE_IF, STR, STRV};

/// The widest access the emitter lowers to one ordered access, in bits.
const ORDERED_BITS: u32 = 64;

/// `block` with x86-TSO ordering on its guest memory accesses (see the
/// module documentation). Operand values are renumbered for the fences it
/// adds; the block behaves the same single-threaded.
#[must_use]
pub fn tso(block: &Block) -> Block {
    let mut map = vec![0u32; block.insts.len()];
    let mut insts: Vec<Inst> = Vec::with_capacity(block.insts.len());
    let fence = |insts: &mut Vec<Inst>, order: Order| {
        insts.push(Inst {
            op: Op::Fence(order),
            width: None,
        });
    };
    for (i, inst) in block.insts.iter().enumerate() {
        let op = inst.op.map_values(&|v: &Value| Value(map[v.index()]));
        let bits = match &inst.op {
            Op::Store { value, .. } => block.width_of(*value),
            _ => inst.width,
        }
        .map_or(0, |w| w.bits());
        let (before, op, after) = match op {
            Op::Load {
                addr,
                endian,
                order: Order::Plain,
            } if bits <= ORDERED_BITS => (
                None,
                Op::Load {
                    addr,
                    endian,
                    order: Order::AcquirePc,
                },
                None,
            ),
            op @ Op::Load {
                order: Order::Plain,
                ..
            } => (None, op, Some(Order::Acquire)),
            Op::Store {
                addr,
                value,
                endian,
                order: Order::Plain,
            } if bits <= ORDERED_BITS => (
                None,
                Op::Store {
                    addr,
                    value,
                    endian,
                    order: Order::Release,
                },
                None,
            ),
            op @ Op::Store {
                order: Order::Plain,
                ..
            } => (Some(Order::Release), op, None),
            Op::Intrinsic(call) if call.name == LOAD_IF => {
                (None, Op::Intrinsic(call), Some(Order::Acquire))
            }
            Op::Intrinsic(call) if call.name == STORE_IF => {
                (Some(Order::Release), Op::Intrinsic(call), None)
            }
            Op::Intrinsic(call) if call.name == STR || call.name == STRV => (
                Some(Order::SeqCst),
                Op::Intrinsic(call),
                Some(Order::SeqCst),
            ),
            op => (None, op, None),
        };
        if let Some(o) = before {
            fence(&mut insts, o);
        }
        map[i] = insts.len() as u32;
        insts.push(Inst {
            op,
            width: inst.width,
        });
        if let Some(o) = after {
            fence(&mut insts, o);
        }
    }
    let r = |v: Value| Value(map[v.index()]);
    let next = match block.exit.next {
        Next::Const(a) => Next::Const(a),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond: r(cond),
            taken,
            not_taken,
        },
        Next::Dynamic(v) => Next::Dynamic(r(v)),
    };
    let mut out = block.clone();
    out.insts = insts;
    out.exit.next = next;
    out
}
