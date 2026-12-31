//! The guest contract and vocabulary: the traits a guest implements and the ids
//! every stage shares.

pub mod blob;
pub mod toy;

#[must_use]
pub fn c_string(s: &str) -> String {
    use std::fmt::Write as _;
    let mut out = String::from('"');
    for byte in s.bytes() {
        match byte {
            b'"' | b'\\' => {
                out.push('\\');
                out.push(char::from(byte));
            }
            b' '..=b'~' if byte != b'?' => out.push(char::from(byte)),
            _ => {
                let _ = write!(out, "\\{byte:03o}");
            }
        }
    }
    out.push('"');
    out
}

/// How a handheld guest's program enters, and where a bare save name
/// lives.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// `main`, with `save` a path.
    Main,
    /// `SDL_main` in the shared library of an Android app, with `save` a
    /// file name in the app's files directory.
    Android,
    /// `rl_ios_main`, which the iOS glue's `main` runs once the app has
    /// launched, with `save` a file name in the app's Documents.
    Ios,
}

use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

/// How a guest turns its own symbol names into host names.
///
/// The symbol scheme belongs to the guest (Itanium remangling for the Switch,
/// another scheme or none for a later guest), so the core only sees this
/// trait and never a demangler.
pub trait Naming {
    /// The host identifier for `symbol` in `module`, or `None` when the guest
    /// cannot name it and the caller falls back to an address-based name.
    fn host_name(&self, module: &str, symbol: &str) -> Option<String>;
}

/// The C local of a lifted function that holds the budget of its clock
/// ([`Frontend::clock`]) between runtime calls.
pub const BUDGET: &str = "budget";

/// Why a frontend could not lift the code at an address.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LiftFailure {
    /// The raw instruction unit, as the frontend reads it (at most 8 bytes).
    pub insn: u64,
    /// What went wrong, for reports.
    pub message: String,
}

/// An intrinsic a frontend's blocks may call ([`Frontend::intrinsic_list`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IntrinsicSig {
    /// Its name.
    pub name: &'static str,
    /// How many arguments it takes.
    pub args: usize,
    /// Whether it gives a result.
    pub result: bool,
}

/// An optional per-instruction work clock for a device run by the guest layer.
#[derive(Clone, Copy, Debug)]
pub struct WorkClock {
    /// A C predicate on the current lifted context, tested at piece entries and call returns.
    pub active: &'static str,
    /// The void retirement intrinsic to omit on the dormant path.
    pub retire: &'static str,
    /// A guard that retires an instruction even when it rejects its effects.
    pub skipped: u32,
    /// The C void expression to run on that guard's armed path.
    pub skipped_retire: &'static str,
}

/// Where a register slot lives in the lifted-code context.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Home {
    /// A context field: a C lvalue through `c`, such as `c->x[3]`.
    Field(String),
    /// A condition flag: one bit of a packed context word. The plain build
    /// keeps flags in locals only; the flags-stored build packs them there at
    /// every boundary.
    Flag {
        /// The C lvalue of the packed word, such as `c->f`.
        word: String,
        /// The bit of the flag in that word.
        bit: u32,
    },
}

/// Checked host frames for a CPU whose stack can be rewritten by guest code.
/// All three functions take the stored context first and return RL_OK or
/// RL_PENDING. No guest address doubles as a pending-result sentinel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StackCalls {
    /// Open a frame for the call to `target`, or redirect to that target.
    pub enter: &'static str,
    /// Close a frame given the callee result and expected return address,
    /// including on pending exits.
    pub leave: &'static str,
    /// Publish the guest return target, or redirect if no frame remains.
    pub returned: &'static str,
}

