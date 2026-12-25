use std::fmt;

use swf::error::AbcParseError;

/// Why an ABC or SWF file could not be read.
#[derive(Debug)]
pub enum ReadError {
    /// The ABC parser refused the file.
    Abc(AbcParseError),
    /// The SWF container could not be decompressed or parsed.
    Swf(String),
}

impl fmt::Display for ReadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ReadError::Abc(e) => write!(f, "ABC: {e}"),
            ReadError::Swf(e) => write!(f, "SWF: {e}"),
        }
    }
}

impl std::error::Error for ReadError {}

/// The constant pool or ABC table an out-of-range index points into.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Pool {
    /// `int` constants.
    Int,
    /// `uint` constants.
    Uint,
    /// `double` constants.
    Double,
    /// Strings.
    String,
    /// Namespaces.
    Namespace,
    /// Namespace sets.
    NamespaceSet,
    /// Multinames.
    Multiname,
    /// Method infos.
    Method,
    /// Classes.
    Class,
    /// The body's exception table.
    Exception,
}

/// A method body the verifier refuses, with the reason.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VerifyError {
    /// The method body index.
    pub body: usize,
    /// The reason.
    pub refusal: Refusal,
}

/// Why a method body is refused. `offset` is always the byte offset in the
/// body's code of the instruction at fault.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refusal {
    /// The body index is past the module's bodies.
    NoSuchBody,
    /// The body names a method info the module doesn't hold.
    NoSuchMethod {
        /// The method index.
        method: u32,
    },
    /// `num_locals` can't hold `this`, the parameters and the rest array.
    TooFewLocals {
        /// The body's `num_locals`.
        num_locals: u32,
        /// What the signature needs.
        needed: u64,
    },
    /// The body has no code.
    EmptyCode,
    /// `max_scope_depth` is below `init_scope_depth`.
    ScopeDepths {
        /// `init_scope_depth`.
        init: u32,
        /// `max_scope_depth`.
        max: u32,
    },
    /// A byte that is no AVM2 opcode.
    IllegalOpcode {
        /// Offset.
        offset: u32,
        /// The byte.
        opcode: u8,
    },
    /// An instruction's operands run past the end of the code.
    Truncated {
        /// Offset.
        offset: u32,
    },
    /// Control falls off the end of the code.
    FlowPastEnd {
        /// The offset execution would continue at.
        offset: u32,
    },
    /// A branch target outside the code.
    BranchOutOfRange {
        /// Offset of the branch.
        offset: u32,
        /// Where it goes.
        target: i64,
    },
    /// A branch or handler target inside another instruction.
    BranchIntoInstruction {
        /// Offset of the branch, or of the handler target for a handler.
        offset: u32,
        /// Where it goes.
        target: u32,
    },
    /// A backward branch to code not yet reached that is no `label`.
    BackwardBranchNotLabel {
        /// Offset of the branch.
        offset: u32,
        /// Where it goes.
        target: u32,
    },
    /// Two decoded instructions share bytes.
    Overlap {
        /// Offset of the later decoded instruction.
        offset: u32,
    },
    /// A local register index at or past `num_locals`.
    LocalOutOfRange {
        /// Offset.
        offset: u32,
        /// The register.
        index: u32,
        /// The body's `num_locals`.
        num_locals: u32,
    },
    /// `hasnext2` with the same object and index register.
    SameHasNextRegisters {
        /// Offset.
        offset: u32,
    },
    /// `callmethod`, which no verifier accepts in ABC input.
    CallMethod {
        /// Offset.
        offset: u32,
    },
    /// A constant-pool or table index that is 0 where 0 is not allowed, or
    /// past the end.
    BadIndex {
        /// Offset, or `u32::MAX` for an exception-table entry.
        offset: u32,
        /// Which pool.
        pool: Pool,
        /// The index.
        index: u32,
    },
    /// A multiname with run-time parts where only a static one is allowed
    /// (`getlex`, `finddef`, `coerce`, `astype`, `istype`, catch types).
    RuntimeName {
        /// Offset, or `u32::MAX` for an exception-table entry.
        offset: u32,
        /// The multiname index.
        index: u32,
    },
    /// A `TypeName` multiname with other than one parameter or a non-static
    /// base.
    BadTypeName {
        /// The multiname index.
        index: u32,
    },
    /// Slot index 0 in `getslot`, `setslot`, `getglobalslot` or
    /// `setglobalslot`.
    ZeroSlot {
        /// Offset.
        offset: u32,
    },
    /// `dxns` or `dxnslate` in a method without `SET_DXNS`.
    DxnsWithoutFlag {
        /// Offset.
        offset: u32,
    },
    /// `newactivation` in a method without `NEED_ACTIVATION`.
    ActivationWithoutFlag {
        /// Offset.
        offset: u32,
    },
    /// The instruction pops more than the stack holds.
    StackUnderflow {
        /// Offset.
        offset: u32,
        /// Stack height before it.
        height: u32,
        /// What it pops.
        pops: u64,
    },
    /// The stack grows past `max_stack`.
    StackOverflow {
        /// Offset; for a handler entry, the handler target.
        offset: u32,
        /// The height it would reach.
        height: u64,
        /// The body's `max_stack`.
        max: u32,
    },
    /// `popscope` on an empty local scope stack.
    ScopeUnderflow {
        /// Offset.
        offset: u32,
    },
    /// The scope stack grows past `max_scope_depth - init_scope_depth`.
    ScopeOverflow {
        /// Offset.
        offset: u32,
        /// The limit.
        max: u32,
    },
    /// `getscopeobject` past the local scope stack.
    ScopeIndex {
        /// Offset.
        offset: u32,
        /// The index.
        index: u8,
        /// The scope height.
        height: u32,
    },
    /// Two paths reach an instruction with different stack heights.
    StackMismatch {
        /// Offset of the instruction reached.
        offset: u32,
        /// The height recorded first.
        expected: u32,
        /// The other height.
        found: u32,
    },
    /// Two paths reach an instruction with different scope heights.
    ScopeMismatch {
        /// Offset of the instruction reached.
        offset: u32,
        /// The height recorded first.
        expected: u32,
        /// The other height.
        found: u32,
    },
    /// Two paths reach an instruction with a `with` scope and a plain scope
    /// at the same depth.
    ScopeKindMismatch {
        /// Offset of the instruction reached.
        offset: u32,
        /// The depth.
        depth: u32,
    },
    /// An exception-table entry with a bad range or target.
    BadHandler {
        /// The entry's index.
        handler: usize,
    },
}

impl fmt::Display for VerifyError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "method body {}: {:?}", self.body, self.refusal)
    }
}

impl std::error::Error for VerifyError {}
