//! IR to C11: shards, `#line` mapping and listings, the memory strategy per host target.
//!
//! [`emit`] turns the functions of one module into C source following
//! `docs/abi.md`: one `RL_TEXT RL_LIFTED` function per guest function, named
//! by the caller (section 11), guest
//! registers as locals loaded at entry, every register the function writes
//! (flags included, so the output is the flags-stored build) stored at each
//! call, trap and exit and the used ones reloaded after a call, one label per
//! instruction, direct calls by name followed by the pending check, indirect
//! calls through `rl_indirect`, computed jumps and tail calls through
//! dispatch with `RL_JUMP` (target and site), direct tail calls with
//! `RL_MUSTTAIL`, host overrides called by name and registered over the
//! guest code ([`Override`]), resume points after calls to overrides that
//! may come back through the landing-pad dispatch (section 7.1), one
//! function map per shard (`rl_fn_map`), and the module's unit table
//! (`rl_unit`) for registration. Instructions
//! that did not lift, or use an operation this emitter cannot express,
//! report themselves through the frontend's undefined-instruction entry.

mod callee;
mod func;
mod ranges;
mod region;
mod reuse;
mod runs;
mod state;
mod time;
mod value;
pub use value::STACK_REACH;

use reuse::Targets;
pub use reuse::{Key, Store};

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_guest::{Frontend, LiftFailure};
use relift_ir::Block;

/// The C helpers every shard includes after the frontend's ABI header.
pub const PRELUDE: &str = include_str!("prelude.h");

/// The name of the prelude header in the output.
pub const PRELUDE_NAME: &str = "relift_prelude.h";

/// One instruction as the emitter takes it.
#[derive(Clone, Copy, Debug)]
pub enum Insn<'a> {
    /// A lifted block and the raw instruction it came from.
    Lifted {
        /// The block.
        block: &'a Block,
        /// The raw instruction unit, for reports.
        raw: u64,
    },
    /// An instruction the frontend could not lift.
    Failed(&'a LiftFailure),
}

/// One guest function to emit. Functions are given in entry order; a map
/// entry's guest range ends at the next function's entry, so the ranges of
/// a shard's map do not overlap.
#[derive(Clone, Debug)]
pub struct Function<'a> {
    /// The entry address.
    pub entry: u64,
    /// The host identifier of the C function.
    pub name: String,
    /// The readable guest name for crash reports, if there is one.
    pub guest_name: Option<String>,
    /// The guest bytes it spans from the entry, for crash mapping.
    pub span: u64,
    /// The instructions by address.
    pub insts: BTreeMap<u64, Insn<'a>>,
    /// Known targets of computed jumps, by the jump's address; the emitter
    /// branches to those inside the function directly.
    pub tables: BTreeMap<u64, Vec<u64>>,
    /// The landing pads in the function: resume points the unwinder enters
    /// by a computed jump (`RL_FN_LANDING_PADS`).
    pub pads: BTreeSet<u64>,
    /// The likely target of computed transfers out of the function, by the
    /// transfer's address, such as the function a PLT stub's GOT word is
    /// bound to: the emitter compares the target with it and, when they
    /// are equal, transfers to it by name.
    pub guesses: BTreeMap<u64, u64>,
    /// Instructions other than the entry that the runtime enters the
    /// function at, each with the name of a C function of its own that
    /// runs the function from there. Such a function is written as a stub
    /// and pieces, and each piece switches to these instructions too.
    pub entries: BTreeMap<u64, String>,
}

/// A host function that replaces the guest function at `entry`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Override {
    /// The guest address it replaces.
    pub entry: u64,
    /// The host function, with the lifted signature, declared by the
    /// frontend's headers.
    pub host_fn: String,
    /// Whether it may return `RL_PENDING` (`RL_FN_MAY_UNWIND`).
    pub may_unwind: bool,
    /// Whether control may come back to the return address of a call to it
    /// through the landing-pad dispatch (a `setjmp`).
    pub resume_point: bool,
    /// Whether the emitter declares it (`RL_LIFTED`) where it is used: a
    /// function of the build rather than one the frontend's headers
    /// declare, such as a lifted function of another emit or a bundled
    /// mod's switch.
    pub declare: bool,
    /// Whether the function is lifted code of the build (a bundled mod's
    /// switch) rather than host code: its entry carries `RL_FN_LIFTED`, so
    /// the runtime enters it as lifted code, on the guest's floating-point
    /// mode.
    pub lifted_code: bool,
}

/// The default [`Options::shard_bytes`]. Bytes bound translation-unit size,
/// but not the cost of lowering a single function's control flow. The piece
/// splitter also limits shared slow-path continuations.
pub const SHARD_BYTES: usize = 4 << 20;

/// The default [`Options::piece_bytes`].
pub const PIECE_BYTES: usize = 1 << 20;

/// Emitter options.
#[derive(Clone, Debug)]
pub struct Options {
    /// The most bytes of C per shard file. A shard closes before the
    /// function that would take it past this; a function larger on its own
    /// gets shards of its own.
    pub shard_bytes: usize,
    /// The most bytes of C per C function: a guest function whose C is
    /// longer is split into pieces of about this size, packed into shards
    /// of their own.
    pub piece_bytes: usize,
    /// The unit's name, for reports.
    pub unit_name: String,
    /// The C symbol of the unit table (`const rl_unit`), which the program
    /// lists for registration.
    pub unit_symbol: String,
    /// The guest load address of the module, for the function maps.
    pub module_base: u64,
    /// Whether the build may compile a shard in two parts ([`parts_header`]).
    pub parts: bool,
    /// The guest's I/O map, for I/O accesses of kind `Any`.
    pub io_map: relift_ir::IoMap,
    /// The identity of the guest image set, for `rl_unit.image_id`: the
    /// runtime loads a hot-loaded unit only when its id matches the static
    /// units' (docs/abi.md section 6).
    pub image_id: [u8; 32],
    /// A test hook, set only through `RELIFT_EMIT_TEST_FAULT`: the guest
    /// entry of a function whose first integer add is emitted as a subtract.
    /// It is the miscompile `relift diff` must find.
    pub test_fault: Option<u64>,
    /// When not zero, the guest bytes of a shard window: a shard holds
    /// only functions whose entries lie in one window of this many bytes
    /// from [`Options::module_base`], and is named by the window
    /// (`shard0012`, then `shard0012_1` when the window needs more than
    /// one). A change to one function then moves no function to another
    /// shard outside its window. When zero, functions fill each shard up
    /// to [`Options::shard_bytes`] and shards are numbered in order.
    pub window: u64,
    /// Whether dispatch may enter a function at any of its instructions:
    /// the unit table lists each instruction with the piece that switches
    /// to it on `c->pc` (`RL_FN_FRAGMENT`). For guests whose runtime opens
    /// every instruction at a boundary of its own, so that an interpreted
    /// run can go back to lifted code at the next instruction it reaches.
    /// The value masks instruction addresses: an address with bits outside
    /// it names a continuation block of the instruction at the masked
    /// address, kept in that instruction's piece.
    pub enter_anywhere: Option<u64>,
    /// Whether the C reads and writes the guest registers in their homes
    /// in the context rather than in locals stored and reloaded around
    /// every runtime call. For code built without optimization, where a
    /// local is a stack slot anyway: it halves the machine code of an
    /// instruction that ends in a runtime call.
    pub regs_in_context: bool,
    /// Functions outside this emit that direct transfers to their entries
    /// call by name in place of a function of this emit at the same entry,
    /// such as the functions of another emit of the same module. They are
    /// not listed in the unit table.
    pub calls: Vec<Override>,
    /// With `enter_anywhere`, list each run of consecutive instructions of
    /// one piece as one `RL_FN_RANGE` entry instead of one entry each.
    pub entry_ranges: bool,
    /// Name each piece of a split function in the function maps by its own
    /// C symbol, rather than all of them by the function's.
    pub piece_syms: bool,
    /// Where the guesses of computed transfers ([`Function::guesses`]) may
    /// go: a guess is taken only for a target in one of these ranges, and
    /// only while the range's condition holds.
    pub guess_ranges: Vec<GuessRange>,
    /// C declarations every shard needs for the conditions of
    /// [`Options::guess_ranges`].
    pub guess_decl: String,
    /// AOT bodies reachable only on a lookup miss at a specific computed jump.
    /// Indexed by enclosing function, then source PC, then target PC.
    pub jump_fallbacks: BTreeMap<u64, BTreeMap<u64, BTreeMap<u64, String>>>,
    /// Merge small callees into bounded local regions, keeping their dispatch entries.
    pub regions: bool,
    /// Trampoline mode (`docs/abi.md` section 5.5): a call and a return
    /// leave the C function by a tail call, so the host stack never mirrors
    /// the guest stack. The address after every call, every landing pad
    /// and the address after every trap are entries of their function.
    pub trampoline: bool,
    /// With `trampoline`: every preemption check leaves the registers in
    /// the context and resumes through the runtime's safe point
    /// (`rl_arm64_preempt_resume`), so a signal handler can run there and
    /// even change the resume address; and every jump back and every
    /// computed jump has a check, so no loop runs without one. The exit
    /// targets of the checks are entries.
    pub preempt_resume: bool,
    /// Counts every instruction run (`rl_count_insn`), for a cold copy that
    /// should be seen to run rarely.
    pub count_insns: bool,
    /// Whether every guest store outside the guest stack sets the write
    /// marks of the pages it wrote (`RL_E_MARK`, `rl_dirty_lifted` in
    /// `relift/abi_core.h`): for a guest whose runtime opens the mark table
    /// (`rl_guest_desc.write_marks`). A store is on the guest stack when its
    /// address is the stack pointer plus a constant.
    pub write_marks: bool,
    /// Whether the program has a cold copy whose dispatch slots cover every
    /// instruction of these functions that is no entry of this unit: then
    /// runs of instructions test their address guards of one base register
    /// once, at the run's start, and leave for the cold copy when that test
    /// fails (module `ranges`). Off for the cold copy itself and for builds
    /// without one, which keep every guard.
    pub cold_unit: bool,
    /// Emit a shard-local indexed dispatcher for a frontend's shared guards.
    /// This is available only when not using a per-function emission Store.
    pub indexed_guards: bool,
    /// Host C functions run before the instruction at an address, in order:
    /// each is called as `int f(rl_ctx *c, uint8_t *mem)` with the
    /// registers in the context, and the registers are read again after
    /// it.
    pub hooks: BTreeMap<u64, Vec<Hook>>,
    /// The alternative instructions of functions, by function entry
    /// ([`Alternatives`]). Hooks of an alternative are keyed by its key.
    pub alternatives: BTreeMap<u64, Alternatives>,
    /// The entry guard (docs/abi.md section 6.1): every C function a
    /// transfer enters first checks, once any page of lifted code was
    /// written, that its guest function's bytes are still the lifted ones,
    /// and runs the guest function through the run-time code engine when
    /// they are not. For guests whose programs may write any page, their
    /// code included.
    pub entry_guard: bool,
}