/// The return check of a CPU with a link register ([`Frontend::return_link`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ReturnLink {
    /// The runtime function a call site calls when its callee returned
    /// anything but the call's return address, as
    /// `uint64_t f(rl_ctx *c, uint64_t to, uint64_t pc)` with the context
    /// stored, where `to` is what the callee returned and `pc` the call's
    /// address; it returns `RL_PENDING`.
    pub elsewhere: &'static str,
    /// For trampoline mode (docs/abi.md section 5.5): a C condition over `c`
    /// that holds when the host stack is past the depth the innermost host
    /// entry allows. With one, a call in trampoline mode is a host call
    /// with the return check, and a C function that makes one first leaves
    /// through `elsewhere(c, c->pc, c->pc)` when the condition holds, so the
    /// host entry continues at the same address on a shallow stack. `None`
    /// keeps every call a tail call.
    pub host_deep: Option<&'static str>,
}

/// How the WebAssembly emitter (`relift-emit-wasm`) carries an intrinsic;
/// the counterpart of the C that [`Frontend::intrinsic`] gives.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WasmIntrinsic {
    /// A runtime entry imported as `intrinsic.<name>`, which takes the
    /// context and memory base before the operands.
    Import,
    /// No effect; only for intrinsics without a result.
    Nop,
    /// The constant, for intrinsics with a result and no effect.
    Const(u128),
    /// Zeroes the naturally aligned block of this many bytes (a power of
    /// two and a multiple of 8) that holds the one address operand.
    ZeroBlock(u32),
}

/// A CPU frontend: decoding and lifting, plus the facts the C emitter needs
/// about the CPU's half of the runtime ABI.
pub trait Frontend {
    /// C expression for a runtime load bias, if PCs in this module are
    /// offsets. Used for clocked, return-link code with entry ranges. IR
    /// values (including the link register) must use guest addresses.
    fn code_base(&self) -> Option<&str> {
        None
    }

    /// The code granule in bytes: the size and alignment of the smallest
    /// instruction.
    fn granule(&self) -> u64;

    /// The register file of every lifted block.
    fn regs(&self) -> RegFile;

    fn plausible_entry(&self, _module: &Module, _addr: u64) -> bool {
        true
    }

    /// Other addresses of the instruction that falls into `next` than
    /// `next` minus the granule: a guest that lifts an instruction once
    /// per state it can be reached in (the R3000A's load delay twins) keeps
    /// the variants elsewhere. Jump table discovery walks back over them.
    fn fallthrough_sources(&self, _next: u64) -> Vec<u64> {
        Vec::new()
    }

    /// The module address a load at `addr` reads, for analysis that runs
    /// lifted loads over the module's bytes: a guest whose lifted code
    /// reduces an address to a physical one (the R3000A's KSEG0 and KSEG1
    /// alias RAM) maps it back to where the module is based.
    fn analysis_address(&self, addr: u64, _base: u64) -> u64 {
        addr
    }

    /// The width of an effective address in bits: 64 unless the CPU forms
    /// addresses from part of a wider register (a 32-bit PowerPC, or a
    /// 64-bit one running with MSR[SF] = 0, keeps addresses in the low word
    /// of 64-bit registers). Stack tracking in the analysis uses it.
    fn address_bits(&self) -> u32 {
        64
    }

    /// The stack pointer, which the landing-pad check compares with the
    /// unwind target's (`c->pend.sp`); `None` for a CPU without one.
    fn stack_pointer(&self) -> Option<Reg>;

    /// The link register, which holds the return address at a function's
    /// entry; `None` for a CPU that pushes it. Return-address escape analysis
    /// (`relift_analyze::escape`) reads it.
    fn link_register(&self) -> Option<Reg> {
        None
    }

    /// A leading exit guard that must succeed before instruction hooks run.
    /// With Some, omit hooks on failed lifts and on entries missing the guard.
    /// The guard prefix must not depend on registers the hook may change.
    /// Other frontends run hooks before the entire instruction as usual.
    fn hook_guard(&self) -> Option<u32> {
        None
    }

