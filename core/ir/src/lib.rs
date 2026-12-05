//! The guest-neutral intermediate representation: values, operations, explicit flags,
//! and memory operations that carry width, endianness and ordering.
//!
//! A [`Block`] is the lifted form of one guest instruction (or a short run of
//! them): straight-line SSA over bit-vector [`Value`]s of 1 to 128 bits, ended
//! by an [`Exit`] that names the next program counter as a constant, a select
//! between two constants, or a computed value.
//!
//! The IR knows no guest CPU. A frontend declares its register file as a
//! [`RegFile`] of named slots; condition flags are ordinary 1-bit slots that
//! the frontend computes with ordinary operations. Memory operations carry
//! their size, [`Endian`] and [`Order`], and the address width comes from the
//! frontend ([`Builder::new`]), so big-endian and 32-bit guests fit without
//! changes here.
//!
//! Guests that drive devices through memory-mapped registers (the Game
//! Boy first) add four things, all unused by guests without devices: a
//! guest cycle clock ([`Op::Tick`], [`Op::TickIf`]), I/O accesses that may
//! reach a device register ([`Op::IoLoad`], [`Op::IoStore`], routed by the
//! guest's [`IoMap`] and narrowed by [`classify_io`]), sync points where the
//! runtime may run devices and an interrupt may redirect control
//! ([`Op::Sync`]), and the bank of banked code ([`Block::bank`]). The
//! emitter and runtime contract for them is docs/abi.md section 13.
//!
//! [`interp::run`] is the reference interpreter. Its semantics are the
//! definition of every operation; the C emitter must agree with it.

mod bin;
mod block;
mod builder;
mod crypto;
mod half;
pub mod interp;
mod io;
pub mod lane;
mod ops;
pub mod opt;
mod pac;
mod regs;
pub mod text;

pub use bin::{BinError, FORMAT as BIN_FORMAT, Reader, put_str, put_uvar, read_block, write_block};
pub use block::{Block, Exit, FallThrough, Flow, Inst, Next, VerifyError};
pub use builder::Builder;
pub use io::{AddrClass, IoMap, IoRange};
pub use lane::{LaneKind, LaneOp, LaneWidth, Permute};
pub use ops::{
    AtomicOp, BinOp, Call, CmpOp, CryptoOp, Endian, ExtKind, FpArgs, FpOp, FpRound, IoKind, Konst,
    LaneArgs, Op, Order, UnOp, Value, Width,
};
pub use opt::{classify_io, dce, fuse, simplify};
pub use regs::{Reg, RegDecl, RegFile};
pub use text::{ParseError, parse};