impl Options {
    fn indexed_guard_handler(&self, fe: &dyn Frontend) -> Option<&'static str> {
        if self.indexed_guards && !self.parts {
            fe.indexed_guard_handler()
        } else {
            None
        }
    }

    fn hooks_at(&self, key: u64) -> Option<&[Hook]> {
        self.hooks
            .get(&key)
            .map(Vec::as_slice)
            .filter(|hs| !hs.is_empty())
    }
}

/// The first key of an alternative instruction: an instruction lifted
/// from other bytes at a guest address that already holds one. Its key in
/// [`Function::insts`] is [`alt_key`]; its block keeps the guest address
/// as its `pc`.
pub const ALT_KEY: u64 = 1 << 63;

/// The bits of an instruction key that hold its guest address.
const PC_BITS: u32 = 40;

/// The key of alternative `n` (1 to 4095) of the instruction at `pc`, a
/// guest address below `1 << 40`.
pub fn alt_key(pc: u64, n: u64) -> u64 {
    assert!(
        pc >> PC_BITS == 0 && n >> 12 == 0,
        "alternative key out of range"
    );
    ALT_KEY | (n << PC_BITS) | pc
}

/// The key of the copy of instruction `key` in loop version `v` (1 to
/// 1023), which the emitter makes ([`Alternatives`]).
pub(crate) fn ver_key(key: u64, v: u64) -> u64 {
    debug_assert!(
        (key & !ALT_KEY) >> 52 == 0 && (key & ALT_KEY != 0 || key >> PC_BITS == 0),
        "loop version of an instruction past the key's guest addresses"
    );
    ALT_KEY | (v << 52) | key
}

/// The loop version of an instruction key, 0 for none.
pub(crate) fn key_version(key: u64) -> u64 {
    if key & ALT_KEY == 0 {
        return 0;
    }
    (key >> 52) & 0x3ff
}

/// The instruction an instruction key copies: the key without its loop
/// version.
pub(crate) fn base_key(key: u64) -> u64 {
    if key & ALT_KEY == 0 {
        return key;
    }
    let k = key & !(0x3ff << 52);
    if (k & !ALT_KEY) >> PC_BITS == 0 {
        k & !ALT_KEY
    } else {
        k
    }
}

/// The guest address an instruction key stands for. A key without
/// [`ALT_KEY`] is the guest address itself, at any width: only the keys of
/// alternatives and loop copies pack an address below `1 << 40`.
pub fn key_pc(key: u64) -> u64 {
    if key & ALT_KEY == 0 {
        return key;
    }
    key & ((1 << PC_BITS) - 1)
}

/// The choice between the instructions at one guest address: a tree over
/// switches whose leaves are instruction keys (the address itself for the
/// instruction under it, or an [`alt_key`]).
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Choice {
    /// The instruction with this key.
    Key(u64),
    /// `on` while switch `switch` is on, else `off`.
    If {
        /// The switch, an index into [`Alternatives::cond`].
        switch: usize,
        /// The choice while it is on.
        on: Box<Choice>,
        /// The choice while it is off.
        off: Box<Choice>,
    },
}

impl Choice {
    /// The keys of its leaves, in tree order.
    pub fn keys(&self) -> Vec<u64> {
        match self {
            Choice::Key(k) => vec![*k],
            Choice::If { on, off, .. } => {
                let mut v = on.keys();
                v.extend(off.keys());
                v
            }
        }
    }

    /// The key chosen while the switches `on` gives are on.
    pub fn pick(&self, on: &dyn Fn(usize) -> bool) -> u64 {
        match self {
            Choice::Key(k) => *k,
            Choice::If {
                switch,
                on: a,
                off: b,
            } => {
                if on(*switch) {
                    a.pick(on)
                } else {
                    b.pick(on)
                }
            }
        }
    }

    fn switches(&self, out: &mut BTreeSet<usize>) {
        if let Choice::If { switch, on, off } = self {
            out.insert(*switch);
            on.switches(out);
            off.switches(out);
        }
    }
}

/// The alternatives of one function: at each guest address in `at`, the
/// instruction run is chosen by switches whose values the function reads
/// once, where it starts ([`Alternatives::prologue`]), so one call runs
/// one combination throughout. A function with alternatives is emitted as
/// one C function and keeps no registers for its callers.
///
/// Each loop over chosen instructions (the addresses from a jump back's
/// target to the jump) is also emitted once with every switch of the loop
/// off and once per switch with only that one on, each copy with its
/// choices made: the loop's first instruction goes to the copy for the
/// switches as they are, so a loop runs no choice while at most one of its
/// switches is on. Any other mix runs the loop with its choices.
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct Alternatives {
    /// The choice at each guest address that has alternatives.
    pub at: BTreeMap<u64, Choice>,
    /// C statements at the start of the C function that take the switches.
    pub prologue: String,
    /// The C expression of each switch, valid after the prologue.
    pub cond: Vec<String>,
    /// Instructions not reached without an alternative (code only an
    /// alternative leads to): a loop over one of them gets a preemption
    /// check on every path.
    pub extra: BTreeSet<u64>,
}