    /// The return a hook requests at a function's entry. The default reads
    /// the link register; a stack-based CPU must supply its own return block.
    fn entry_return(&self, at: &Block) -> Option<Block> {
        let lr = self.link_register()?;
        let mut b = relift_ir::Builder::new(at.regs, at.addr_width, at.pc);
        let target = b.get(lr);
        Some(b.finish(
            at.len,
            relift_ir::Exit {
                next: relift_ir::Next::Dynamic(target),
                flow: relift_ir::Flow::Return,
            },
        ))
    }

    /// The host function the dispatch table holds at every landing pad, which
    /// is not a function entry: a computed jump to a pad (an unwinder's
    /// install step) must unwind the host stack to the frame that owns it.
    /// `None` when the guest has no landing pads.
    fn pad_resume(&self) -> Option<&'static str> {
        None
    }

    /// The registers the CPU's calling convention keeps across a call, which
    /// analysis may assume unchanged after one.
    fn preserved(&self) -> Vec<Reg>;

    /// The registers that only record where the CPU was (x87's last
    /// instruction and operand pointers and opcode): every instruction of a
    /// kind writes its own address there, and no program branches to it.
    /// Analysis never takes a value of one of them for a code address, nor
    /// a store of it (FNSTENV, FXSAVE). Empty by default.
    fn bookkeeping(&self) -> Vec<Reg> {
        Vec::new()
    }

    /// Whether a call pushes its return address on the stack (x86) instead
    /// of setting a link register: a function's return address is then the
    /// word at its entry stack pointer. Escape analysis reads it there.
    fn return_on_stack(&self) -> bool {
        false
    }

    /// The registers a caller may keep in its C locals across a direct
    /// call to a lifted function the emitter proves returns them with
    /// their entry values (`docs/abi.md` section 5.3). Empty by default.
    /// A frontend that names registers here promises that its
    /// [`Frontend::undefined`] call never returns `RL_OK` and that a
    /// guard's slow path writes no register its block does not write.
    fn callee_saved(&self) -> Vec<Reg> {
        Vec::new()
    }

    /// Lifts the instruction at `pc`, whose bytes start `bytes`.
    ///
    /// # Errors
    ///
    /// The bytes are not an instruction the frontend can lift.
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure>;

    fn lift_in_module(&self, module: &Module, pc: u64) -> Result<Block, LiftFailure> {
        self.lift(module.bytes_at(pc).unwrap_or(&[]), pc)
    }

    /// The runtime headers lifted C includes, such as `relift/arm64/abi.h`.
    fn abi_headers(&self) -> &'static [&'static str];

    /// A custom C function opening (through the opening brace and local
    /// declarations) and closing, for a frontend with a private call ABI.
    /// Split pieces must retain the normal tail-call signature.
    fn function_frame(
        &self,
        _entry: u64,
        _name: &str,
        _piece: Option<usize>,
    ) -> Option<(String, String)> {
        None
    }

    /// Whether `reg` can be read after the function that starts at `entry`
    /// returns. A frontend whose frames are private to the function says no
    /// for the registers its caller never looks at, and the return skips
    /// their stores.
    fn live_after_return(&self, _entry: u64, _reg: Reg) -> bool {
        true
    }

    /// Statements for a known call in a private ABI. The caller has saved
    /// dirty registers to their homes. Assign `rc` and update result homes.
    fn call_statement(&self, _target: u64) -> Option<String> {
        None
    }

    /// Where `reg` lives in the context.
    fn home(&self, reg: Reg) -> Home;

    /// The C for intrinsic `name` applied to the C expressions `args`: an
    /// expression for intrinsics with a result, a statement without the
    /// trailing semicolon otherwise. `None` for an intrinsic it does not
    /// know.
    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String>;

    /// Optional predicate (no effects on failure) and equivalent C update for
    /// a straight-line instruction. The emitter retains the IR as fallback and
    /// supplies the tick and sync. Only use registers live in the supplied IR.
    fn guarded_body(
        &self,
        _b: &Block,
        _raw: u64,
        _local: fn(Reg) -> String,
    ) -> Option<(String, String)> {
        None
    }

    /// How the WebAssembly emitter carries intrinsic `name`; `None` for an
    /// intrinsic it does not know, which the emitter reports as an error.
    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        let _ = name;
        None
    }

    /// An `int` C expression that enters the runtime for trap `code` (the
    /// guest's system call); a call boundary that may return `RL_PENDING`.
    fn trap(&self, code: u32) -> String;

    /// Whether trap `code` is the compiler's unreachable marker: a
    /// breakpoint or undefined instruction compilers place after a call
    /// that never returns (x86 `int3` and `ud2`, Arm `brk`). Discovery's
    /// dataflow then carries no facts from such a call to its return point;
    /// the code there is still discovered, lifted and resumable. Never a
    /// system call.
    fn unreachable_trap(&self, code: u32) -> bool {
        let _ = code;
        false
    }

    /// Whether the instruction the frontend refused with `failure` is the
    /// architecture's permanently undefined instruction (Arm `udf`), the
    /// same marker as [`Frontend::unreachable_trap`].
    fn unreachable_insn(&self, failure: &LiftFailure) -> bool {
        let _ = failure;
        false
    }

    /// The raw instruction unit at `bytes` when it lifts to the
    /// architecture's undefined-instruction trap (an encoding the
    /// architecture leaves unallocated or permanently undefined, which
    /// hardware raises as an exception); `None` for any other.
    fn undefined_word(&self, bytes: &[u8]) -> Option<u64> {
        let _ = bytes;
        None
    }

    /// An `int` C expression that reports the unliftable instruction `insn`
    /// at `pc` and returns `RL_PENDING`.
    fn undefined(&self, pc: u64, insn: u64) -> String;

    /// The C expression of the exclusive monitor the `rl_ldx` family takes.
    fn monitor(&self) -> &'static str;

    /// The C expression for floating-point operation `op` from operands of
    /// width `from` to a result of width `to`, over the C expressions
    /// `args`, with the guest's own rounding, NaN and saturation rules;
    /// `reg` names the C local of a register in [`Frontend::fp_state`].
    /// `None` leaves the operation to the emitter's generic form, which only
    /// exists for sign operations ([`FpOp::Neg`], [`FpOp::Abs`]).
    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String>;

    /// The C expression for cipher step `op` on the C expression `arg`, or
    /// `None` when the runtime has none (the emitter then refuses the
    /// block).
    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        let _ = (op, arg);
        None
    }

    /// The C expression for [`relift_ir::Op::Pac`] on the C expressions of
    /// its data, modifier and key halves, or `None` when the runtime has
    /// none (the emitter then refuses the block).
    fn pac(&self, args: [&str; 4]) -> Option<String> {
        let _ = args;
        None
    }

    /// The C lvalue of the guest cycle clock, an `rl_time` (docs/abi.md
    /// section 13), such as `c->time`; `None` for a CPU without one, whose
    /// blocks hold no tick, I/O access or sync point (the emitter reports
    /// each as an error).
    fn clock(&self) -> Option<&'static str> {
        None
    }

    /// A device work clock separate from the CPU cycle and preemption clocks.
    fn work_clock(&self) -> Option<WorkClock> {
        None
    }

    /// The value of intrinsic `name` on `args` for analysis, which runs
    /// lifted blocks in the `relift-ir` interpreter on one thread with no
    /// runtime: `Some` for an intrinsic that has no effect such a run can
    /// see (an event hint, cache maintenance, a branch-target check that
    /// only decides whether the landing faults), `None` for every other.
    fn analysis_intrinsic(&self, name: &'static str, args: &[u128]) -> Option<u128> {
        let _ = (name, args);
        None
    }

    /// Whether intrinsic `name` charges the clock through the function's
    /// budget local ([`BUDGET`]) itself and stores and reloads it around
    /// any runtime call of its own, so the emitter neither stores nor
    /// reloads the budget around it.
    fn clocked_intrinsic(&self, name: &str) -> bool {
        let _ = name;
        false
    }

    /// Whether `name` is a statement that can be specialized in a straight run.
    fn run_intrinsic(&self, _name: &str) -> bool {
        false
    }

    /// A side-effect-free C selector for two specializations of a straight
    /// run, returning 0 or 1, or another integer to use the ordinary code.
    /// Only the last block may sync or leave the run. No hook, call or
    /// intrinsic other than a run intrinsic may intervene. `local` names a
    /// register read at entry. None disables specialization.
    fn run_guard(&self, _run: &[&Block], _local: fn(Reg) -> String) -> Option<String> {
        None
    }

    /// Replacement C statement for a run intrinsic in `block`, given the
    /// selector and whether execution came from the preceding block in
    /// this very copy. None keeps the ordinary statement.
    fn run_statement(&self, _block: &Block, _mode: bool, _continued: bool) -> Option<String> {
        None
    }

    /// The locals that [`Frontend::clocked_intrinsic`] expressions keep
    /// beside the budget, as their C declarations with initial values and
    /// the statements that reset them: the function declares them with the
    /// budget and resets them wherever it reloads the budget from the
    /// context, after any runtime call. `None` when there are none.
    fn clock_locals(&self) -> Option<(&'static str, &'static str)> {
        None
    }

    /// The C lvalue of the preemption clock, an `rl_time` whose budget
    /// another host thread ends to preempt the guest thread (docs/abi.md
    /// section 14.1), such as `c->time`; the emitter then checks it at the
    /// jumps back of loops that call, hold another loop or wait on memory, at computed
    /// jumps and at recursive calls. `None` for a CPU whose threads are not
    /// preempted.
    fn preempt_clock(&self) -> Option<&'static str> {
        None
    }

    /// The runtime function a preemption check with resume ends in (the
    /// context stored, `c->pc` the entry to go on at): the CPU layer's
    /// `rl_<cpu>_preempt_resume`.
    fn preempt_resume_fn(&self) -> &'static str {
        "rl_arm64_preempt_resume"
    }

    /// How lifted returns check their target (docs/abi.md section 5.4):
    /// a lifted function returns the guest address its return goes to, and
    /// a call site goes on only when that is the call's return address;
    /// anything else continues at the target through the runtime. `None`
    /// returns `RL_OK` to the host caller whatever the target.
    fn return_link(&self) -> Option<ReturnLink> {
        None
    }

    /// Optional bounded host calls with checked stack returns, in place of
    /// a link register. The guest must be able to resume at each target.
    fn stack_calls(&self) -> Option<StackCalls> {
        None
    }

    fn call_pending(&self) -> Option<&'static str> {
        None
    }

    /// The C functions a device read and a device write call, with the
    /// signatures of `rl_io_read` and `rl_io_write` (docs/abi.md section
    /// 13), which are the default. A CPU layer that drives its devices
    /// itself names its own.
    fn io_calls(&self) -> (&'static str, &'static str) {
        ("rl_io_read", "rl_io_write")
    }

    /// Whether guest RAM holds the guest's big-endian data as host-order
    /// 32-bit words, the layout N64 emulators and parallel-rdp give RDRAM:
    /// a byte at its address XOR 3, a halfword at its address XOR 2, a
    /// doubleword as its two words in address order. A big-endian access of
    /// 2, 4 or 8 bytes is then naturally aligned and needs no byte swap; one
    /// of another size goes byte by byte. Device accesses keep the guest's
    /// addresses and byte order.
    fn ram_words(&self) -> bool {
        false
    }

    /// The `int` C call of the sync point of `b`, whose exit goes to the
    /// guest address `next` (a C expression); `None` keeps
    /// `rl_sync(c, mem, next)`. The call returns `RL_OK` or `RL_PENDING`
    /// like `rl_sync`.
    fn sync_call(&self, b: &Block, next: &str) -> Option<String> {
        let _ = (b, next);
        None
    }

    /// Whether every sync point finds its budget spent, so the sync call
    /// is made with no test of the budget: a guest whose runtime opens each
    /// instruction with a budget of zero and syncs after it.
    fn sync_always(&self) -> bool {
        false
    }

    /// The registers [`Frontend::fp`] expressions read or write (the FP
    /// control and status registers).
    fn fp_state(&self) -> Vec<Reg>;

    /// The register whose being nonzero is exactly the condition of guards
    /// with slow-path `code`, so the emitter may test it once per function
    /// entry, call return and write instead of per instruction; `None` keeps
    /// the guard's own condition.
    fn guard_state(&self, code: u32) -> Option<Reg>;

    /// The `int` C expression that is the hoisted guard condition of
    /// [`Frontend::guard_state`] register `r`, whose value is the C
    /// expression `value`: nonzero by default. A frontend may let the build
    /// decide the test with a macro.
    fn guard_flag(&self, r: Reg, value: &str) -> String {
        let _ = r;
        format!("{value} != 0")
    }

    /// An `int` C expression that runs the instruction `insn` at `pc` on the
    /// runtime's slow path `code`, with the context fully stored, and
    /// returns `RL_PENDING` when it could not; `None` when the frontend has
    /// no such path (the emitter then reports the instruction as undefined).
    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String>;

    /// A uniform C handler `(ctx, mem, code, pc)` for all shared guards.
    fn indexed_guard_handler(&self) -> Option<&'static str> {
        None
    }

    /// An `rl_fn` C expression for guards with slow-path `code` that leave
    /// the function instead: with the context fully stored, the lifted
    /// function tail-calls the function it gives, which runs the guest from
    /// the instruction `insn` at `pc` on in the same host frame. `None`
    /// keeps [`Frontend::guard_slow`].
    fn guard_exit(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        let _ = (code, pc, insn);
        None
    }

    /// For a terminal fault whose slow path returns the function result
    /// directly, how many leading registers are observable on that exit.
    /// The remaining registers belong only to the abandoned frame.
    fn terminal_guard_registers(&self, _code: u32) -> Option<usize> {
        None
    }

    /// Whether the slow path of guards with `code` never goes on to the
    /// next instruction (a fault that ends the run of the guest there or
    /// moves it elsewhere). The emitter's range cut (`relift_emit` module
    /// `ranges`) keeps a run of instructions together only across guards
    /// like that.
    fn guard_ends(&self, code: u32) -> bool {
        let _ = code;
        false
    }

    /// For the guard `b.insts[at]`, when its condition is "address `a` is
    /// outside the set its code allows" for a set that holds every address
    /// of an interval once it holds both ends (an interval of less than
    /// 2^40 bytes): the value `a`. The emitter may then test a whole run's
    /// addresses of one base register at once ([`Frontend::range_guard`]).
    /// `None` by default.
    fn guard_addr(&self, b: &Block, at: usize) -> Option<relift_ir::Value> {
        let _ = (b, at);
        None
    }

    /// The one-bit condition, built in `b`, that guards with `code` would
    /// fail for `lo` or for `hi` (both of the block's address width): one
    /// test for every address of the interval from `lo` to `hi`, wrapping.
    /// `None` when the code has no such test.
    fn range_guard(
        &self,
        code: u32,
        b: &mut relift_ir::Builder,
        lo: relift_ir::Value,
        hi: relift_ir::Value,
    ) -> Option<relift_ir::Value> {
        let _ = (code, b, lo, hi);
        None
    }

    /// Every intrinsic the frontend's blocks may call. Code written at run
    /// time (`relift-rtcode`) evaluates an intrinsic through the C
    /// [`Frontend::intrinsic`] gives for it, in a function the build
    /// generates per intrinsic listed here; a block that calls one not
    /// listed, or with another number of arguments, stops there. Empty by
    /// default.
    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        &[]
    }

    /// For an intrinsic that writes guest memory, the argument that holds
    /// the address and the bytes from there whose first and last byte lie
    /// in the pages it writes, for its write marks
    /// (`relift_emit::Options::write_marks`). `None`, the default, for one
    /// that writes no guest memory.
    fn intrinsic_store(&self, _name: &str) -> Option<(usize, u32)> {
        None
    }
}

