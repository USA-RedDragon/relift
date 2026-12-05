use crate::{LaneOp, Permute, Reg};

/// The width of a value in bits, from 1 to 128.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Width(u8);

impl Width {
    /// One bit: conditions and flags.
    pub const W1: Width = Width(1);
    /// A byte.
    pub const W8: Width = Width(8);
    /// 16 bits.
    pub const W16: Width = Width(16);
    /// 32 bits.
    pub const W32: Width = Width(32);
    /// 64 bits.
    pub const W64: Width = Width(64);
    /// 128 bits, the widest value.
    pub const W128: Width = Width(128);

    /// A width of `bits` bits.
    ///
    /// # Panics
    ///
    /// Panics unless `1 <= bits <= 128`.
    pub const fn new(bits: u32) -> Width {
        assert!(bits >= 1 && bits <= 128, "width out of range");
        Width(bits as u8)
    }

    /// A width of `bits` bits, or `None` outside 1 to 128.
    pub const fn try_new(bits: u32) -> Option<Width> {
        if bits >= 1 && bits <= 128 {
            Some(Width(bits as u8))
        } else {
            None
        }
    }

    /// The number of bits.
    pub const fn bits(self) -> u32 {
        self.0 as u32
    }

    /// The all-ones value of this width.
    pub const fn mask(self) -> u128 {
        if self.0 == 128 {
            u128::MAX
        } else {
            (1u128 << self.0) - 1
        }
    }

    /// The number of whole bytes, or `None` when the width is not a multiple of 8.
    pub const fn bytes(self) -> Option<u32> {
        if self.0.is_multiple_of(8) {
            Some(self.0 as u32 / 8)
        } else {
            None
        }
    }
}

/// An SSA value: the result of the instruction at this index in its [`crate::Block`].
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Value(pub u32);

impl Value {
    /// The instruction index as a `usize`.
    pub fn index(self) -> usize {
        self.0 as usize
    }
}

/// One-operand integer operations. The result has the operand's width.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum UnOp {
    /// Bitwise complement.
    Not,
    /// Two's complement negation.
    Neg,
    /// Count of leading zero bits; the width for zero.
    Clz,
    /// Count of trailing zero bits; the width for zero.
    Ctz,
    /// Count of one bits.
    Popcount,
    /// Bit order reversed.
    BitReverse,
    /// Byte order reversed; the width must be a multiple of 8.
    ByteSwap,
}

/// Two-operand integer operations.
///
/// Arithmetic and bitwise operations take two operands of one width and give
/// that width, modulo 2^width. Shifts and rotates take an amount of any width,
/// read as unsigned, and give the first operand's width.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BinOp {
    /// Wrapping sum.
    Add,
    /// Wrapping difference.
    Sub,
    /// Low half of the product.
    Mul,
    /// Unsigned quotient, rounded toward zero; 0 when dividing by zero.
    UDiv,
    /// Signed quotient, rounded toward zero; 0 when dividing by zero and the
    /// minimum value for the minimum value divided by -1.
    SDiv,
    /// Unsigned remainder; the dividend when dividing by zero.
    URem,
    /// Signed remainder with the dividend's sign; the dividend when dividing
    /// by zero and 0 for the minimum value divided by -1.
    SRem,
    /// Bitwise and.
    And,
    /// Bitwise or.
    Or,
    /// Bitwise exclusive or.
    Xor,
    /// Left shift; 0 once the amount reaches the width.
    Shl,
    /// Logical right shift; 0 once the amount reaches the width.
    LShr,
    /// Arithmetic right shift; all sign bits once the amount reaches the width.
    AShr,
    /// Right rotate by the amount modulo the width.
    RotR,
}

/// Comparisons of two operands of one width, giving one bit.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CmpOp {
    /// Equal.
    Eq,
    /// Not equal.
    Ne,
    /// Unsigned less than.
    Ult,
    /// Unsigned less than or equal.
    Ule,
    /// Signed less than.
    Slt,
    /// Signed less than or equal.
    Sle,
}

/// How [`Op::Ext`] fills the new high bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ExtKind {
    /// With zeros.
    Zero,
    /// With copies of the sign bit.
    Sign,
}

