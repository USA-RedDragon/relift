//! A program's images lifted and emitted, one unit per image: the
//! program, the cache's dyld and the shared-cache images its code can
//! reach. Every unit is emitted in trampoline mode (`docs/abi.md` section
//! 5.5): a call between images is a direct branch to another unit's code,
//! `longjmp` and lifted libunwind move the stack under the code, and dyld
//! enters initializers and `main` through computed calls, so no return may
//! rely on the host stack.

use relift_analyze::{Insn, Progress, discover_with};
use relift_emit::{File, Options};
use relift_guest::{Frontend, LiftFailure, Module};

/// The x86-64 frontend an x86_64 slice lifts with.
pub use relift_cpu_x86::X64;

/// The x86-64 CPU's features as the lifter takes them, for what the
/// runtime advertises (commpage, `hw.optional`).
pub use relift_cpu_x86::features as x86_features;

/// A frontend a Mac program lifts with: the A64 one (arm64 and arm64e
/// slices) or the x86-64 one (x86_64 slices), and how it reads the raw
/// instruction word the emitter records.
pub trait Target: Frontend + Sync {
    /// The raw instruction word at `pc`, for the emitter's reports (0 when
    /// unreadable).
    fn raw(&self, module: &Module, pc: u64) -> u64;
}

impl Target for relift_cpu_arm64::frontend::Arm64 {
    fn raw(&self, module: &Module, pc: u64) -> u64 {
        module.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
            u64::from(u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        })
    }
}

impl Target for relift_cpu_x86::X64 {
    /// Up to the first eight bytes of the instruction, big-endian, as the
    /// Linux guest records x86-64 code.
    fn raw(&self, module: &Module, pc: u64) -> u64 {
        module.bytes_at(pc).map_or(0, |b| {
            let mut w = [0u8; 8];
            let n = b.len().min(8);
            w[..n].copy_from_slice(&b[..n]);
            u64::from_be_bytes(w)
        })
    }
}

/// The C symbol of the unit of image `index`.
pub fn unit_symbol(index: usize) -> String {
    format!("rl_unit_macos_{index}")
}

/// The C identifier of the lifted function at `addr`.
pub fn host_name(addr: u64) -> String {
    format!("macos_{addr:09x}")
}

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: u64,
    /// Why.
    pub failure: LiftFailure,
}

/// What one image lifted to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The names of the unit's files, in the order the sink took them.
    pub files: Vec<String>,
    /// The functions in the unit.
    pub functions: usize,
    /// The instructions lifted.
    pub instructions: usize,
    /// The instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

/// Takes each emitted file with the index of its image.
pub type Sink<'s> = dyn Fn(usize, File) + Sync + 's;

/// Lifts and emits every module of `modules` with the frontend `fe`; the
/// files go to `sink`, the units identify the program by `image_id`.
pub fn lift_images<F: Target>(
    fe: &F,
    modules: &[Module],
    image_id: [u8; 32],
    sink: &Sink<'_>,
) -> Vec<Lifted> {
    lift_images_with(fe, modules, image_id, sink, &|_, _| {})
}

/// As [`lift_images`], reporting analyzer events with the image index.
/// Events from different images may arrive concurrently.
pub fn lift_images_with<F: Target>(
    fe: &F,
    modules: &[Module],
    image_id: [u8; 32],
    sink: &Sink<'_>,
    on: &(dyn Fn(usize, Progress) + Sync),
) -> Vec<Lifted> {
    let indexed: Vec<usize> = (0..modules.len()).collect();
    relift_proc::workers::parallel(&indexed, |&i| {
        lift_one(fe, &modules[i], i, image_id, sink, &mut |event| {
            on(i, event)
        })
    })
}

fn lift_one<F: Target>(
    fe: &F,
    module: &Module,
    index: usize,
    image_id: [u8; 32],
    sink: &Sink<'_>,
    on: &mut dyn FnMut(Progress),
) -> Lifted {
    let analysis = discover_with(fe, module, on);
    let granule = fe.granule();
    let funcs: Vec<&relift_analyze::Function> = analysis.functions.values().collect();
    let mut unlifted = Vec::new();
    let mut instructions = 0;
    for f in &funcs {
        for (&pc, i) in &f.insts {
            match i {
                Insn::Lifted(_) => instructions += 1,
                Insn::Failed(e) => unlifted.push(Unlifted {
                    at: pc,
                    failure: e.clone(),
                }),
            }
        }
    }
    unlifted.sort_by_key(|u| u.at);
    unlifted.dedup_by_key(|u| u.at);
    let heads: Vec<relift_emit::Head> = funcs
        .iter()
        .map(|f| relift_emit::Head {
            entry: f.entry,
            name: host_name(f.entry),
            guest_name: f.name.clone(),
            span: f.span(granule),
            pads: f.pads.clone(),
        })
        .collect();
    let rawf = |pc: u64| fe.raw(module, pc);
    let lend = |ks: &[usize], each: &mut dyn FnMut(usize, &relift_emit::Function<'_>)| {
        for &k in ks {
            let f = funcs[k];
            each(
                k,
                &relift_emit::Function {
                    entry: f.entry,
                    name: host_name(f.entry),
                    guest_name: f.name.clone(),
                    span: f.span(granule),
                    insts: f
                        .insts
                        .iter()
                        .map(|(&pc, i)| {
                            let e = match i {
                                Insn::Lifted(b) => relift_emit::Insn::Lifted {
                                    block: b,
                                    raw: rawf(pc),
                                },
                                Insn::Failed(e) => relift_emit::Insn::Failed(e),
                            };
                            (pc, e)
                        })
                        .collect(),
                    tables: f.tables.clone(),
                    pads: f.pads.clone(),
                    guesses: std::collections::BTreeMap::new(),
                    entries: std::collections::BTreeMap::new(),
                },
            );
        }
    };
    let mut files = Vec::new();
    relift_emit::emit_streamed(
        fe,
        &heads,
        &lend,
        &[],
        &Options {
            unit_name: module.name.clone(),
            unit_symbol: unit_symbol(index),
            module_base: module.base,
            image_id,
            trampoline: true,
            preempt_resume: true,
            ..Options::default()
        },
        &mut |_, _| {},
        &mut |f| {
            files.push(f.name.clone());
            sink(index, f);
        },
    );
    Lifted {
        files,
        functions: funcs.len(),
        instructions,
        unlifted,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_guest::{Root, RootKind, Section, SectionKind};
    use std::sync::Mutex;

    #[test]
    fn discovery_reports_each_image_in_the_parallel_lift() {
        let modules = [0x1000, 0x2000].map(|base| Module {
            name: format!("image-{base}"),
            base,
            image: vec![0xc3],
            sections: vec![Section {
                addr: base,
                size: 1,
                kind: SectionKind::Code,
            }],
            roots: vec![Root {
                addr: base,
                kind: RootKind::Entry,
                name: None,
            }],
            pads: vec![],
            entry_regs: Default::default(),
        });
        let seen = Mutex::new([0; 2]);
        let observe = |index: usize, event| {
            if let relift_analyze::Progress::Found { explored, .. } = event {
                seen.lock().unwrap()[index] = explored;
            }
        };
        let results = lift_images_with(&X64, &modules, [0; 32], &|_, _| {}, &observe);
        assert_eq!(results.len(), 2);
        assert_eq!(seen.into_inner().unwrap(), [1, 1]);
    }
}