/// What a module section holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SectionKind {
    /// Executable code.
    Code,
    /// Read-only data.
    ReadOnly,
    /// Read-only bytes at a packed image offset. These sections follow the dense sections in packing order.
    PackedReadOnly(usize),
    /// Initial writable data at a packed image offset, not an immutable table source.
    PackedData(usize),
    /// Writable data; the part past the image is zero-filled.
    Data,
}

/// One section of a loaded module.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Section {
    /// The guest address.
    pub addr: u64,
    /// The size in bytes.
    pub size: u64,
    /// What it holds.
    pub kind: SectionKind,
}

/// Why an address is a function entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum RootKind {
    /// The module's entry point.
    Entry,
    /// A defined function symbol.
    Symbol,
    /// The start of an unwind-table entry (an `.eh_frame` FDE).
    Unwind,
    /// A code address stored in data by a relocation.
    Pointer,
    /// A code address a dev run reached that analysis had not found (a
    /// hot-load hint).
    Hint,
    /// A code address a language runtime's function table names: a Go function entry or the
    /// address its recovery resumes at, which only the runtime's computed jump reaches.
    Table,
    /// An address computed from table data that a dynamic jump may reach.
    /// This neither bounds the index nor splits code that falls through it.
    Computed,
}

/// A function entry the guest knows before analysis.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Root {
    /// The guest address.
    pub addr: u64,
    /// Why it is an entry.
    pub kind: RootKind,
    /// The symbol name, when there is one.
    pub name: Option<String>,
}