/// The byte order of a memory access.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Endian {
    /// Least significant byte at the lowest address.
    Little,
    /// Most significant byte at the lowest address.
    Big,
}

/// The ordering of a memory access or fence, as in C11.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Order {
    /// No ordering beyond single-threaded program order.
    Plain,
    /// Later accesses are not observed before this one.
    Acquire,
    /// Earlier accesses are observed before this one.
    Release,
    /// Both acquire and release.
    AcqRel,
    /// Acquire and release, in one total order with every other `SeqCst` access.
    SeqCst,
    /// A load that later accesses are not observed before, with the weaker
    /// RCpc rule: it may be observed before an earlier `Release` store to a
    /// different address, which `Acquire` forbids. A host without a
    /// release-consistent-processor-consistent load lowers it as `Acquire`.
    /// As a store or fence it is `AcqRel`.
    AcquirePc,
}

/// A rounding direction for [`FpOp`] conversions to integral values.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum FpRound {
    /// To nearest, ties to even.
    TiesEven,
    /// To nearest, ties away from zero.
    TiesAway,
    /// Toward minus infinity.
    Floor,
    /// Toward plus infinity.
    Ceil,
    /// Toward zero.
    Zero,
}

/// Floating-point operations on IEEE 754 binary16, binary32 or binary64 bit
/// patterns.
///
/// Each is an IEEE primitive with one fixed meaning, so an emitter can map it
/// to a host instruction or a libm call: round to nearest even, subnormals
/// kept (no flush), no exception flags. A NaN result may be any NaN; the
/// conversions are exact about their edge cases instead: `ToSInt` and
/// `ToUInt` saturate and give 0 for a NaN (an emitter must not use a raw
/// x86 `cvttsd2si`, which gives the integer indefinite value).
///
/// Guest semantics are built by the frontend around these primitives, from
/// ordinary IR operations. For A64 (`cpus/arm64/src/lift/sail/rt.rs`) that is
/// NaN propagation and quieting, the default NaN, FMAX/FMIN/FMAXNM/FMINNM
/// with signed zeros, the FMA invalid case and FCVT NaN payloads.
///
/// The A64 templates are generated for FPCR zero (round to nearest, no FZ,
/// FZ16, DN, AH or AHP). Every block whose semantics assume that starts with
/// an [`Op::Guard`] on `FPCR != 0`, so with any other FPCR it leaves before
/// any effect for the runtime's slow path (`runtime/cpus/arm64/fp.c`); an
/// emitter may hoist that check to function entry and after each write of
/// FPCR. Exception flags are not values in the IR: a frontend that needs
/// them maps each operation to a host operation that raises the host's
/// sticky flags (the A64 frontend does so for programs that read FPSR, see
/// `docs/abi.md` section 10.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum FpOp {
    /// `a + b`.
    Add,
    /// `a - b`.
    Sub,
    /// `a * b`.
    Mul,
    /// `a / b`.
    Div,
    /// The square root of `a`.
    Sqrt,
    /// `a * b + c` with one rounding.
    MulAdd,
    /// `-a`, a sign flip.
    Neg,
    /// `|a|`, a sign clear.
    Abs,
    /// `a` rounded to an integral value in the same format; NaN stays NaN.
    RoundInt(FpRound),
    /// `a` rounded to a signed integer, saturating; NaN gives 0.
    ToSInt(FpRound),
    /// `a` rounded to an unsigned integer, saturating; NaN gives 0.
    ToUInt(FpRound),
    /// The signed integer `a`, rounded to nearest even.
    FromSInt,
    /// The unsigned integer `a`, rounded to nearest even.
    FromUInt,
    /// `a` in the other format, rounded to nearest even.
    Convert,
}

impl FpOp {
    /// Whether the operand width may differ from the result width.
    pub fn converts(self) -> bool {
        matches!(
            self,
            FpOp::ToSInt(_) | FpOp::ToUInt(_) | FpOp::FromSInt | FpOp::FromUInt | FpOp::Convert
        )
    }

