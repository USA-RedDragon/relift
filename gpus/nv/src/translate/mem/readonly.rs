//! Read-only storage buffer bindings: `NonWritable` and `Restrict`.
//!
//! Every storage buffer the translation declares over guest memory (the
//! compute bases, the graphics slot array, the pool pieces, the guest
//! memory segments) is `Aliased`: its range comes from c\[0\] or the pool
//! table at run time, so any two of them, and any buffer device address,
//! may reach the same bytes. Without more, NVIDIA's driver reads them
//! through the coherent L1 path, where the game's own program read its
//! inputs with `LDG.E.CONSTANT` through the read-only (non-coherent) cache.
//!
//! Once the module is complete, [`Ctx::read_only_bindings`] looks at every
//! access through each binding (a set and binding number; the variables of
//! one binding, one per access type, are taken together) and decorates a
//! binding read-only, its block's member `NonWritable` (and each variable
//! `Restrict` in place of `Aliased` when the program writes no guest
//! memory at all), when:
//!
//! 1. no access through the binding writes: no store, no atomic (an atomic
//!    load counts as a read), and no pointer into it that reaches anything
//!    but a load, a store, an atomic or another access chain (such a pointer
//!    counts as a write); and
//! 2. either the program writes no guest memory at all (no store or
//!    read-modify-write through any binding or buffer device address, no
//!    storage image write or atomic), or every access through the binding
//!    is a guest `.CONSTANT` load.
//!
//! Rule 1 is what `NonWritable` promises: this shader writes nothing
//! through the variable. It does not order the binding's reads with writes
//! the same invocation makes through another binding that overlaps it, so
//! rule 2 asks that no such write exists. `Restrict` also promises that no
//! other binding of the invocation aliases this one; it is given only in a
//! program that writes no guest memory, where overlap cannot change a
//! result. Under the `.CONSTANT` rule the program may write through other
//! bindings whose runtime ranges could overlap: there the binding keeps
//! `Aliased` and gets `NonWritable` only. In a program that writes no guest memory, there is no write
//! to order with: a read through any binding sees what it saw before
//! (writes of other dispatches are ordered by the runtime's barriers).
//! A guest `.CONSTANT` load is the guest compiler's promise that the memory
//! does not change while the program runs (PTX `ld.global.nc`: the load is
//! undefined if anything writes the bytes during the kernel); the console
//! reads it through its read-only cache, so no write of the dispatch
//! overlaps the bytes the binding reads, and its reads need no order with
//! the program's writes elsewhere. `mem::order` already keeps such loads
//! plain in programs with fences on the same promise.
//!
//! A binding that is written, or read by any other load in a program that
//! writes guest memory, keeps `Aliased` and stays writable.

use std::collections::{BTreeMap, HashMap, HashSet};

use super::super::Ctx;
use crate::spirv::op;

const DECO_RESTRICT: u32 = 19;
const DECO_ALIASED: u32 = 20;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_BINDING: u32 = 33;
const DECO_SET: u32 = 34;
const STORAGE_BUFFER: u32 = 12;
const PHYSICAL_STORAGE_BUFFER: u32 = 5349;

const FUNCTION_PARAMETER: u16 = 55;
const IMAGE_TEXEL_POINTER: u16 = 60;
const COPY_MEMORY: u16 = 63;
const IN_BOUNDS_ACCESS_CHAIN: u16 = 66;
const PTR_ACCESS_CHAIN: u16 = 67;
const COPY_OBJECT: u16 = 83;
const IMAGE_WRITE: u16 = 99;
const PHI: u16 = 245;
const ATOMIC_LOAD: u16 = 227;
const ATOMIC_STORE: u16 = 228;
const ATOMIC_FLAG_CLEAR: u16 = 319;

/// Whether `opc` is an atomic with a result whose pointer is operand 2
/// and that writes memory.
fn atomic_rmw(opc: u16) -> bool {
    matches!(opc, 229..=242 | 318 | 5614 | 5615 | 6035)
}

/// What the translation knows about each pointer it made into a binding
/// that the module alone does not say: which were made for a guest
/// `.CONSTANT` load.
#[derive(Default)]
pub(crate) struct Tags {
    /// Set while a `.CONSTANT` load is translated.
    pub constant: bool,
    /// Pointers made while [`Tags::constant`] was set.
    constant_ptrs: HashSet<u32>,
    /// Pointers made while it was not.
    other_ptrs: HashSet<u32>,
}

impl Tags {
    /// Records `ptr`, a pointer just made into a guest memory binding.
    pub(crate) fn note(&mut self, ptr: u32) {
        if self.constant {
            self.constant_ptrs.insert(ptr);
        } else {
            self.other_ptrs.insert(ptr);
        }
    }