/// A landing pad of an unwind table: where the unwinder resumes a function
/// when an exception passes through a call.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Pad {
    /// The first address of the call-site range the pad serves.
    pub site: u64,
    /// The length of the call-site range in bytes.
    pub len: u64,
    /// The landing pad.
    pub addr: u64,
}

/// Immutable loader view alongside the analysis module. Format-specific
/// relocation and ordering have already been resolved by the guest.
#[derive(Debug)]
pub struct ModulePlan {
    /// Final addresses, bytes and access rights. Holes are inaccessible.
    pub mappings: Vec<Mapping>,
    /// Per-thread initialized data, including padding relative to the thread pointer.
    pub tls: Vec<u8>,
    /// Offsets of 64-bit words in `tls` that hold thread-pointer-relative
    /// addresses, made absolute when a thread's copy is placed.
    pub tp_relative: Vec<u32>,
    /// A Windows-style entry called with each attach and detach reason after
    /// the `init` callbacks; its zero result refuses a process attach.
    pub entry: Option<u64>,
    /// Imports bound to services the runtime provides, by service name.
    pub provided: Vec<String>,
    /// Guest entry addresses in invocation order.
    pub init: Vec<u64>,
    /// Guest cleanup addresses in invocation order.
    pub fini: Vec<u64>,
    /// Public function names and guest addresses, before signature selection.
    pub exports: std::collections::BTreeMap<String, u64>,
}

