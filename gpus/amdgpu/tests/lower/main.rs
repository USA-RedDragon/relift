//! Known answers for the lowering: hand-assembled gfx1030 wave32 programs
//! lowered in the known-answer form and run on `relift-gpu-spvi`. Each
//! expected value comes from the pseudo-code on the instruction's page of
//! AMD's RDNA 2 ISA reference (chapter 12), written as a Rust reference
//! model in the test or as a constant the page's functional examples give.

mod common;
mod coverage;
mod graphics;
mod image;
mod salu;
mod smem;
mod valu;
mod vmem;