    /// Whether `ptr` was made only for `.CONSTANT` loads.
    fn constant_only(&self, ptr: u32) -> bool {
        self.constant_ptrs.contains(&ptr) && !self.other_ptrs.contains(&ptr)
    }
}

/// The instructions of a section: opcode and operands.
fn insts(words: &[u32]) -> Vec<(u16, &[u32])> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < words.len() {
        let n = (words[i] >> 16) as usize;
        out.push((
            (words[i] & 0xffff) as u16,
            &words[i + 1..(i + n).min(words.len())],
        ));
        i += n.max(1);
    }
    out
}

/// How a binding is reached.
#[derive(Default)]
struct Use {
    vars: Vec<u32>,
    written: bool,
    /// Some read is not a `.CONSTANT` load.
    other_read: bool,
}

impl Ctx {
    /// Decorates the read-only guest memory bindings `NonWritable` and
    /// `Restrict` (see [`self`]). Run once the body is complete.
    pub(crate) fn read_only_bindings(&mut self) {
        let mut ptr_class: HashMap<u32, u32> = HashMap::new();
        let mut vars: HashMap<u32, u32> = HashMap::new();
        for (opc, a) in insts(&self.m.types) {
            match opc {
                op::TYPE_POINTER if a.len() >= 2 => {
                    ptr_class.insert(a[0], a[1]);
                }
                op::VARIABLE if a.len() >= 3 && a[2] == STORAGE_BUFFER => {
                    vars.insert(a[1], a[0]);
                }
                _ => {}
            }
        }
        let mut set_of: HashMap<u32, u32> = HashMap::new();
        let mut binding_of: HashMap<u32, u32> = HashMap::new();
        let mut member_nw: HashSet<u32> = HashSet::new();
        for (opc, a) in insts(&self.m.decos) {
            match opc {
                op::DECORATE if a.len() >= 3 && a[1] == DECO_SET => {
                    set_of.insert(a[0], a[2]);
                }
                op::DECORATE if a.len() >= 3 && a[1] == DECO_BINDING => {
                    binding_of.insert(a[0], a[2]);
                }
                op::MEMBER_DECORATE if a.len() >= 3 && a[2] == DECO_NON_WRITABLE => {
                    member_nw.insert(a[0]);
                }
                _ => {}
            }
        }
        let blocks = self.block_types(&vars);
        let mut uses: BTreeMap<(u32, u32), Use> = BTreeMap::new();
        let mut unit_of: HashMap<u32, (u32, u32)> = HashMap::new();
        for &v in vars.keys() {
            let (Some(&s), Some(&b)) = (set_of.get(&v), binding_of.get(&v)) else {
                continue;
            };
            if blocks.get(&v).is_some_and(|st| member_nw.contains(st)) {
                continue;
            }
            uses.entry((s, b)).or_default().vars.push(v);
            unit_of.insert(v, (s, b));
        }
        let body = std::mem::take(&mut self.m.body);
        // the binding each pointer into one comes from, to a fixed point
        // (an OpPhi may name a pointer made later)
        let mut from: HashMap<u32, (u32, u32)> = unit_of.iter().map(|(&v, &u)| (v, u)).collect();
        let list = insts(&body);
        loop {
            let mut grew = false;
            for &(opc, a) in &list {
                let srcs: Vec<u32> = match opc {
                    op::ACCESS_CHAIN | IN_BOUNDS_ACCESS_CHAIN | PTR_ACCESS_CHAIN | COPY_OBJECT
                        if a.len() >= 3 =>
                    {
                        vec![a[2]]
                    }
                    op::SELECT if a.len() >= 5 => vec![a[3], a[4]],
                    PHI if a.len() >= 2 => a[2..].iter().step_by(2).copied().collect(),
                    _ => continue,
                };
                if let Some(&u) = srcs.iter().find_map(|s| from.get(s))
                    && !from.contains_key(&a[1])
                {
                    from.insert(a[1], u);
                    grew = true;
                }
            }
            if !grew {
                break;
            }
        }
        // the pointers into guest memory, for writes no binding makes
        let mut guest: HashSet<u32> = from.keys().copied().collect();
        for &(opc, a) in &list {
            let made = matches!(
                opc,
                op::CONVERT_U_TO_PTR
                    | op::BITCAST
                    | op::ACCESS_CHAIN
                    | IN_BOUNDS_ACCESS_CHAIN
                    | PTR_ACCESS_CHAIN
                    | COPY_OBJECT
                    | op::SELECT
                    | PHI
                    | FUNCTION_PARAMETER
            );
            if made
                && a.len() >= 2
                && matches!(
                    ptr_class.get(&a[0]),
                    Some(&(STORAGE_BUFFER | PHYSICAL_STORAGE_BUFFER))
                )
            {
                guest.insert(a[1]);
            }
        }
        let mut writes_guest = false;
        let write = |p: u32, uses: &mut BTreeMap<(u32, u32), Use>, wg: &mut bool| {
            if let Some(u) = from.get(&p) {
                uses.entry(*u).or_default().written = true;
            }
            if guest.contains(&p) {
                *wg = true;
            }
        };
        for &(opc, a) in &list {
            match opc {
                op::LOAD | ATOMIC_LOAD if a.len() >= 3 => {
                    if let Some(u) = from.get(&a[2])
                        && (opc == ATOMIC_LOAD || !self.read_only.constant_only(a[2]))
                    {
                        uses.entry(*u).or_default().other_read = true;
                    }
                }
                op::STORE | ATOMIC_STORE | ATOMIC_FLAG_CLEAR if !a.is_empty() => {
                    write(a[0], &mut uses, &mut writes_guest);
                    for &x in &a[1..] {
                        write(x, &mut uses, &mut writes_guest);
                    }
                }
                _ if atomic_rmw(opc) && a.len() >= 3 => {
                    write(a[2], &mut uses, &mut writes_guest);
                    for &x in &a[3..] {
                        write(x, &mut uses, &mut writes_guest);
                    }
                }
                IMAGE_WRITE | IMAGE_TEXEL_POINTER => writes_guest = true,
                op::ACCESS_CHAIN | IN_BOUNDS_ACCESS_CHAIN | PTR_ACCESS_CHAIN | COPY_OBJECT
                    if a.len() >= 3 =>
                {
                    // indices that are pointers escape
                    for &x in &a[3..] {
                        write(x, &mut uses, &mut writes_guest);
                    }
                }
                op::SELECT | PHI => {}
                COPY_MEMORY => {
                    for &x in a {
                        write(x, &mut uses, &mut writes_guest);
                    }
                }
                _ => {
                    // any other use of a pointer into guest memory: as a
                    // write
                    for &x in a {
                        write(x, &mut uses, &mut writes_guest);
                    }
                }
            }
        }
        self.m.body = body;
        let ro: Vec<u32> = uses
            .values()
            .filter(|u| !u.vars.is_empty() && !u.written && (!writes_guest || !u.other_read))
            .flat_map(|u| u.vars.iter().copied())
            .collect();
        if ro.is_empty() {
            return;
        }
        // Restrict only where the program writes no guest memory: under the
        // `.CONSTANT` rule another binding of the same invocation may still
        // be written, and two bindings' runtime ranges may overlap (both
        // come from c[0] or the pool table), which `Restrict` would deny.
        let restrict = !writes_guest;
        let ro_set: HashSet<u32> = ro.iter().copied().collect();
        if restrict {
            let mut kept = Vec::with_capacity(self.m.decos.len());
            for (opc, a) in insts(&self.m.decos) {
                let aliased = opc == op::DECORATE
                    && a.len() == 2
                    && a[1] == DECO_ALIASED
                    && ro_set.contains(&a[0]);
                if !aliased {
                    crate::spirv::inst(&mut kept, opc, a);
                }
            }
            self.m.decos = kept;
        }
        let mut done: HashSet<u32> = HashSet::new();
        let mut ro = ro;
        ro.sort_unstable();
        for v in ro {
            if restrict {
                self.m.deco(v, DECO_RESTRICT, &[]);
            }
            if let Some(&st) = blocks.get(&v)
                && done.insert(st)
            {
                self.m.member_deco(st, 0, DECO_NON_WRITABLE, &[]);
            }
        }
    }

    /// The block struct of each storage buffer variable: its pointee, or
    /// the element of its (runtime) array of blocks.
    fn block_types(&self, vars: &HashMap<u32, u32>) -> HashMap<u32, u32> {
        let mut pointee: HashMap<u32, u32> = HashMap::new();
        let mut elem: HashMap<u32, u32> = HashMap::new();
        let mut structs: HashSet<u32> = HashSet::new();
        for (opc, a) in insts(&self.m.types) {
            match opc {
                op::TYPE_POINTER if a.len() >= 3 => {
                    pointee.insert(a[0], a[2]);
                }
                op::TYPE_ARRAY | op::TYPE_RUNTIME_ARRAY if a.len() >= 2 => {
                    elem.insert(a[0], a[1]);
                }
                op::TYPE_STRUCT if !a.is_empty() => {
                    structs.insert(a[0]);
                }
                _ => {}
            }
        }
        let mut out = HashMap::new();
        for (&v, &pt) in vars {
            let Some(&t) = pointee.get(&pt) else {
                continue;
            };
            let t = elem.get(&t).copied().unwrap_or(t);
            if structs.contains(&t) {
                out.insert(v, t);
            }
        }
        out
    }
}