/// The file-backed prefix is followed by zeroes up to the end of the range.
#[derive(Debug)]
pub struct Mapping {
    /// Half-open guest addresses.
    pub range: std::ops::Range<u64>,
    /// Relocated file data.
    pub bytes: Vec<u8>,
    /// Whether guest writes are allowed after initialization of the mapping.
    pub writable: bool,
    /// Whether the loader may register guest code here.
    pub executable: bool,
}

/// One guest module as analysis sees it: its bytes at their load address,
/// its sections, and the entries the guest's formats name.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Module {
    /// The module name.
    pub name: String,
    /// The load address of `image[0]`.
    pub base: u64,
    /// The loaded bytes from `base` (without zero-filled data).
    pub image: Vec<u8>,
    /// The sections.
    pub sections: Vec<Section>,
    /// The known entries.
    pub roots: Vec<Root>,
    /// The landing pads of the unwind tables, by call-site address.
    pub pads: Vec<Pad>,
    /// The register values the guest sets at function entries.
    pub entry_regs: EntryRegs,
}

/// Register values a guest's loader or calling convention guarantees when a
/// function of the module starts, such as a base register every function
/// reads its constants through. The convention dedicates the register to
/// the value: it holds it again after every call or trap returns (a
/// PowerPC TOC pointer, which local calls keep and calls through a stub
/// restore). Analysis takes them as constants at the entry and after each
/// call; code that writes the register before reading it is unaffected.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct EntryRegs {
    /// The values at the entry of every function, as `(register, value)`.
    pub all: Vec<(Reg, u64)>,
    /// The values at the entries named here, in place of `all`.
    pub by_entry: std::collections::BTreeMap<u64, Vec<(Reg, u64)>>,
}