impl Alternatives {
    /// The switches of the choices at the guest addresses in `range`.
    pub(crate) fn switches_in(&self, range: std::ops::RangeInclusive<u64>) -> BTreeSet<usize> {
        let mut out = BTreeSet::new();
        for c in self.at.range(range).map(|(_, c)| c) {
            c.switches(&mut out);
        }
        out
    }
}

/// A host function run before an instruction ([`Options::hooks`]).
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Hook {
    /// The C function.
    pub name: String,
    /// Whether a nonzero result returns from the function at once, as a
    /// return through the link register would (for a hook at a function's
    /// entry). Otherwise the result is ignored.
    pub may_return: bool,
}

/// Supplies a function's hooks given its entry and its (instruction address,
/// returns-from-the-function) pairs. The result is keyed by instruction address.
pub type HookSource<'a> = &'a (dyn Fn(u64, &[(u64, bool)]) -> BTreeMap<u64, Vec<Hook>> + Sync);

/// Collects hook sites for one emit, deduplicating hooks at shared instructions.
#[must_use]
pub fn collect_hooks(fns: &[Function<'_>], of: HookSource<'_>) -> BTreeMap<u64, Vec<Hook>> {
    collect_hooks_by(
        fns,
        of,
        |_, inst| matches!(inst, Insn::Lifted { block, .. } if block.exit.flow == relift_ir::Flow::Return),
    )
}

/// Collects hooks using a frontend's return predicate, which receives the
/// instruction key as well as the instruction (for modes or banks encoded there).
#[must_use]
pub fn collect_hooks_by(
    fns: &[Function<'_>],
    of: HookSource<'_>,
    is_return: impl Fn(u64, &Insn<'_>) -> bool,
) -> BTreeMap<u64, Vec<Hook>> {
    let mut hooks = BTreeMap::<u64, Vec<Hook>>::new();
    for f in fns {
        let insts: Vec<_> = f
            .insts
            .iter()
            .map(|(&pc, inst)| (pc, is_return(pc, inst)))
            .collect();
        for (pc, found) in of(f.entry, &insts) {
            let at_pc = hooks.entry(pc).or_default();
            for hook in found {
                if !at_pc.contains(&hook) {
                    at_pc.push(hook);
                }
            }
        }
    }
    hooks
}

/// Guest addresses a guess may name ([`Options::guess_ranges`]).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GuessRange {
    /// The first address.
    pub lo: u64,
    /// The address after the last.
    pub hi: u64,
    /// A C expression, nonzero at run time when a direct transfer to a
    /// function of the range is the transfer dispatch makes to its entry.
    /// `$target` expands to the guest address as a C constant; `$function`
    /// expands to the target's C function name.
    pub cond: String,
}

impl Default for Options {
    fn default() -> Options {
        Options {
            shard_bytes: SHARD_BYTES,
            piece_bytes: PIECE_BYTES,
            unit_name: "module".into(),
            unit_symbol: "rl_unit_module".into(),
            module_base: 0,
            parts: false,
            io_map: relift_ir::IoMap::memory(),
            image_id: [0; 32],
            test_fault: None,
            window: 0,
            enter_anywhere: None,
            regs_in_context: false,
            calls: Vec::new(),
            entry_ranges: false,
            piece_syms: true,
            guess_ranges: Vec::new(),
            guess_decl: String::new(),
            jump_fallbacks: BTreeMap::new(),
            regions: false,
            trampoline: false,
            preempt_resume: false,
            count_insns: false,
            write_marks: false,
            cold_unit: false,
            indexed_guards: false,
            hooks: BTreeMap::new(),
            alternatives: BTreeMap::new(),
            entry_guard: false,
        }
    }
}

/// One emitted file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct File {
    /// The file name, relative to the output directory.
    pub name: String,
    /// The C source.
    pub text: String,
    /// The functions a shard defines, by entry and host name; for the unit
    /// table, the entries inside functions that the table lists
    /// (trampoline-mode return targets and the like) by address and
    /// the host function that holds each; empty for other files.
    pub fns: Vec<(u64, String)>,
}

/// The name of the header that says which functions of each shard go into
/// part 1, in a module emitted with [`Options::parts`].
pub const PARTS_NAME: &str = "relift_parts.h";

/// The text of [`PARTS_NAME`] for a module emitted with [`Options::parts`].
///
/// Such a module's shards can each be compiled twice from one file: as
/// part 0 (the default) and as part 1 (with `-DRL_PART=1`). A function
/// named here is defined only in part 1, every other only in part 0, and
/// each part has its own function map, so the build can give a few
/// functions their own compile flags without emitting the module again.
/// `part1` lists, per shard file, the host names of its part-1 functions;
/// only those shards need a part-1 compile.
pub fn parts_header(part1: &[(&str, Vec<&str>)]) -> String {
    let mut t = String::from("/* Generated by the build: the part-1 functions of each shard. */\n");
    for (file, names) in part1 {
        if names.is_empty() {
            continue;
        }
        let _ = writeln!(t, "#define {} 1", shard_part_macro(file));
        for n in names {
            let _ = writeln!(t, "#define RL_PART_{n} 1");
        }
    }
    t
}

/// The macro [`parts_header`] defines for a shard file with part-1 functions.
fn shard_part_macro(file: &str) -> String {
    format!("RL_PART1_{}", file.trim_end_matches(".c"))
}

/// What [`emit`] produced.
#[derive(Clone, Debug, Default)]
pub struct Output {
    /// The prelude, the shards and the unit table.
    pub files: Vec<File>,
    /// How many instructions report themselves as undefined at run time.
    pub undefined: usize,
}

/// What a direct transfer to an entry calls.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct Target {
    /// The C function.
    pub(crate) name: String,
    /// Whether it is a lifted function of this module (declared by the
    /// shard) rather than an override (declared by the headers).
    pub(crate) lifted: bool,
    /// Whether calls to it are resume points.
    pub(crate) resume_point: bool,
    /// Whether a shard that calls it declares it.
    pub(crate) declare: bool,
    /// The callee-saved registers it returns unchanged ([`callee`]).
    pub(crate) keeps: callee::Keeps,
    /// Whether it leaves only by returning ([`callee::Prog::leaf`]): no
    /// cycle of transfers passes through it.
    pub(crate) leaf: bool,
    /// Whether this lifted body is a candidate for a region copy.
    pub(crate) merge: bool,
}