    /// The number of operands.
    pub fn arity(self) -> usize {
        match self {
            FpOp::Sqrt
            | FpOp::Neg
            | FpOp::Abs
            | FpOp::RoundInt(_)
            | FpOp::ToSInt(_)
            | FpOp::ToUInt(_)
            | FpOp::FromSInt
            | FpOp::FromUInt
            | FpOp::Convert => 1,
            FpOp::Add | FpOp::Sub | FpOp::Mul | FpOp::Div => 2,
            FpOp::MulAdd => 3,
        }
    }
}

/// What an I/O access ([`Op::IoLoad`], [`Op::IoStore`]) is known to reach.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum IoKind {
    /// Memory or a device register, decided at run time by the guest's
    /// [`crate::IoMap`].
    Any,
    /// A device register: the access always goes to the device hook.
    Device,
}

/// The update of an [`Op::AtomicRmw`]: the new memory value from the old
/// one and the operand.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum AtomicOp {
    /// `old + v`.
    Add,
    /// `old & !v`.
    Clear,
    /// `old ^ v`.
    Xor,
    /// `old | v`.
    Or,
    /// The signed maximum.
    SMax,
    /// The signed minimum.
    SMin,
    /// The unsigned maximum.
    UMax,
    /// The unsigned minimum.
    UMin,
    /// `v`.
    Swap,
}

impl AtomicOp {
    /// The new value from `old` and `v`, both `w` bits.
    pub fn apply(self, old: u128, v: u128, w: Width) -> u128 {
        let s = |x: u128| -> i128 {
            let sh = 128 - w.bits();
            ((x << sh) as i128) >> sh
        };
        let r = match self {
            AtomicOp::Add => old.wrapping_add(v),
            AtomicOp::Clear => old & !v,
            AtomicOp::Xor => old ^ v,
            AtomicOp::Or => old | v,
            AtomicOp::SMax => {
                if s(old) >= s(v) {
                    old
                } else {
                    v
                }
            }
            AtomicOp::SMin => {
                if s(old) <= s(v) {
                    old
                } else {
                    v
                }
            }
            AtomicOp::UMax => old.max(v),
            AtomicOp::UMin => old.min(v),
            AtomicOp::Swap => v,
        };
        r & w.mask()
    }
}

/// Fixed table-driven steps of standard ciphers, kept whole so an emitter
/// can map each to a table or a host instruction instead of the gate-level
/// circuit the tables stand for. Each is pure, has one meaning and works on
/// 128 bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CryptoOp {
    /// AES `SubBytes` (FIPS-197 5.1.1) on each byte of a 128-bit value.
    AesSubBytes,
    /// AES `InvSubBytes` (FIPS-197 5.3.2) on each byte of a 128-bit value.
    AesInvSubBytes,
    /// AES `MixColumns` (FIPS-197 5.1.3) on a 128-bit state, column `c` in
    /// bytes `4c .. 4c + 4`, row 0 lowest.
    AesMixColumns,
    /// AES `InvMixColumns` (FIPS-197 5.3.3), same layout.
    AesInvMixColumns,
}

/// A 128-bit constant kept as two 64-bit halves, so that it does not raise
/// the alignment of [`Op`] to 16 bytes.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct Konst {
    lo: u64,
    hi: u64,
}

impl Konst {
    /// The constant `v`.
    pub const fn new(v: u128) -> Konst {
        Konst {
            lo: v as u64,
            hi: (v >> 64) as u64,
        }
    }

    /// The value.
    pub const fn get(self) -> u128 {
        ((self.hi as u128) << 64) | self.lo as u128
    }
}

impl From<u128> for Konst {
    fn from(v: u128) -> Konst {
        Konst::new(v)
    }
}

impl std::fmt::Debug for Konst {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        std::fmt::Debug::fmt(&self.get(), f)
    }
}

impl std::hash::Hash for Konst {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        self.get().hash(state);
    }
}

/// The operands of an [`Op::Fp`], held inline: at most three.
#[derive(Clone, Copy)]
pub struct FpArgs {
    len: u8,
    vals: [Value; 3],
}