impl EntryRegs {
    /// The values at the entry of the function at `entry`.
    pub fn at(&self, entry: u64) -> &[(Reg, u64)] {
        self.by_entry.get(&entry).unwrap_or(&self.all)
    }
}

impl Module {
    /// The bytes from `addr` to the end of its contiguous mapping.
    pub fn bytes_at(&self, addr: u64) -> Option<&[u8]> {
        let mut dense_end = self.image.len();
        for s in self.sections.iter().rev() {
            let (SectionKind::PackedReadOnly(start) | SectionKind::PackedData(start)) = s.kind
            else {
                break;
            };
            dense_end = start;
            if let Some(delta) = addr.checked_sub(s.addr).filter(|&d| d < s.size) {
                let end = start.checked_add(usize::try_from(s.size).ok()?)?;
                let at = start.checked_add(usize::try_from(delta).ok()?)?;
                return self.image.get(at..end);
            }
        }
        let off = usize::try_from(addr.checked_sub(self.base)?).ok()?;
        if off == dense_end && dense_end < self.image.len() {
            return None;
        }
        self.image.get(off..dense_end)
    }

    /// Up to eight bytes at `pc`, first byte most significant, padded on
    /// the right with zeroes. An unmapped address gives zero.
    #[must_use]
    pub fn instruction_prefix(&self, pc: u64) -> u64 {
        self.bytes_at(pc).map_or(0, |b| {
            let mut w = [0u8; 8];
            let n = b.len().min(8);
            w[..n].copy_from_slice(&b[..n]);
            u64::from_be_bytes(w)
        })
    }

    /// Whether `addr` lies in a code section.
    pub fn is_code(&self, addr: u64) -> bool {
        self.sections
            .iter()
            .any(|s| s.kind == SectionKind::Code && addr >= s.addr && addr - s.addr < s.size)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn module_bytes_and_code_ranges() {
        let m = Module {
            name: "m".into(),
            base: 0x1000,
            image: vec![1, 2, 3, 4, 5, 6, 7, 8],
            sections: vec![Section {
                addr: 0x1000,
                size: 4,
                kind: SectionKind::Code,
            }],
            roots: Vec::new(),
            pads: Vec::new(),
            entry_regs: EntryRegs::default(),
        };
        assert_eq!(m.bytes_at(0x1006), Some(&[7u8, 8][..]));
        assert_eq!(m.bytes_at(0xfff), None);
        assert!(m.is_code(0x1003));
        assert!(!m.is_code(0x1004));
    }
}
