//! The block shape every MIPS profile shares: one instruction, or a branch
//! or jump with its delay slot, each instruction followed by its tick, and
//! the exit its branch state gives.

use relift_ir::{Block, Builder, Exit, Flow, Inst, Next, Op, Value};

use super::rt::{Core, Target};

/// A profile's generated template.
pub(crate) type Template<S, E> = fn(u32, &mut Builder, &mut S) -> Result<(), E>;

/// A profile's lift-time state, as the block driver sees it.
pub(crate) trait Profile: Sized {
    const TIMED: bool = true;

    /// The profile's encoding.
    type Enc: Copy;
    /// Why an instruction did not lift.
    type Err;

    /// The shared state.
    fn core(&mut self) -> &mut Core;

    /// The encoding of `word`.
    fn decode(word: u32) -> Result<Self::Enc, Self::Err>;

    /// The template of `enc`.
    fn template(enc: Self::Enc) -> Result<Template<Self, Self::Err>, Self::Err>;

    /// Runs a decoded instruction's template with any profile-specific effects.
    fn lift_instruction(
        &mut self,
        _enc: Self::Enc,
        word: u32,
        b: &mut Builder,
        template: Template<Self, Self::Err>,
    ) -> Result<(), Self::Err> {
        template(word, b, self)
    }

    /// Lifts a word no encoding matches as the CPU executes it (a reserved
    /// instruction exception, or a coprocessor no-op) and returns the
    /// encoding to record for it; `None` leaves the word a failure.
    fn reserved(_st: &mut Self, _b: &mut Builder, _word: u32) -> Option<Self::Enc> {
        None
    }

    /// Emits a profile's instruction-cache fetch and returns its IR indices.
    /// The block driver places these after the guards, before execution.
    fn fetch(&mut self, _b: &mut Builder, _pc: u64) -> Option<[usize; 2]> {
        None
    }

    /// Refuses an encoding that may not be in a delay slot.
    fn slot_ok(enc: Self::Enc) -> Result<(), Self::Err>;

    /// Runs after the block's first instruction and before its delay slot:
    /// the R3000A applies a load in flight here.
    fn after_first(&mut self, _b: &mut Builder) {}

    /// Runs when the block's last instruction is lifted, before the pending
    /// registers are written: the R3000A leaves a load in flight here.
    fn before_finish(&mut self, _b: &mut Builder) {}
}

/// A lifted block before [`finish`]: its encodings (the branch's first),
/// its length in bytes, its exit and the branch's tick when the block also
/// holds the delay slot.
pub(crate) struct Body<E> {
    pub(crate) encs: Vec<E>,
    pub(crate) len: u32,
    pub(crate) exit: Exit,
    timing: [Option<usize>; 5],
}

// coverage: ps1/modes cpu.delay.branch
/// Lifts `word` at `pc` into `b` with `st`; when it has a delay slot,
/// `slot` (the word at `pc + 4`) is lifted into the same block unless the
/// branch always annuls it. Each instruction ticks its issue cycle plus the
/// cycles its template adds, and a slot a likely branch annuls takes none.
/// A branch's tick goes after its slot here; [`finish`] moves it in front
/// of the slot's first effect.
pub(crate) fn body<S: Profile>(
    b: &mut Builder,
    st: &mut S,
    pc: u64,
    word: u32,
    slot: u32,
) -> Result<Body<S::Enc>, S::Err> {
    let enc = match S::decode(word) {
        Ok(enc) => {
            st.lift_instruction(enc, word, b, S::template(enc)?)?;
            enc
        }
        Err(e) => S::reserved(st, b, word).ok_or(e)?,
    };
    st.after_first(b);
    let mut encs = vec![enc];
    let mut len = 4;
    let mut branch_tick = None;
    let c = st.core();
    if c.has_delay_slot() && c.exception_static().is_none() {
        len = 8;
        if !c.annuls_always() {
            let n = 1 + c.take_cycles();
            match S::decode(slot) {
                Ok(senc) => {
                    let sf = S::template(senc)?;
                    S::slot_ok(senc)?;
                    encs.push(senc);
                    st.core().enter_delay_slot(b);
                    st.lift_instruction(senc, slot, b, sf)?;
                }
                Err(e) => {
                    st.core().enter_delay_slot(b);
                    let senc = S::reserved(st, b, slot).ok_or(e)?;
                    encs.push(senc);
                }
            }
            if S::TIMED {
                branch_tick = Some(b.push(Op::Tick(n), None).index());
            }
        }
    }
    let [fetch_addr, fetch] = st.fetch(b, pc).map_or([None; 2], |ops| ops.map(Some));
    let [slot_addr, slot_fetch] = branch_tick
        .and_then(|_| st.fetch(b, pc.wrapping_add(4)))
        .map_or([None; 2], |ops| ops.map(Some));
    let timing = [fetch_addr, fetch, branch_tick, slot_addr, slot_fetch];
    if S::TIMED {
        st.core().tick(b);
    }
    st.before_finish(b);
    let c = st.core();
    c.finish(b);
    let after = match b.addr_width().bits() {
        64 => pc.wrapping_add(u64::from(len)),
        n => pc.wrapping_add(u64::from(len)) & ((1 << n) - 1),
    };
    let next = match c.branch_target() {
        Some((Target::Const(t), None)) => Next::Const(t),
        Some((Target::Const(t), Some(cond))) => Next::Select {
            cond,
            taken: t,
            not_taken: after,
        },
        Some((Target::Dynamic(v), None)) => Next::Dynamic(v),
        Some((Target::Dynamic(v), Some(cond))) => {
            let k = b.konst(b.addr_width(), u128::from(after));
            Next::Dynamic(b.select(cond, v, k))
        }
        None => match c.jump() {
            Some(j) => Next::Dynamic(j),
            None => Next::Const(after),
        },
    };
    Ok(Body {
        encs,
        len,
        exit: Exit {
            next,
            flow: Flow::Jump,
        },
        timing,
    })
}

/// Ends the block of `body`: fetch, branch tick and slot fetch (if present)
/// move just after the last guard. A delay-slot effect thus sees both the
/// branch's cycle and its own fetch cost.
pub(crate) fn finish<E>(b: Builder, body: &Body<E>) -> Block {
    let mut block = b.finish(body.len, body.exit);
    if body.timing.iter().all(Option::is_none) {
        return block;
    }
    let to = block
        .insts
        .iter()
        .rposition(|i| matches!(i.op, Op::Guard(..)))
        .map_or(0, |g| g + 1);
    move_before(&mut block, body.timing, to);
    block
}

/// Moves the fetches and branch tick to their execution order and remaps
/// value references, including the fetch's constant address argument.
fn move_before(block: &mut Block, timing: [Option<usize>; 5], to: usize) {
    let old = std::mem::take(&mut block.insts);
    let order = (0..to)
        .chain(timing.into_iter().flatten())
        .chain((to..old.len()).filter(|i| !timing.contains(&Some(*i))))
        .collect::<Vec<_>>();
    let mut index = vec![0; old.len()];
    for (new, &old) in order.iter().enumerate() {
        index[old] = new as u32;
    }
    let renum = |v: &Value| Value(index[v.index()]);
    block.insts = order
        .into_iter()
        .map(|old_index| {
            let inst: &Inst = &old[old_index];
            Inst {
                op: inst.op.map_values(&renum),
                width: inst.width,
            }
        })
        .collect();
    block.exit.next = match block.exit.next {
        Next::Dynamic(v) => Next::Dynamic(renum(&v)),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond: renum(&cond),
            taken,
            not_taken,
        },
        next => next,
    };
}