impl FpArgs {
    /// The operands `args`.
    ///
    /// # Panics
    ///
    /// Panics if there are more than three.
    pub fn new(args: &[Value]) -> FpArgs {
        assert!(args.len() <= 3, "floating point takes at most 3 operands");
        let mut vals = [Value(0); 3];
        vals[..args.len()].copy_from_slice(args);
        FpArgs {
            len: args.len() as u8,
            vals,
        }
    }

    /// The operands as a slice.
    pub fn as_slice(&self) -> &[Value] {
        &self.vals[..usize::from(self.len)]
    }

    /// The operands, each replaced by `f` of it.
    pub fn map(&self, f: impl Fn(&Value) -> Value) -> FpArgs {
        let mut out = *self;
        for v in &mut out.vals[..usize::from(self.len)] {
            *v = f(v);
        }
        out
    }
}

impl std::ops::Deref for FpArgs {
    type Target = [Value];

    fn deref(&self) -> &[Value] {
        self.as_slice()
    }
}

impl<'a> IntoIterator for &'a FpArgs {
    type Item = &'a Value;
    type IntoIter = std::slice::Iter<'a, Value>;

    fn into_iter(self) -> Self::IntoIter {
        self.as_slice().iter()
    }
}

impl From<&[Value]> for FpArgs {
    fn from(args: &[Value]) -> FpArgs {
        FpArgs::new(args)
    }
}

impl<const N: usize> From<[Value; N]> for FpArgs {
    fn from(args: [Value; N]) -> FpArgs {
        FpArgs::new(&args)
    }
}

impl PartialEq for FpArgs {
    fn eq(&self, other: &FpArgs) -> bool {
        self.as_slice() == other.as_slice()
    }
}

impl Eq for FpArgs {}

impl std::fmt::Debug for FpArgs {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        std::fmt::Debug::fmt(self.as_slice(), f)
    }
}

impl std::hash::Hash for FpArgs {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        self.as_slice().hash(state);
    }
}

/// The operands of an [`Op::Lane`], held inline: at most three.
pub type LaneArgs = FpArgs;

/// A call of a named intrinsic, the payload of [`Op::Intrinsic`].
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Call {
    /// The intrinsic's name.
    pub name: &'static str,
    /// The arguments.
    pub args: Vec<Value>,
}

impl Call {
    /// Whether the intrinsic has no effect: the last segment of its name starts with `pure_`.
    pub fn is_pure(&self) -> bool {
        self.name
            .rsplit('.')
            .next()
            .is_some_and(|s| s.starts_with("pure_"))
    }
}

