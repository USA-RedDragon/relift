//! The R3000A profile (the PlayStation CPU): MIPS I with 32-bit general
//! registers, load delay slots, no FPU and no TLB.
//!
//! Every class has templates, generated from sail-cheri-mips plus
//! `gen/r3000a.sail` and `gen/gte.sail`: the load delay slot is exact, COP0
//! has RFE, and the GTE is COP2. Timing and the runtime layer are not
//! here yet (`cpus/mips/README.md`).

pub mod decode;
pub mod lift;
pub mod regs;