/// Emit one function per lifted block. Each tuple supplies its C name, block
/// and raw instruction. Names and block addresses must be unique. The input
/// need not be ordered; the ordinary emitter receives functions in PC order.
pub fn emit_blocks(fe: &dyn Frontend, blocks: &[(String, Block, u64)], opts: &Options) -> Output {
    let mut functions: Vec<_> = blocks
        .iter()
        .map(|(name, block, raw)| Function {
            entry: block.pc,
            name: name.clone(),
            guest_name: None,
            span: block.len.into(),
            insts: BTreeMap::from([(block.pc, Insn::Lifted { block, raw: *raw })]),
            tables: BTreeMap::new(),
            pads: BTreeSet::new(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    functions.sort_unstable_by_key(|f| f.entry);
    emit(fe, &functions, &[], opts)
}

/// Emits the functions `fns` and the overrides `overrides` with frontend `fe`.
pub fn emit(
    fe: &dyn Frontend,
    fns: &[Function<'_>],
    overrides: &[Override],
    opts: &Options,
) -> Output {
    emit_with(fe, fns, overrides, opts, &mut |_, _| {})
}

/// As [`emit`], calling `on(done, total)` with the functions emitted so far
/// and the total after every shard.
pub fn emit_with(
    fe: &dyn Frontend,
    fns: &[Function<'_>],
    overrides: &[Override],
    opts: &Options,
    on: &mut dyn FnMut(usize, usize),
) -> Output {
    let index: BTreeMap<u64, &Function<'_>> = if regions_enabled(opts) {
        fns.iter().map(|f| (f.entry, f)).collect()
    } else {
        BTreeMap::new()
    };
    let solve = callee::Shape::of(fe).any() && !opts.trampoline;
    let heads: Vec<Head> = fns.iter().map(Head::of).collect();
    let mut out = Output::default();
    out.undefined = emit_core(
        fe,
        Placement {
            heads: &heads,
            groups: &[],
            owners: &BTreeMap::new(),
            additional: &[],
        },
        overrides,
        opts,
        on,
        (
            &mut |ks, targets| {
                ks.iter()
                    .map(|&k| {
                        let f = &fns[k];
                        (f.entry, program(fe, f, targets, opts, solve))
                    })
                    .collect()
            },
            &mut |ks, targets, take| {
                for &k in ks {
                    let f = &fns[k];
                    let targets = Targets::new(targets);
                    let r = merged(fe, f, &targets, opts, &mut |t| {
                        region::Owned::of(fe, index.get(&t)?)
                    });
                    take(clip_tail(
                        &heads,
                        k,
                        f,
                        emit_one(fe, f, &targets, opts, r.as_ref()),
                    ));
                }
            },
        ),
        &mut |f| out.files.push(f),
    );
    out
}

/// As [`emit`], with bounded call regions requested for this emit.
pub fn emit_direct_regions(
    fe: &dyn Frontend,
    fns: &[Function<'_>],
    overrides: &[Override],
    opts: &Options,
) -> Output {
    emit(
        fe,
        fns,
        overrides,
        &Options {
            regions: true,
            ..opts.clone()
        },
    )
}

fn regions_enabled(opts: &Options) -> bool {
    opts.regions
        && !opts.trampoline
        && !opts.entry_guard
        && !opts.regs_in_context
        && !opts.cold_unit
        && opts.enter_anywhere.is_none()
        && opts.hooks.is_empty()
        && opts.alternatives.is_empty()
}

fn program(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &BTreeMap<u64, Target>,
    opts: &Options,
    solve: bool,
) -> callee::Prog {
    let fault = opts.test_fault == Some(f.entry)
        || opts.alternatives.contains_key(&f.entry)
        || (!opts.hooks.is_empty() && f.insts.keys().any(|&pc| opts.hooks_at(pc).is_some()));
    let mut prog = if solve {
        callee::program(fe, f, targets, fault)
    } else {
        callee::Prog::default()
    };
    prog.merge = regions_enabled(opts)
        && !fault
        && !opts.jump_fallbacks.contains_key(&f.entry)
        && region::mergeable(fe, f);
    prog
}

fn merged(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &Targets<'_>,
    opts: &Options,
    get: &mut dyn FnMut(u64) -> Option<region::Owned>,
) -> Option<region::Region> {
    if !regions_enabled(opts) {
        return None;
    }
    region::build(
        fe,
        f,
        targets,
        &|entry| opts.test_fault == Some(entry),
        &opts.guess_ranges,
        get,
    )
}

fn emit_one(
    fe: &dyn Frontend,
    f: &Function<'_>,
    targets: &Targets<'_>,
    opts: &Options,
    region: Option<&region::Region>,
) -> func::Emitted1 {
    if let Some(r) = region {
        let emitted = func::emit_linked(fe, &r.function(f), targets, opts, &r.links);
        if emitted.pieces.len() == 1 && emitted.undefined == 0 {
            return emitted;
        }
    }
    func::emit_function(fe, f, targets, opts)
}

/// One function as [`emit_streamed`] takes it before its code: what the
/// unit table, the function maps and calls to it need.
#[derive(Clone, Debug)]
pub struct Head {
    /// The entry address.
    pub entry: u64,
    /// The host identifier of the C function.
    pub name: String,
    /// The readable guest name for crash reports, if there is one.
    pub guest_name: Option<String>,
    /// The guest bytes it spans from the entry, for crash mapping.
    pub span: u64,
    /// The landing pads in the function.
    pub pads: BTreeSet<u64>,
}

impl Head {
    /// The head of `f`.
    pub fn of(f: &Function<'_>) -> Head {
        Head {
            entry: f.entry,
            name: f.name.clone(),
            guest_name: f.guest_name.clone(),
            span: f.span,
            pads: f.pads.clone(),
        }
    }
}

/// Clip a split tail to an actual instruction after its guest neighbor.
/// Do this after reuse: the preceding span is not part of the cache key.
fn clip_tail(heads: &[Head], k: usize, f: &Function<'_>, mut e: func::Emitted1) -> func::Emitted1 {
    if e.pieces.len() > 1
        && let Some(prev) = heads[..k].last()
    {
        let floor = prev.entry.saturating_add(prev.span).min(f.entry);
        let mut first = None;
        for pc in e.pieces.iter_mut().filter_map(|p| p.first_pc.as_mut()) {
            if *pc >= floor {
                break;
            }
            *pc = *first.get_or_insert_with(|| {
                f.insts
                    .range(floor..f.entry)
                    .next()
                    .map_or(f.entry, |(&addr, _)| addr)
            });
        }
    }
    e
}

/// Lends functions to [`emit_streamed`]: called with indices into its
/// heads, in order, it calls the sink with each index and that function,
/// whose head must be the one at the index. The emitter lends each
/// function more than once (the callee analysis, then the C). With
/// [`Options::regions`], a root's emission can reenter the lender to
/// borrow a small callee; the outer borrow must remain valid.
pub type Lend<'l> = dyn Fn(&[usize], &mut dyn FnMut(usize, &Function<'_>)) + Sync + 'l;

/// How many neighboring functions one thread takes at a time.
const GROUP: usize = 16;

/// How many groups of [`GROUP`] functions per worker thread may be
/// emitted ahead of the shard being packed: the C of at most this many
/// groups per thread is held at once.
const AHEAD: usize = 2;

/// As [`emit_with`], for the functions `heads` whose code `lend` gives a
/// few at a time, so that only those are held; `fe` turns them into C on
/// up to one thread per CPU. Each file goes to `sink` when it is complete,
/// in the order [`emit`] gives them. Gives the number of instructions that
/// report themselves as undefined at run time ([`Output::undefined`]).
pub fn emit_streamed(
    fe: &(dyn Frontend + Sync),
    heads: &[Head],
    lend: &Lend<'_>,
    overrides: &[Override],
    opts: &Options,
    on: &mut dyn FnMut(usize, usize),
    sink: &mut dyn FnMut(File),
) -> usize {
    let from = Stream {
        heads,
        lend,
        store: None,
    };
    emit_reusing(fe, &from, overrides, opts, on, sink)
}

/// The functions [`emit_reusing`] emits: their heads, what lends their
/// code ([`emit_streamed`]), and the store of earlier emits, if any.
pub struct Stream<'a> {
    /// The functions before their code.
    pub heads: &'a [Head],
    /// Lends their code.
    pub lend: &'a Lend<'a>,
    /// Where the C of earlier emits is kept.
    pub store: Option<&'a dyn Store>,
}

/// As [`emit_streamed`], taking the C of each function whose input and
/// direct-call targets are unchanged from `store` and keeping the C of
/// every function there. The files are the same as without a store.
pub fn emit_reusing(
    fe: &(dyn Frontend + Sync),
    from: &Stream<'_>,
    overrides: &[Override],
    opts: &Options,
    on: &mut dyn FnMut(usize, usize),
    sink: &mut dyn FnMut(File),
) -> usize {
    emit_reusing_grouped(fe, from, overrides, opts, &[], on, sink)
}

/// As [`emit_reusing`], with explicit groups of guest entry addresses.
///
/// The first group naming a lifted entry owns it; duplicates and unknown
/// entries are ignored. Ordinary shards retain their window names. Nonempty
/// groups follow them as `hotNNNN[_k].c`, in guest order within each group and
/// subject to the same size and splitting rules. Grouping changes placement,
/// not the function-store keys or write order. Only the selected functions
/// are held until ordinary shards have streamed out.
pub fn emit_reusing_grouped(
    fe: &(dyn Frontend + Sync),
    from: &Stream<'_>,
    overrides: &[Override],
    opts: &Options,
    groups: &[&[u64]],
    on: &mut dyn FnMut(usize, usize),
    sink: &mut dyn FnMut(File),
) -> usize {
    emit_with_owners(
        fe,
        from,
        overrides,
        opts,
        (groups, &BTreeMap::new()),
        on,
        sink,
    )
}

/// Like [`emit_reusing_grouped`], with independent dispatch entries attributed
/// to an enclosing guest function. These entries are not direct-call or
/// inlining candidates. Hooks remain keyed by actual instruction address.
pub fn emit_with_owners(
    fe: &(dyn Frontend + Sync),
    from: &Stream<'_>,
    overrides: &[Override],
    opts: &Options,
    placement: (&[&[u64]], &BTreeMap<u64, u64>),
    on: &mut dyn FnMut(usize, usize),
    sink: &mut dyn FnMut(File),
) -> usize {
    emit_placed(
        fe,
        from,
        overrides,
        opts,
        Placement {
            heads: from.heads,
            groups: placement.0,
            owners: placement.1,
            additional: &[],
        },
        on,
        sink,
    )
}

/// Emits a stream whose pad-free continuation wrappers are already defined by
/// `Function::entries` on their shared bodies. Keep their original dispatch
/// spans, but store and place each body with its wrappers as one function.
pub fn emit_continuations(
    fe: &(dyn Frontend + Sync),
    from: &Stream<'_>,
    opts: &Options,
    owners: &BTreeMap<u64, u64>,
    additional: &[Head],
    sink: &mut dyn FnMut(File),
) -> usize {
    assert!(
        additional
            .iter()
            .all(|h| h.pads.is_empty() && owners.contains_key(&h.entry))
    );
    emit_placed(
        fe,
        from,
        &[],
        opts,
        Placement {
            heads: from.heads,
            groups: &[],
            owners,
            additional,
        },
        &mut |_, _| {},
        sink,
    )
}

struct Placement<'a> {
    heads: &'a [Head],
    groups: &'a [&'a [u64]],
    owners: &'a BTreeMap<u64, u64>,
    additional: &'a [Head],
}