/// One IR operation. Operands are earlier [`Value`]s of the same block.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Op {
    /// A constant of the instruction's width.
    Const(Konst),
    /// The value a slot held when the block was entered.
    Get(Reg),
    /// Writes a slot. Writes take effect when the block exits, so a later
    /// `Get` of the same slot still reads the entry value.
    Set(Reg, Value),
    /// A one-operand operation.
    Un(UnOp, Value),
    /// A two-operand operation.
    Bin(BinOp, Value, Value),
    /// A comparison, giving one bit.
    Cmp(CmpOp, Value, Value),
    /// `if cond { a } else { b }`; `cond` is one bit.
    Select(Value, Value, Value),
    /// Widens to the instruction's width.
    Ext(ExtKind, Value),
    /// The instruction's width of bits starting at bit `lo`.
    Extract(Value, u8),
    /// `hi` above `lo`; the width is the sum.
    Concat(Value, Value),
    /// Reads the instruction's width (whole bytes) at `addr`.
    Load {
        /// The address, of the block's address width.
        addr: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// Writes `value` (whole bytes) at `addr`.
    Store {
        /// The address, of the block's address width.
        addr: Value,
        /// The value written.
        value: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// A load that also arms the exclusive monitor for its address and size.
    LoadExclusive {
        /// The address.
        addr: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// A store that happens only when the monitor is armed for exactly this
    /// address and size. Gives one bit, 1 when it stored. The monitor is
    /// cleared either way.
    StoreExclusive {
        /// The address.
        addr: Value,
        /// The value written.
        value: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// Clears the exclusive monitor.
    ClearExclusive,
    /// A memory fence.
    Fence(Order),
    /// A floating-point operation of the instruction's width (16, 32 or 64).
    Fp(FpOp, FpArgs),
    /// Leaves the block before it has any effect when `cond` (one bit) is 1:
    /// the block's assumption does not hold, and the runtime runs the
    /// instruction on its slow path, the one named by `code`. A guard comes
    /// before every operation with an effect, so leaving discards nothing.
    Guard(Value, u32),
    /// A call to a named intrinsic the frontend and runtime define, giving
    /// the instruction's width, or nothing when the instruction has none.
    /// An intrinsic whose name's last segment starts with `pure_`
    /// ([`Call::is_pure`]) only reads runtime state and gives a value: it has
    /// no effect, so a [`Op::Guard`] may use its result, and an unused one is dropped.
    Intrinsic(Box<Call>),
    /// Advances the guest clock by this many cycles, in the unit the CPU
    /// frontend defines (Game Boy: T-cycles). The clock moves at this
    /// position: an I/O access or sync point after it sees the time
    /// including it, one before it does not. A frontend gives each guest
    /// instruction its cost here and may split it around the instruction's
    /// I/O accesses so that each access happens at its own cycle. Guests
    /// without a clock never emit it. See docs/abi.md section 13.
    Tick(u32),
    /// Advances the guest clock by this many cycles when `cond` (one bit) is 1 and
    /// does nothing otherwise: the extra cost of a taken branch, or of one
    /// data-dependent step.
    TickIf(Value, u32),
    /// Reads the instruction's width (whole bytes) at `addr`, where a device
    /// register may live: an address the guest's [`crate::IoMap`] calls
    /// memory reads like [`Op::Load`] with plain ordering, any other goes to
    /// the device hook, which first brings the devices up to the current
    /// cycle. A device read may change device state, so it is never
    /// removed even when its value is unused.
    IoLoad {
        /// The address, of the block's address width.
        addr: Value,
        /// The byte order.
        endian: Endian,
        /// What the access is known to reach.
        kind: IoKind,
    },
    /// Writes `value` (whole bytes) at `addr`, where a device register may
    /// live; routed like [`Op::IoLoad`], with the map's write classes.
    IoStore {
        /// The address, of the block's address width.
        addr: Value,
        /// The value written.
        value: Value,
        /// The byte order.
        endian: Endian,
        /// What the access is known to reach.
        kind: IoKind,
    },
    /// Makes the block's exit a sync point: once the exit's register writes
    /// are committed and its target is known, the runtime may run the
    /// devices up to the current cycle and deliver an interrupt. A taken
    /// interrupt redirects control: execution continues at the handler
    /// entry the guest's interrupt logic gives, and the exit's target
    /// becomes the pc the handler returns to; the entry's guest-visible
    /// effects (a pushed return address, a cleared interrupt enable, the
    /// entry's cycles) are the guest runtime's. When no interrupt is taken
    /// the sync has no guest-visible effect besides device time. At most one
    /// per block, and it is the block's last instruction.
    Sync,
    /// A cipher step on a 128-bit value, giving 128 bits.
    Crypto(CryptoOp, Value),
    /// The 64-bit pointer authentication code of `data` under the 64-bit
    /// `modifier` and the key `key0:key1` (Arm `ComputePAC` with QARMA5,
    /// see [`crate::interp::eval_pac`]). Pure; all operands are 64 bits.
    Pac {
        /// The pointer or value signed.
        data: Value,
        /// The tweak.
        modifier: Value,
        /// The key's high half.
        key0: Value,
        /// The key's low half.
        key1: Value,
    },
    /// One single-copy-atomic read-modify-write of the instruction's width
    /// (whole bytes) at `addr`: memory becomes `op(old, value)`; gives `old`.
    AtomicRmw {
        /// The update.
        op: AtomicOp,
        /// The address.
        addr: Value,
        /// The operand.
        value: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// One single-copy-atomic compare-and-swap of the instruction's width:
    /// memory becomes `value` when it equals `expected`; gives the old
    /// value either way.
    CompareSwap {
        /// The address.
        addr: Value,
        /// The value compared.
        expected: Value,
        /// The value stored on a match.
        value: Value,
        /// The byte order.
        endian: Endian,
        /// The ordering.
        order: Order,
    },
    /// A per-lane operation on 128-bit values, see [`crate::lane`]. The
    /// operands are one to three values; no effect.
    Lane(LaneOp, LaneArgs),
    /// A constant byte permutation of one or two 128-bit values giving 128
    /// bits, see [`Permute`]. No effect.
    Permute(Box<Permute>),
}

impl Op {
    /// The constant `v`.
    pub const fn konst(v: u128) -> Op {
        Op::Const(Konst::new(v))
    }

    /// A call of intrinsic `name` with `args`.
    pub fn intrinsic(name: &'static str, args: Vec<Value>) -> Op {
        Op::Intrinsic(Box::new(Call { name, args }))
    }

    /// The operation with every operand `v` replaced by `r(v)`.
    pub fn map_values(&self, r: &dyn Fn(&Value) -> Value) -> Op {
        match self {
            Op::Const(c) => Op::Const(*c),
            Op::Get(g) => Op::Get(*g),
            Op::Set(g, v) => Op::Set(*g, r(v)),
            Op::Un(u, v) => Op::Un(*u, r(v)),
            Op::Bin(b, x, y) => Op::Bin(*b, r(x), r(y)),
            Op::Cmp(c, x, y) => Op::Cmp(*c, r(x), r(y)),
            Op::Select(c, x, y) => Op::Select(r(c), r(x), r(y)),
            Op::Ext(k, v) => Op::Ext(*k, r(v)),
            Op::Extract(v, lo) => Op::Extract(r(v), *lo),
            Op::Concat(h, l) => Op::Concat(r(h), r(l)),
            Op::Load {
                addr,
                endian,
                order,
            } => Op::Load {
                addr: r(addr),
                endian: *endian,
                order: *order,
            },
            Op::Store {
                addr,
                value,
                endian,
                order,
            } => Op::Store {
                addr: r(addr),
                value: r(value),
                endian: *endian,
                order: *order,
            },
            Op::LoadExclusive {
                addr,
                endian,
                order,
            } => Op::LoadExclusive {
                addr: r(addr),
                endian: *endian,
                order: *order,
            },
            Op::StoreExclusive {
                addr,
                value,
                endian,
                order,
            } => Op::StoreExclusive {
                addr: r(addr),
                value: r(value),
                endian: *endian,
                order: *order,
            },
            Op::ClearExclusive => Op::ClearExclusive,
            Op::Guard(v, code) => Op::Guard(r(v), *code),
            Op::Fence(o) => Op::Fence(*o),
            Op::Fp(f, args) => Op::Fp(*f, args.map(r)),
            Op::Intrinsic(call) => Op::intrinsic(call.name, call.args.iter().map(r).collect()),
            Op::Tick(n) => Op::Tick(*n),
            Op::Sync => Op::Sync,
            Op::TickIf(v, n) => Op::TickIf(r(v), *n),
            Op::IoLoad { addr, endian, kind } => Op::IoLoad {
                addr: r(addr),
                endian: *endian,
                kind: *kind,
            },
            Op::IoStore {
                addr,
                value,
                endian,
                kind,
            } => Op::IoStore {
                addr: r(addr),
                value: r(value),
                endian: *endian,
                kind: *kind,
            },
            Op::Crypto(c, v) => Op::Crypto(*c, r(v)),
            Op::Lane(l, args) => Op::Lane(*l, args.map(r)),
            Op::Permute(p) => Op::Permute(Box::new(Permute {
                pattern: p.pattern,
                a: r(&p.a),
                b: p.b.as_ref().map(r),
            })),
            Op::Pac {
                data,
                modifier,
                key0,
                key1,
            } => Op::Pac {
                data: r(data),
                modifier: r(modifier),
                key0: r(key0),
                key1: r(key1),
            },
            Op::AtomicRmw {
                op,
                addr,
                value,
                endian,
                order,
            } => Op::AtomicRmw {
                op: *op,
                addr: r(addr),
                value: r(value),
                endian: *endian,
                order: *order,
            },
            Op::CompareSwap {
                addr,
                expected,
                value,
                endian,
                order,
            } => Op::CompareSwap {
                addr: r(addr),
                expected: r(expected),
                value: r(value),
                endian: *endian,
                order: *order,
            },
        }
    }

    /// The operands, in order.
    pub fn operands(&self) -> Vec<Value> {
        match self {
            Op::Const(_)
            | Op::Get(_)
            | Op::ClearExclusive
            | Op::Fence(_)
            | Op::Tick(_)
            | Op::Sync => Vec::new(),
            Op::Set(_, v)
            | Op::Un(_, v)
            | Op::Ext(_, v)
            | Op::Extract(v, _)
            | Op::Guard(v, _)
            | Op::TickIf(v, _)
            | Op::Crypto(_, v) => {
                vec![*v]
            }
            Op::Bin(_, a, b) | Op::Cmp(_, a, b) | Op::Concat(a, b) => vec![*a, *b],
            Op::Select(c, a, b) => vec![*c, *a, *b],
            Op::Load { addr, .. } | Op::LoadExclusive { addr, .. } | Op::IoLoad { addr, .. } => {
                vec![*addr]
            }
            Op::Store { addr, value, .. }
            | Op::StoreExclusive { addr, value, .. }
            | Op::IoStore { addr, value, .. }
            | Op::AtomicRmw { addr, value, .. } => {
                vec![*addr, *value]
            }
            Op::CompareSwap {
                addr,
                expected,
                value,
                ..
            } => vec![*addr, *expected, *value],
            Op::Fp(_, args) | Op::Lane(_, args) => args.to_vec(),
            Op::Permute(p) => std::iter::once(p.a).chain(p.b).collect(),
            Op::Intrinsic(call) => call.args.clone(),
            Op::Pac {
                data,
                modifier,
                key0,
                key1,
            } => vec![*data, *modifier, *key0, *key1],
        }
    }

    /// Whether the operation is a call of an arithmetic intrinsic: one that
    /// only computes its result from its arguments (the x86 floating-point
    /// and conversion helpers, `x86.f32_*`, `x86.f64_*`, `x86.f80_*`,
    /// `x86.int32_*` and `x86.int64_*`). A guard may follow it, since the
    /// slow path that restarts the instruction computes it again.
    pub fn is_arithmetic_intrinsic(&self) -> bool {
        const PREFIXES: [&str; 5] = [
            "x86.f32_",
            "x86.f64_",
            "x86.f80_",
            "x86.int32_",
            "x86.int64_",
        ];
        matches!(self, Op::Intrinsic(call) if PREFIXES.iter().any(|p| call.name.starts_with(p)))
    }

    /// Whether the operation is a call of a conditional load intrinsic
    /// (`x86.load_if`: a load when its condition is 1, else nothing). Like a
    /// plain load, its only effect is a possible fault, so a guard may follow
    /// it: the slow path that restarts the instruction loads again.
    pub fn is_conditional_load(&self) -> bool {
        matches!(self, Op::Intrinsic(call) if call.name == "x86.load_if")
    }

    /// Whether the operation has an effect besides its result: state, memory,
    /// the monitor, the guest clock, devices, or an intrinsic the IR cannot
    /// see into (one that is not pure).
    pub fn has_effect(&self) -> bool {
        if let Op::Intrinsic(call) = self {
            return !call.is_pure();
        }
        matches!(
            self,
            Op::Set(..)
                | Op::Load { .. }
                | Op::Store { .. }
                | Op::LoadExclusive { .. }
                | Op::StoreExclusive { .. }
                | Op::ClearExclusive
                | Op::Fence(_)
                | Op::Guard(..)
                | Op::Tick(_)
                | Op::TickIf(..)
                | Op::IoLoad { .. }
                | Op::IoStore { .. }
                | Op::Sync
                | Op::AtomicRmw { .. }
                | Op::CompareSwap { .. }
        )
    }
}