fn emit_placed(
    fe: &(dyn Frontend + Sync),
    from: &Stream<'_>,
    overrides: &[Override],
    opts: &Options,
    placement: Placement<'_>,
    on: &mut dyn FnMut(usize, usize),
    sink: &mut dyn FnMut(File),
) -> usize {
    let Stream { heads, lend, store } = *from;
    assert!(store.is_none() || opts.indexed_guard_handler(fe).is_none());
    let salt = reuse::salt(fe, opts);
    let solve = callee::Shape::of(fe).any() && !opts.trampoline;
    let index: std::collections::HashMap<u64, usize> = if regions_enabled(opts) {
        heads
            .iter()
            .enumerate()
            .map(|(k, h)| (h.entry, k))
            .collect()
    } else {
        Default::default()
    };
    emit_core(
        fe,
        placement,
        overrides,
        opts,
        on,
        (
            &mut |ks, targets| {
                let groups: Vec<&[usize]> = ks.chunks(GROUP).collect();
                parallel(&groups, |g| {
                    let mut out = Vec::with_capacity(g.len());
                    lend(g, &mut |_, f| {
                        out.push((f.entry, program(fe, f, targets, opts, solve)));
                    });
                    out
                })
                .into_iter()
                .flatten()
                .collect()
            },
            &mut |ks, targets, take| {
                let groups: Vec<&[usize]> = ks.chunks(GROUP).collect();
                let ahead = AHEAD * relift_proc::workers::jobs();
                let one = |g: &&[usize]| {
                    let mut out = Vec::with_capacity(g.len());
                    lend(g, &mut |k, f| {
                        let clip = |e| clip_tail(heads, k, f, e);
                        let fault = opts.test_fault == Some(f.entry);
                        let seen = Targets::new(targets);
                        let region = merged(fe, f, &seen, opts, &mut |t| {
                            let k = *index.get(&t)?;
                            let mut member = None;
                            lend(&[k], &mut |_, f| member = region::Owned::of(fe, f));
                            member
                        });
                        let emit = || emit_one(fe, f, &seen, opts, region.as_ref());
                        let Some(store) = store else {
                            out.push((clip(emit()), None));
                            return;
                        };
                        let mut input = reuse::input(fe, &salt, f, fault);
                        if let Some(sites) = opts.jump_fallbacks.get(&f.entry) {
                            input.extend(format!("private:{sites:?}").as_bytes());
                        }
                        for member in region.iter().flat_map(|r| &r.members) {
                            reuse::put_member(&mut input, fe, member);
                        }
                        let key = store.key(&input);
                        if let Some(bytes) = store.get(&key)
                            && let Some(e) = reuse::reuse(&bytes, targets)
                        {
                            out.push((clip(e), Some((f.entry, key, bytes, true))));
                            return;
                        }
                        let e = emit();
                        let kept = reuse::output(&e, &seen).map(|b| (f.entry, key, b, false));
                        out.push((clip(e), kept));
                    });
                    out
                };
                relift_proc::workers::ordered(
                    &groups,
                    ahead,
                    one,
                    |out: Vec<(func::Emitted1, Kept)>| {
                        for (e, kept) in out {
                            if let (Some(s), Some((entry, key, bytes, reused))) = (store, kept) {
                                s.keep(entry, &key, bytes, reused);
                            }
                            take(e);
                        }
                    },
                );
            },
        ),
        sink,
    )
}

/// `f` of every item of `items`, in order, on up to the `jobs` setting's threads.
fn parallel<T: Sync, R: Send>(items: &[T], f: impl Fn(&T) -> R + Sync) -> Vec<R> {
    relift_proc::workers::parallel(items, f)
}

/// One function's C as [`Store::keep`] takes it: its entry, key, bytes
/// and whether they came from the store.
type Kept = Option<(u64, Key, Vec<u8>, bool)>;

/// Gives `take` the C of each of a run of functions, by index and in
/// order, with the direct-call targets of the module.
type Compute<'c> = dyn FnMut(&[usize], &BTreeMap<u64, Target>, &mut dyn FnMut(func::Emitted1)) + 'c;

/// Gives the [`callee::Prog`] of each of a run of functions, by index,
/// with the direct-call targets of the module.
type Programs<'c> = dyn FnMut(&[usize], &BTreeMap<u64, Target>) -> Vec<(u64, callee::Prog)> + 'c;

/// Emits the functions `heads`, whose programs and C `code` gives for a
/// run of indices into them, and gives each file to `sink`.
fn emit_core(
    fe: &dyn Frontend,
    layout: Placement<'_>,
    overrides: &[Override],
    opts: &Options,
    on: &mut dyn FnMut(usize, usize),
    code: (&mut Programs<'_>, &mut Compute<'_>),
    sink: &mut dyn FnMut(File),
) -> usize {
    let Placement {
        heads,
        groups,
        owners,
        additional,
    } = layout;
    let (programs, compute) = code;
    let mut targets: BTreeMap<u64, Target> = heads
        .iter()
        .map(|f| {
            (
                f.entry,
                Target {
                    name: f.name.clone(),
                    lifted: true,
                    resume_point: false,
                    declare: true,
                    keeps: 0,
                    leaf: false,
                    merge: false,
                },
            )
        })
        .collect();
    for o in overrides {
        targets.insert(
            o.entry,
            Target {
                name: o.host_fn.clone(),
                lifted: false,
                resume_point: o.resume_point,
                declare: o.declare,
                keeps: 0,
                leaf: false,
                merge: false,
            },
        );
    }
    let kept: Vec<usize> = (0..heads.len())
        .filter(|&k| targets.get(&heads[k].entry).is_some_and(|t| t.lifted))
        .collect();
    let private: BTreeSet<_> = opts
        .jump_fallbacks
        .values()
        .flat_map(|sites| sites.values())
        .flat_map(|targets| targets.keys().copied())
        .collect();
    for pc in owners.keys().chain(&private) {
        targets.remove(pc);
    }
    for o in &opts.calls {
        if targets.get(&o.entry).is_none_or(|t| t.lifted) {
            targets.insert(
                o.entry,
                Target {
                    name: o.host_fn.clone(),
                    lifted: false,
                    resume_point: o.resume_point,
                    declare: o.declare,
                    keeps: 0,
                    leaf: false,
                    merge: false,
                },
            );
        }
    }
    let shape = callee::Shape::of(fe);
    let solve = shape.any() && !opts.trampoline;
    if solve || regions_enabled(opts) {
        let progs: BTreeMap<u64, callee::Prog> = programs(&kept, &targets)
            .into_iter()
            .filter(|(pc, _)| !owners.contains_key(pc) && !private.contains(pc))
            .collect();
        if solve {
            for (e, k) in callee::solve(&shape, &progs) {
                if let Some(t) = targets.get_mut(&e).filter(|t| t.lifted) {
                    t.keeps = k;
                    t.leaf = progs[&e].leaf;
                }
            }
        }
        for (e, prog) in progs {
            if let Some(t) = targets.get_mut(&e).filter(|t| t.lifted) {
                t.merge = prog.merge;
            }
        }
    }
    let fns: Vec<&Head> = kept.iter().map(|&k| &heads[k]).collect();
    let hot = hot_groups(&fns, groups);
    let mut undefined = 0;
    sink(File {
        name: PRELUDE_NAME.into(),
        text: PRELUDE.into(),
        fns: Vec::new(),
    });
    let mut w = Shards {
        owners,
        header: format!(
            "{}#include \"{PRELUDE_NAME}\"\n{}",
            includes(fe),
            opts.guess_decl
        ),
        opts,
        targets: &targets,
        maps: Vec::new(),
        sink,
        cur: Shard::default(),
        window: ShardWindow::Sequential,
        last: None,
        indexed_guard_handler: opts.indexed_guard_handler(fe),
    };
    let mut flags = Vec::with_capacity(fns.len());
    let mut inner: BTreeMap<u64, String> = BTreeMap::new();
    let budget = opts.shard_bytes.max(1);
    let mut next = 0;
    let mut pack = |k: usize, e: func::Emitted1| {
        let done = next;
        next += 1;
        let f = fns[k];
        let window = if let Some(&group) = hot.get(&k) {
            ShardWindow::Hot(group)
        } else {
            f.entry
                .saturating_sub(opts.module_base)
                .checked_div(opts.window)
                .map_or(ShardWindow::Sequential, ShardWindow::Regular)
        };
        if window != w.window && !w.cur.fns.is_empty() {
            w.flush();
            on(done, fns.len());
        }
        w.window = window;
        undefined += e.undefined;
        // A shard map's range stops at the next function of the module, so
        // maps of different shards never overlap either.
        let span = fns
            .get(k + 1)
            .map_or(f.span, |n| f.span.min(n.entry.saturating_sub(f.entry)));
        let entry = MapEntry {
            entry: f.entry,
            fn_addr: f.entry,
            span,
            flags: e.flags,
            host: String::new(),
            guest_name: f.guest_name.clone(),
            sym: f.name.clone(),
            part: f.name.clone(),
        };
        if e.pieces.len() == 1 {
            if !w.cur.fns.is_empty() && w.cur.body.len() + e.len() > budget {
                w.flush();
                on(done, fns.len());
            }
            w.cur.callees.extend(e.callees);
            if let Some(p) = e.pieces.into_iter().next() {
                w.push(&f.name, &p);
            }
            w.cur.defined.push(f.name.clone());
            w.cur.fns.push(MapEntry {
                host: f.name.clone(),
                ..entry
            });
            return;
        }
        // A split function: its pieces fill shards of their own, and each
        // piece has a map entry over the guest range it holds. The stub
        // and the functions of its other entries have empty ranges at the
        // lowest address and come first, so the table stays sorted. A function split only to be entered anywhere or at more
        // entries that fits in a shard shares it.
        let entered = e.pieces.iter().filter(|p| p.first_pc.is_none()).count() > 1;
        let shared = (opts.enter_anywhere.is_some() || entered) && e.len() <= budget;
        if !w.cur.fns.is_empty() && (!shared || w.cur.body.len() + e.len() > budget) {
            w.flush();
            on(done, fns.len());
        }
        let names: Vec<String> = e.pieces.iter().map(|p| p.name.clone()).collect();
        let callees = e.callees;
        if shared {
            w.cur.callees.extend(callees.iter().copied());
            w.cur.declared.extend(names.iter().cloned());
        }
        let end = f.entry.saturating_add(span);
        let starts: Vec<u64> = e
            .pieces
            .iter()
            .filter_map(|p| p.first_pc)
            .map(|pc| pc.min(end))
            .collect();
        let lo = starts.first().map_or(f.entry, |&pc| pc.min(f.entry));
        let mut pieces = e.pieces;
        pieces.sort_by_key(|p| p.first_pc.is_some());
        let mut held = 0;
        for p in pieces {
            if !w.cur.fns.is_empty() && w.cur.body.len() + p.text.len() > budget {
                w.flush();
            }
            if w.cur.fns.is_empty() {
                w.cur.callees.extend(callees.iter().copied());
                w.cur.declared.extend(names.iter().cloned());
            }
            let (start, size) = match p.first_pc {
                None => (lo, 0),
                Some(pc) => {
                    let start = if held == 0 {
                        lo
                    } else {
                        starts.get(held).copied().unwrap_or(pc)
                    };
                    held += 1;
                    let stop = starts.get(held).copied().unwrap_or(end).min(end);
                    (start, stop.saturating_sub(start))
                }
            };
            w.push(&f.name, &p);
            let mut row = MapEntry {
                entry: start,
                span: size,
                host: p.name.clone(),
                sym: if opts.piece_syms {
                    p.name.clone()
                } else {
                    f.name.clone()
                },
                ..entry.clone()
            };
            // A piece can hold both a below-entry tail and the entry itself.
            // GDB needs a row starting at the entry, and the tail can be
            // wider than the map's 32-bit size. Split before narrowing it.
            if start < f.entry && size > f.entry - start {
                let tail = f.entry - start;
                w.cur.fns.push(MapEntry {
                    span: tail,
                    ..row.clone()
                });
                row.entry = f.entry;
                row.span -= tail;
            }
            w.cur.fns.push(row);
            w.cur.defined.push(p.name);
        }
        if !shared {
            w.flush();
            on(next, fns.len());
        }
    };
    // Keep store writes and metadata in guest order. Defer placement only
    // for explicitly grouped bodies, never the intervening ordinary ones.
    let mut deferred = BTreeMap::new();
    compute(&kept, &targets, &mut |e| {
        let k = flags.len();
        flags.push(e.flags);
        for (pc, piece) in &e.inner {
            inner.entry(*pc).or_insert_with(|| piece.clone());
        }
        if let Some(&group) = hot.get(&k) {
            deferred.insert((group, k), e);
        } else {
            pack(k, e);
        }
    });
    for ((_, k), e) in deferred {
        pack(k, e);
    }
    if !w.cur.fns.is_empty() {
        w.flush();
        on(fns.len(), fns.len());
    }
    let maps = std::mem::take(&mut w.maps);
    let (fns, flags) = if additional.is_empty() {
        (fns, flags)
    } else {
        let mut rows: Vec<_> = fns.into_iter().zip(flags).collect();
        rows.extend(additional.iter().map(|h| (h, "RL_FN_MAY_UNWIND")));
        rows.sort_unstable_by_key(|(h, _)| h.entry);
        assert!(rows.windows(2).all(|p| p[0].0.entry < p[1].0.entry));
        rows.into_iter().unzip()
    };
    let (fns, flags) = if private.is_empty() {
        (fns, flags)
    } else {
        assert!(!opts.trampoline && opts.enter_anywhere.is_none());
        inner.retain(|pc, _| !private.contains(pc));
        fns.into_iter()
            .zip(flags)
            .filter(|(h, _)| !private.contains(&h.entry))
            .unzip()
    };
    (w.sink)(File {
        name: "unit.c".into(),
        text: unit_table(fe, &fns, overrides, &flags, &inner, &maps, opts),
        fns: inner.iter().map(|(pc, f)| (*pc, f.clone())).collect(),
    });
    undefined
}

/// Map original function indices to compact, first-claim group numbers.
fn hot_groups(fns: &[&Head], groups: &[&[u64]]) -> BTreeMap<usize, usize> {
    let mut placement = BTreeMap::new();
    if groups.is_empty() {
        return placement;
    }
    let mut eligible: BTreeMap<_, _> = fns.iter().enumerate().map(|(k, f)| (f.entry, k)).collect();
    let mut group = 0;
    for entries in groups {
        let before = placement.len();
        for entry in *entries {
            if let Some(k) = eligible.remove(entry) {
                placement.insert(k, group);
            }
        }
        group += usize::from(placement.len() != before);
    }
    placement
}

/// One function-map entry of a shard.
#[derive(Clone)]
struct MapEntry {
    /// The first guest address the entry covers.
    entry: u64,
    /// The entry of the guest function, which a piece belongs to.
    fn_addr: u64,
    span: u64,
    flags: &'static str,
    /// The host function the entry names.
    host: String,
    /// Its symbol name, for reports.
    sym: String,
    guest_name: Option<String>,
    /// The C name of the guest function, which names its part macro.
    part: String,
}

/// The shard being filled.
#[derive(Default)]
struct Shard {
    body: String,
    guards: Vec<(u64, u32)>,
    callees: BTreeSet<u64>,
    /// The C functions it defines.
    defined: Vec<String>,
    /// More C functions it declares (the pieces of a split function).
    declared: Vec<String>,
    fns: Vec<MapEntry>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ShardWindow {
    Sequential,
    Regular(u64),
    Hot(usize),
}

/// The shards written so far.
struct Shards<'a> {
    owners: &'a BTreeMap<u64, u64>,
    header: String,
    indexed_guard_handler: Option<&'static str>,
    opts: &'a Options,
    targets: &'a BTreeMap<u64, Target>,
    /// The map and the file name of each shard written.
    maps: Vec<(String, String)>,
    sink: &'a mut dyn FnMut(File),
    cur: Shard,
    /// The window of the shard being filled, with [`Options::window`].
    window: ShardWindow,
    /// The window and number in it of the last shard written.
    last: Option<(ShardWindow, u32)>,
}

impl Shards<'_> {
    /// Adds C of the guest function named `part` to the current shard,
    /// inside its part guard when the module is emitted in parts.
    fn push(&mut self, part: &str, piece: &func::Piece) {
        if !piece.guards.is_empty() {
            let _ = writeln!(
                self.cur.body,
                "enum {{ rl_guard_base_{} = {} }};",
                piece.name,
                self.cur.guards.len()
            );
            self.cur.guards.extend_from_slice(&piece.guards);
        }
        if self.opts.parts {
            let _ = writeln!(self.cur.body, "#if defined(RL_PART_{part}) == RL_PART");
        }
        self.cur.body.push_str(&piece.text);
        if self.opts.parts {
            self.cur.body.push_str("#endif\n");
        }
    }

    /// Closes the current shard into a file.
    fn flush(&mut self) {
        let sh = std::mem::take(&mut self.cur);
        let i = self.maps.len();
        let opts = self.opts;
        let own: BTreeSet<&str> = sh.defined.iter().map(String::as_str).collect();
        let mut text = self.header.clone();
        if opts.parts {
            let _ = writeln!(
                text,
                "#include \"{PARTS_NAME}\"\n#ifndef RL_PART\n#define RL_PART 0\n#endif"
            );
        }
        let mut decl: BTreeSet<&str> = BTreeSet::new();
        for c in &sh.callees {
            if let Some(t) = self.targets.get(c).filter(|t| t.declare)
                && !own.contains(t.name.as_str())
                && decl.insert(&t.name)
            {
                let _ = writeln!(text, "RL_LIFTED({});", t.name);
            }
        }
        for d in sh.declared.iter().chain(&sh.defined) {
            if decl.insert(d) {
                let _ = writeln!(text, "RL_LIFTED({d});");
            }
        }
        if let Some(handler) = self.indexed_guard_handler.filter(|_| !sh.guards.is_empty()) {
            let n = sh.guards.len();
            let _ = writeln!(
                text,
                "static const struct {{ uint64_t pc[{n}]; uint32_t code[{n}]; }} rl_guard_sites = {{ .pc = {{"
            );
            for (pc, _) in &sh.guards {
                let _ = writeln!(text, "    UINT64_C({pc:#x}),");
            }
            text.push_str("}, .code = {\n");
            for (_, code) in &sh.guards {
                let _ = writeln!(text, "    {code:#x}u,");
            }
            let _ = writeln!(
                text,
                "}} }};\nstatic __attribute__((cold, noinline)) int rl_cold_guard(rl_ctx *c, uint8_t *mem, unsigned i) {{\n    return {handler}(c, mem, rl_guard_sites.code[i], rl_guard_sites.pc[i]);\n}}"
            );
        }
        text.push_str(&sh.body);
        let mut infos = String::new();
        for (k, f) in sh.fns.iter().enumerate() {
            let size = sh
                .fns
                .get(k + 1)
                .map_or(f.span, |n| f.span.min(n.entry - f.entry));
            if opts.parts {
                let _ = writeln!(infos, "#if defined(RL_PART_{}) == RL_PART", f.part);
            }
            let _ = writeln!(
                infos,
                "    {{ UINT64_C({:#x}), UINT64_C({:#x}), {}u, {}, {}, {}, {} }},",
                f.entry,
                self.owners.get(&f.fn_addr).copied().unwrap_or(f.fn_addr),
                u32::try_from(size).unwrap_or(u32::MAX),
                f.flags,
                f.host,
                relift_guest::c_string(&f.sym),
                f.guest_name
                    .as_ref()
                    .map_or_else(|| "0".to_string(), |g| relift_guest::c_string(g))
            );
            if opts.parts {
                infos.push_str("#endif\n");
            }
        }
        let sub = match self.last {
            Some((last, sub)) if last == self.window && last != ShardWindow::Sequential => sub + 1,
            _ => 0,
        };
        self.last = Some((self.window, sub));
        let suffix = if sub == 0 {
            String::new()
        } else {
            format!("_{sub}")
        };
        let (shard, map) = match self.window {
            ShardWindow::Sequential => (format!("shard{i:04}{suffix}"), format!("map{i}{suffix}")),
            ShardWindow::Regular(n) => (format!("shard{n:04}{suffix}"), format!("map{n}{suffix}")),
            ShardWindow::Hot(n) => (format!("hot{n:04}{suffix}"), format!("hot_map{n}{suffix}")),
        };
        let map = format!("{}_{map}", opts.unit_symbol);
        let mut owners: Vec<(u64, String)> = Vec::new();
        for f in &sh.fns {
            let o = (f.fn_addr, f.part.clone());
            if !owners.contains(&o) {
                owners.push(o);
            }
        }
        if opts.parts {
            // Each part maps the functions it defines; a zero entry ends
            // the table so that it is never empty.
            let _ = write!(
                text,
                "\nRL_TEXT_BOUNDS_DECLARE();\nstatic const rl_fn_info fns[] = {{\n{infos}    {{ 0 }},\n}};\n#if RL_PART == 0\n#define RL_PART_MAP {map}\n#else\n#define RL_PART_MAP {map}_p1\n#endif\nconst rl_fn_map RL_PART_MAP;\nconst rl_fn_map RL_PART_MAP = {{ RL_FN_MAP_VERSION, (uint32_t)(sizeof fns / sizeof fns[0]) - 1u, fns, {}, {}, UINT64_C({:#x}), RL_TEXT_LO, RL_TEXT_HI }};\n",
                relift_guest::c_string(&opts.unit_name),
                relift_guest::c_string(&shard),
                opts.module_base
            );
            self.maps.push((map, shard.clone()));
            (self.sink)(File {
                name: format!("{shard}.c"),
                text,
                fns: owners,
            });
            return;
        }
        let _ = write!(
            text,
            "\nRL_TEXT_BOUNDS_DECLARE();\nstatic const rl_fn_info fns[] = {{\n{infos}}};\nconst rl_fn_map {map};\nconst rl_fn_map {map} = {{ RL_FN_MAP_VERSION, {}u, fns, {}, {}, UINT64_C({:#x}), RL_TEXT_LO, RL_TEXT_HI }};\n",
            sh.fns.len(),
            relift_guest::c_string(&opts.unit_name),
            relift_guest::c_string(&shard),
            opts.module_base
        );
        self.maps.push((map, shard.clone()));
        (self.sink)(File {
            name: format!("{shard}.c"),
            text,
            fns: owners,
        });
    }
}

fn includes(fe: &dyn Frontend) -> String {
    fe.abi_headers()
        .iter()
        .map(|h| format!("#include <{h}>\n"))
        .collect()
}

fn unit_table(
    fe: &dyn Frontend,
    fns: &[&Head],
    overrides: &[Override],
    flags: &[&'static str],
    inner: &BTreeMap<u64, String>,
    maps: &[(String, String)],
    opts: &Options,
) -> String {
    let mut t = includes(fe);
    if opts.parts {
        let _ = writeln!(t, "#include \"{PARTS_NAME}\"");
    }
    for f in fns {
        let _ = writeln!(t, "RL_LIFTED({});", f.name);
    }
    for o in overrides.iter().filter(|o| o.declare) {
        let _ = writeln!(t, "RL_LIFTED({});", o.host_fn);
    }
    let pieces: BTreeSet<&str> = inner.values().map(String::as_str).collect();
    for p in &pieces {
        let _ = writeln!(t, "RL_LIFTED({p});");
    }
    for (m, shard) in maps {
        let _ = writeln!(t, "extern const rl_fn_map {m};");
        if opts.parts {
            let _ = writeln!(
                t,
                "#ifdef {}\nextern const rl_fn_map {m}_p1;\n#endif",
                shard_part_macro(shard)
            );
        }
    }
    let mut entries: Vec<(u64, String)> = fns
        .iter()
        .enumerate()
        .map(|(i, f)| {
            (
                f.entry,
                format!(
                    "    {{ UINT64_C({:#x}), {}u, {}, {} }},",
                    f.entry,
                    u32::try_from(f.span).unwrap_or(u32::MAX),
                    flags.get(i).copied().unwrap_or("RL_FN_MAY_UNWIND"),
                    f.name
                ),
            )
        })
        .collect();
    let entry_of: BTreeSet<u64> = entries.iter().map(|(a, _)| *a).collect();
    let pads_of: BTreeSet<u64> = if fe.pad_resume().is_some() && !opts.trampoline {
        fns.iter().flat_map(|f| f.pads.iter().copied()).collect()
    } else {
        BTreeSet::new()
    };
    let granule = fe.granule();
    let mut run: Option<(u64, u64, &str)> = None;
    let close = |run: Option<(u64, u64, &str)>, entries: &mut Vec<(u64, String)>| {
        if let Some((lo, n, piece)) = run {
            let line = if opts.entry_ranges && n > 1 {
                format!(
                    "    {{ UINT64_C({lo:#x}), {}u, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT | RL_FN_RANGE, {piece} }},",
                    n * granule
                )
            } else {
                format!(
                    "    {{ UINT64_C({lo:#x}), 0u, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, {piece} }},"
                )
            };
            entries.push((lo, line));
        }
    };
    for (pc, piece) in inner {
        if entry_of.contains(pc) || pads_of.contains(pc) || overrides.iter().any(|o| o.entry == *pc)
        {
            close(run.take(), &mut entries);
            continue;
        }
        match run {
            Some((lo, n, p)) if opts.entry_ranges && p == piece && lo + n * granule == *pc => {
                run = Some((lo, n + 1, p));
            }
            _ => {
                close(run.take(), &mut entries);
                run = Some((*pc, 1, piece.as_str()));
            }
        }
    }
    close(run.take(), &mut entries);
    let pad_entries: Vec<String> = pads_of
        .iter()
        .filter(|p| !entry_of.contains(p) && !overrides.iter().any(|o| o.entry == **p))
        .filter_map(|p| {
            inner.get(p).map(|piece| {
                format!(
                    "    {{ UINT64_C({p:#x}), 0u, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, {piece} }},"
                )
            })
        })
        .collect();
    if let Some(resume) = fe.pad_resume().filter(|_| !opts.trampoline) {
        let taken: BTreeSet<u64> = entries.iter().map(|(a, _)| *a).collect();
        let mut pads: BTreeSet<u64> = fns.iter().flat_map(|f| f.pads.iter().copied()).collect();
        pads.retain(|p| !taken.contains(p) && !overrides.iter().any(|o| o.entry == *p));
        for p in pads {
            entries.push((
                p,
                format!(
                    "    {{ UINT64_C({p:#x}), 0u, RL_FN_MAY_UNWIND | RL_FN_FRAGMENT, {resume} }},"
                ),
            ));
        }
    }
    for o in overrides {
        let fl = format!(
            "RL_FN_OVERRIDE{}{}",
            if o.may_unwind {
                " | RL_FN_MAY_UNWIND"
            } else {
                ""
            },
            if o.lifted_code { " | RL_FN_LIFTED" } else { "" }
        );
        entries.push((
            o.entry,
            format!(
                "    {{ UINT64_C({:#x}), 0u, {fl}, {} }},",
                o.entry, o.host_fn
            ),
        ));
    }
    entries.sort();
    t.push_str("static const rl_fn_entry fns[] = {\n");
    for (_, e) in &entries {
        t.push_str(e);
        t.push('\n');
    }
    if entries.is_empty() {
        t.push_str("    { 0, 0, 0, 0 },\n");
    }
    t.push_str("};\n");
    if !pad_entries.is_empty() {
        t.push_str("static const rl_fn_entry pads[] = {\n");
        for e in &pad_entries {
            t.push_str(e);
            t.push('\n');
        }
        t.push_str("};\n");
    }
    t.push_str("static const rl_fn_map *const maps[] = {");
    for (m, shard) in maps {
        let _ = write!(t, " &{m},");
        if opts.parts {
            let _ = write!(
                t,
                "\n#ifdef {}\n &{m}_p1,\n#endif\n",
                shard_part_macro(shard)
            );
        }
    }
    if maps.is_empty() {
        t.push_str(" 0");
    }
    let _ = write!(
        t,
        " }};\nconst rl_unit {sym};\nconst rl_unit {sym} = {{\n    RL_ABI_VERSION,\n    sizeof(rl_ctx),\n    {{ {} }},\n    {}u,\n    0,\n    fns,\n    0,\n    0,\n    {},\n    {},\n    maps,\n    {},\n    {},\n}};\n",
        opts.image_id
            .iter()
            .map(|b| format!("{b:#04x}"))
            .collect::<Vec<_>>()
            .join(", "),
        entries.len(),
        relift_guest::c_string(&opts.unit_name),
        if opts.parts && !maps.is_empty() {
            "(uint32_t)(sizeof maps / sizeof maps[0])".to_string()
        } else {
            format!("{}u", maps.len())
        },
        if opts.write_marks {
            "RL_UNIT_WRITE_MARKS"
        } else {
            "0"
        },
        if pad_entries.is_empty() {
            "0u,\n    0".to_string()
        } else {
            format!("{}u,\n    pads", pad_entries.len())
        },
        sym = opts.unit_symbol
    );
    t
}

#[cfg(test)]
mod tests;
