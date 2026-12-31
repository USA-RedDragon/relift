//! Conditional software Wave64 modules. Not draw admission or an ordinary VS.
mod budgets;
mod cap;
pub mod unit_clip;
pub use super::fast_store::STORE_CAPACITY;

pub use budgets::{SlotKey, emit_unit_keyed};

use super::fast_entry::{self, Hooks, Wave};
pub use super::fast_entry::{COMPACT_SLOTS, EntryLayout};
use super::fast_links::Links;
use super::{
    EXEC_LO, Inst, LowerError, Options, Res, Tx, fast_alu, fast_buffer, fast_commit, fast_lds,
    fast_scalar, fast_slots, op, unsupported,
};
use crate::cfg::{Flow, Layout};
use crate::lower::fast_aot::{Contract, Controls, Limits, Open};
use crate::lower::fast_ready::{self, Verdict};
use crate::lower::{Register, fast_wait};
use crate::{Decode, Isa};
use std::collections::{BTreeMap, BTreeSet};

/// Worker scratch reasons in the first-failure nibble, disjoint from LDS 1..8.
pub const LOOP_LIMIT: u32 = 9 << 12;
pub const LOOP_ROOT: u32 = 10 << 12;

/// Decode a failed worker, not the leader's aggregate status word.
pub fn loop_stop(reason: u32) -> Option<&'static str> {
    match reason {
        LOOP_LIMIT => Some("FAST loop turn limit"),
        LOOP_ROOT => Some("FAST loop root mismatch"),
        _ => None,
    }
}

pub mod snapshot;

/// Code plus unresolved requirements, not a pipeline. Match the original
/// words, controls, all `open` predicates and the exact entry key. Reserve
/// disjoint bindings: immutable records and authorised window, publication_words
/// and cleared scratch_words. Dispatch exactly one group. Require reader_for_device
/// before creating the pipeline; match link_key and link_extension together.
/// Check worker faults (including arithmetic NaN bit 11), group word 10
/// and success word 11 before synchronizing and consuming the reader.
#[derive(Debug)]
#[must_use = "conditional modules require live proofs and fault-free publication"]
pub struct Conditional<'a> {
    pub original: &'a [u32],
    pub controls: Controls,
    pub limits: &'a Limits,
    pub open: &'a Open,
    pub waves: u32,
    pub slot_key: SlotKey,
    /// Full placement in declaration order. Both this and entry_users key the module.
    pub users: Vec<u8>,
    /// Physical slots in record order. Word 45 is this length, not RSRC2.
    pub entry_users: Vec<u8>,
    /// Exact binding 0 layout used by this compute module.
    pub entry_layout: EntryLayout,
    /// Declared but not supplied. EntryValues and UserPlacement remain open.
    pub unsupplied_users: Vec<u8>,
    pub rows: Vec<(u8, u64)>,
    pub math_bank: bool,
    pub link_key: Option<[u32; 9]>,
    pub link_extension: Option<[u32; 4]>,
    pub scratch_words: u32,
    pub publication_words: u32,
    /// If present, binding 2 ends with a count and this many eleven-word
    /// slots. Only the counted prefix is defined: valid=1, four descriptor
    /// words, index, three raw dwords, wave and lane. Physical slot order
    /// does not establish guest write order. Scratch must be freshly zeroed.
    pub store_capacity: Option<u32>,
    /// None selects v1/v3. Some(capacity) selects v2/v4 with that exact trailer.
    pub ranges: Option<u32>,
    /// Bit per checked view class. Zero leaves the old entry unchanged.
    /// Otherwise insert version 1, this bitmap, and K 12-word records
    /// per set bit after the last wave, before any ranges. Each record is
    /// eight T# words and four sampler words (zero for LOAD). Set 1 binding
    /// 3+4*class+slot must be a corresponding compute-visible combined view;
    /// unused slots are all zero with legal inert views. Class 0/1: DIM 0/1
    /// LOAD. Class 2: normalized DIM 1 SAMPLE_LZ, finite XY, nearest or
    /// linear with identical min/mag, repeat/mirror/edge and no LOD bias.
    /// Classes 3/4: DIM 2 LOAD/SAMPLE_LZ. Class 5: DIM 3 projected cube
    /// L/LZ using a 2D array. Classes 6/7: DIM 0/5 SAMPLE_LZ. Class 8:
    /// DIM 1 SAMPLE_L or GATHER4_LZ. Require finite levels and coordinates,
    /// relative layers, with one view per descriptor and no substitutions.
    /// All use identity single-level RGBA8. Host retains immutable records,
    /// authorized backing, layout, residency and exact views through completion.
    pub images: u32,
    /// K for each present class, or zero if there are none.
    pub image_capacity: u32,
    pub compute: Vec<u32>,
    pub reader: Vec<u32>,
}

impl Conditional<'_> {
    /// Check the exact per-binding preparation capabilities before packing.
    /// A matching bit is not proof of residency or of a live descriptor.
    pub fn require_image_classes(&self, supported: u32) -> Result<(), String> {
        let missing = self.images & !supported;
        if missing != 0 {
            return Err(format!(
                "FAST unsupported image view class {}",
                missing.trailing_zeros()
            ));
        }
        Ok(())
    }

    /// Vulkan, Shader Input and Output Locations: count Position and every
    /// ClipDistance element only on output, and one vec4 per declared PARAM
    /// on both sides, as in rl_fast_vertex_components. ClipDistance feature
    /// and distance limits remain separate requirements.
    pub fn reader_for_device(
        &self,
        max_vertex_output_components: u32,
        max_fragment_input_components: u32,
    ) -> Result<&[u32], &'static str> {
        let key = self.link_key.unwrap_or_default();
        let components = u64::from(key[5]) * 4;
        let outputs = 4 + components + u64::from(key[1].count_ones());
        if outputs > u64::from(max_vertex_output_components) {
            return Err("FAST maxVertexOutputComponents");
        }
        if components > u64::from(max_fragment_input_components) {
            return Err("FAST maxFragmentInputComponents");
        }
        Ok(&self.reader)
    }
}

/// Physical user registers and live-in vector lanes, not their values or
/// a mapping of user indices. Entry separately requires s3, SCC, VCC and EXEC.
#[derive(Debug, PartialEq, Eq)]
pub struct Requirements {
    pub scalars: Vec<u8>,
    pub rows: Vec<(u8, u64)>,
    proven: BTreeMap<usize, u128>,
    guarded: Option<u8>,
}

impl Requirements {
    fn readable(&self, word: usize, supplied: &[u8]) -> u128 {
        let defined = self.proven.get(&word).copied().unwrap_or_default();
        supplied
            .iter()
            .fold(defined | (1 << 3), |mask, &r| mask | (1 << r))
    }

    /// Validate the full placement before compacting in declaration order.
    /// Cross-check the observer against per-site readiness, including reads
    /// after definitions of registers whose incoming values were omitted.
    pub fn entry_users(&self, contract: &Contract<'_>, users: &[u8]) -> Result<Vec<u8>, String> {
        if users.len() != contract.controls().users() as usize
            || !fast_entry::valid_placement(users)
            || self.scalars.iter().any(|s| !users.contains(s))
        {
            return Err("FAST user placement".into());
        }
        let mut supplied = users.to_vec();
        if users.len() > COMPACT_SLOTS {
            supplied.retain(|r| self.scalars.contains(r));
        }
        for (node, row) in contract.graph().graph().nodes.iter().zip(contract.access()) {
            let mask = self.readable(node.word, &supplied);
            if row
                .read
                .iter()
                .any(|reg| matches!(*reg, Register::Scalar(n @ 0..=105) if mask & (1 << n) == 0))
            {
                return Err("FAST unsupplied user read".into());
            }
        }
        Ok(supplied)
    }
}

pub fn requirements(contract: &Contract<'_>) -> Result<Requirements, String> {
    let mut scalars = BTreeSet::new();
    let mut proven = BTreeMap::new();
    let mut rows = BTreeMap::<u8, u64>::new();
    let uses = fast_ready::analyze_detailed(contract.graph(), contract.controls().users())
        .map_err(|reason| format!("FAST readiness {reason}"))?;
    for site in uses {
        for verdict in std::iter::once(site.verdict).chain(site.empty_first) {
            let mask = match verdict {
                Verdict::Unknown(reason) => return Err(format!("FAST readiness {reason}")),
                Verdict::Proven => {
                    if let Register::Scalar(n @ 0..=105) = site.register {
                        *proven.entry(site.word).or_insert(0_u128) |= 1 << n;
                    }
                    continue;
                }
                Verdict::Entry(mask) => mask,
            };
            match site.register {
                Register::Scalar(3 | 106 | 107 | 126 | 127) | Register::Scc => {}
                Register::Scalar(n @ 0..=105) => {
                    scalars.insert(n as u8);
                }
                Register::Vector(v @ 0..=255) => *rows.entry(v as u8).or_default() |= mask,
                Register::Scalar(124) => return Err("FAST entry M0".into()),
                _ => return Err("FAST entry register".into()),
            }
        }
    }
    let guarded = cap::refine(contract, &mut scalars, &mut proven)?;
    Ok(Requirements {
        guarded,
        proven,
        scalars: scalars.into_iter().collect(),
        rows: rows.into_iter().collect(),
    })
}

/// Restore unreachable word gaps as inert padding, never decoding them.
/// Recheck original branch destinations against the exact emitter layout.
fn program(contract: &Contract<'_>, hooks: &mut Hooks) -> Result<Vec<Inst>, String> {
    let nodes = &contract.graph().graph().nodes;
    let nop = Isa::Ps5.decode(&[0xbf800000]).map_err(|_| "FAST padding")?;
    let mut code = Vec::new();
    let mut index = Vec::new();
    let mut end = 0;
    for (node, row) in nodes.iter().zip(contract.access()) {
        if row.write.contains(&Register::Scalar(124)) && !writer(&node.inst) {
            return Err("FAST unsupported M0 writer".into());
        }
        code.resize(code.len() + (node.word - end), nop);
        if let Some(&proof) = contract.narrow.get(&node.word) {
            hooks.narrow.insert(code.len(), proof);
        }
        index.push(code.len());
        code.push(node.inst);
        end = node.word + node.inst.words();
    }
    let layout = Layout::new(&code).ok_or("FAST body layout")?;
    for (node, &k) in nodes.iter().zip(&index) {
        if let Flow::Branch { taken, .. } | Flow::Jump(taken) = node.flow
            && layout.target(k) != Some(index[taken])
        {
            return Err("FAST body branch".into());
        }
    }
    for guard in &contract.graph().guards {
        hooks.guards.push(crate::lower::fast_graph::Guard {
            header: index[guard.header],
            exit: index[guard.exit],
            latch: index[guard.latch],
            ..*guard
        });
    }
    Ok(code)
}

/// Actual same-draw pixel inputs. The checked geometry side is always read
/// from the contract, never a caller-supplied substitute.
#[derive(Clone, Copy, Debug)]
pub struct Pixel<'a> {
    pub channels: [u32; 4],
    pub flat: u32,
    pub controls: &'a [u32],
    pub provoking_last: bool,
}

/// The caller selects a conditional ABI domain, not a guessed launch.
/// `math_bank` means ABI 3 at set 1 binding 2. No cross-wave allocation
/// visibility is asserted; another wave's active export faults at issue.
pub fn emit<'a>(
    contract: &'a Contract<'_>,
    waves: u32,
    users: &[u8],
    math_bank: bool,
) -> Result<Conditional<'a>, String> {
    emit_keyed(contract, waves, users, math_bank, None, None)
}

/// Link version 2 requires the complete link key and publication capacity.
/// No dispatch or draw is enabled by this conditional output.
pub fn emit_keyed<'a>(
    contract: &'a Contract<'_>,
    waves: u32,
    users: &[u8],
    math_bank: bool,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
) -> Result<Conditional<'a>, String> {
    emit_with_images(
        contract,
        waves,
        users,
        math_bank,
        pixel,
        ranges,
        super::fast_images::MAX,
    )
}

/// Select the image capacity separately from immutable linear ranges.
/// The host must choose enough slots for every live key or refuse.
pub fn emit_with_images<'a>(
    contract: &'a Contract<'_>,
    waves: u32,
    users: &[u8],
    math_bank: bool,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
    capacity: u32,
) -> Result<Conditional<'a>, String> {
    emit_config(
        contract,
        waves,
        users,
        math_bank,
        pixel,
        ranges,
        (capacity, SlotKey::default()),
    )
}

fn emit_config<'a>(
    contract: &'a Contract<'_>,
    waves: u32,
    users: &[u8],
    math_bank: bool,
    pixel: Option<Pixel<'_>>,
    ranges: Option<u32>,
    (capacity, slot_key): (u32, SlotKey),
) -> Result<Conditional<'a>, String> {
    let open = contract.open();
    let pos1 = open.exports.iter().any(|e| e.target == 13);
    let params = open.exports.iter().filter(|e| e.target >= 32).count() as u32;
    let links = pixel
        .map(|ps| {
            let exports: Vec<_> = open
                .exports
                .iter()
                .map(|e| {
                    let i = contract.graph().graph().nodes[e.node].inst;
                    [i.raw[0], i.raw[1]]
                })
                .collect();
            Options::fast_links(
                Links::version(params),
                contract.controls().geometry(),
                &exports,
                ps.channels,
                ps.flat,
                ps.controls,
                ps.provoking_last,
            )
        })
        .transpose()
        .map_err(|e| e.to_string())?;
    let reader = match &links {
        Some(link) => link.reader(),
        None => Options::fast_commit_reader(1, pos1, params).map_err(|e| e.to_string())?,
    };
    if open.math_table_required && !math_bank {
        return Err("FAST math table required: graphics math ABI 3".into());
    }
    let key = requirements(contract)?;
    fast_wait::prove_detailed(contract.graph()).map_err(|reason| format!("FAST wait {reason}"))?;
    let entry_users = key.entry_users(contract, users)?;
    let unsupplied_users = users
        .iter()
        .copied()
        .filter(|r| !entry_users.contains(r))
        .collect();
    let mut hooks = Hooks::default();
    let code = program(contract, &mut hooks)?;
    let mut word = 0;
    let scalar_reads = code
        .iter()
        .map(|i| {
            let mask = key.readable(word, &entry_users);
            word += i.words();
            mask
        })
        .collect();
    let images = super::fast_images::key(&code)?;
    let image_capacity = if images == 0 { 0 } else { capacity };
    let scratch_words = fast_slots::scratch_words(params);
    let store_capacity = contract.graph().store_capacity;
    let log = store_capacity.map(|capacity| super::fast_store::Log {
        start: scratch_words,
        capacity,
    });
    if log.is_some() && !matches!(waves, 1 | 2) {
        return Err("FAST store waves".into());
    }
    let scratch_words = log.map_or(scratch_words, |log| log.scratch(waves));
    let single_phase = contract.controls().single_phase();
    let hooks = Hooks {
        single_phase,
        log,
        scratch_words,
        scalar_reads: Some(scalar_reads),
        guarded: key.guarded,
        init: Some(match (math_bank, single_phase) {
            (true, false) => init::<true, true>,
            (false, false) => init::<false, true>,
            (true, true) => init::<true, false>,
            (false, true) => init::<false, false>,
        }),
        publish: (!single_phase).then_some(fast_lds::publish),
        exchange: (!single_phase).then_some(fast_lds::exchange),
        emit: Some(issue),
        commit: links.is_none().then_some(fast_commit::commit),
        linked: links.as_ref().map(Links::leader),
        ranges,
        images,
        image_capacity,
        slot_key,
        ..hooks
    };
    let (compute, entry_layout) =
        fast_entry::lower_keyed(&code, waves, &entry_users, &key.rows, hooks)
            .map_err(|e| e.to_string())?;
    Ok(Conditional {
        original: contract.graph().original(),
        controls: contract.controls(),
        limits: contract.limits(),
        open,
        waves,
        slot_key,
        users: users.to_vec(),
        entry_users,
        entry_layout,
        unsupplied_users,
        rows: key.rows,
        math_bank,
        link_key: links.as_ref().map(Links::key),
        link_extension: links.as_ref().and_then(Links::extension),
        scratch_words,
        publication_words: links.as_ref().map_or(901, Links::words)
            + log.map_or(0, super::fast_store::Log::words),
        store_capacity,
        ranges,
        images,
        image_capacity,
        compute,
        reader,
    })
}

fn writer(i: &Inst) -> bool {
    i.name() == "S_OR_B32" && i.field("SDST") == Some(124)
}

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(reason.into())
}

/// Only the joined body has a guest request. Audits have no slot layout.
pub(super) fn layout(code: &[Inst], wave: Wave) -> Res<Option<fast_slots::Layout>> {
    let Some(send) = code.iter().find(|i| i.name() == "S_SENDMSG") else {
        return Ok(None);
    };
    let mut writers = code.iter().filter(|i| writer(i));
    let first = writers
        .next()
        .ok_or_else(|| stop("FAST missing M0 writer"))?;
    if writers.next().is_some() {
        return Err(stop("FAST multiple M0 writers"));
    }
    let exports = code
        .iter()
        .filter(|i| i.name() == "EXP")
        .map(|i| [i.raw[0], i.raw[1]])
        .collect::<Vec<_>>();
    Options::fast_slots(
        wave.waves,
        wave.slot_key.declared,
        wave.slot_key.reserved,
        [first.raw[0], send.raw[0]],
        &exports,
    )
    .map(Some)
    .map_err(stop)
}

fn init<const BANK: bool, const LDS: bool>(t: &mut Tx, wave: Wave) -> Res<()> {
    if t.native_flush || !t.flush || t.ieee || t.half_mode != 0xc0 || !t.wave64 {
        return Err(stop("FAST wave form mode"));
    }
    t.wave_forms = true;
    t.dx10_clamp = Some(Contract::DX10_CLAMP);
    t.compute_sdwa_dx10_clamp = Some(Contract::DX10_CLAMP);
    t.wave_math = Some(BANK);
    if LDS {
        fast_lds::init(t, wave)?;
    }
    Ok(())
}

/// Preserve both pre-write sources, including VCC-as-data, across blocks.
/// These Function keys follow the three LDS keys. A skipped OR never sets ready.
fn operands(t: &mut Tx) -> [u32; 3] {
    [0x1_0003, 0x1_0004, 0x1_0005].map(|key| t.reg_var(true, key))
}

fn slots(t: &mut Tx, wave: Wave, i: &Inst) -> Res<()> {
    let layout = t
        .fast_slots
        .take()
        .ok_or_else(|| stop("FAST missing slot layout"))?;
    let bound = layout.bind(wave.scratch, wave.index, wave.fault);
    if i.name() == "S_SENDMSG" {
        let [a, b, valid] = operands(t).map(|ptr| t.ld(ptr));
        let ready = t.nz(valid);
        let m0 = t.sreg(124);
        bound.request(&mut t.m, m0, [a, b], ready);
    } else {
        let Some(site) = i.field("TGT").and_then(|target| layout.site(target)) else {
            return unsupported(i, "FAST reader target");
        };
        let exec = [t.sreg(EXEC_LO), t.sreg(EXEC_LO + 1)];
        let visible = t.m.c_bool(false);
        bound
            .export(t, site, exec, visible, Tx::vreg)
            .map_err(stop)?;
    }
    t.fast_slots = Some(layout);
    Ok(())
}

fn issue(t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
    match (i.name(), i.encoding().name) {
        ("S_WAITCNT", _) => Ok(()),
        ("EXP" | "S_SENDMSG", _) => slots(t, wave, i),
        _ if super::fast_images::candidate(i) => super::fast_images::emit(t, wave, i),
        ("IMAGE_GET_RESINFO", "ENC_MIMG") => {
            let ok = wave.ok(t);
            t.when(ok, |t| t.wave_resinfo(i, Some(wave.fault)))
        }
        (_, "ENC_DS") => fast_lds::emit(t, wave, k, i),
        (_, "ENC_SMEM") => fast_scalar::emit(t, wave.fault, i),
        (_, "ENC_FLAT_GLBL") => super::fast_global::emit(t, wave, i),
        ("BUFFER_STORE_DWORDX3", "ENC_MUBUF") if wave.log.is_some() => {
            super::fast_store::emit(t, wave, i)
        }
        (_, "ENC_MUBUF") => fast_buffer::emit(t, wave, k, i),
        (_, "ENC_MTBUF") => typed(t, wave, i),
        _ => {
            if writer(i) {
                let [a, b, valid] = operands(t);
                let x = t.scode32(i, i.raw[0] & 255)?;
                let y = t.scode32(i, i.raw[0] >> 8 & 255)?;
                let one = t.cu(1);
                t.st(a, x);
                t.st(b, y);
                t.st(valid, one);
            }
            fast_alu::emit(t, wave, k, i)
        }
    }
}

/// Two passes over the same EXEC. Until the whole wave is checked, only
/// private word indices and shifts are written, never binding 1 accesses.
fn typed(t: &mut Tx, wave: Wave, i: &Inst) -> Res<()> {
    let (q, n, element) = Tx::mtbuf_shape(i)?;
    if q + 4 > 106 {
        return unsupported(i, "FAST typed descriptor range");
    }
    let dst = i
        .field("VDATA")
        .ok_or_else(|| stop("FAST typed destination"))?;
    let bytes = element.bytes() as u32;
    let span = bytes.max(4);
    let mask = t.mask_union(EXEC_LO);
    let active = t.nz(mask);
    t.when(active, |t| {
        let fault = t.var(0);
        let words = std::array::from_fn(|j| t.sreg(q + j as u32));
        let d = fast_scalar::descriptor(t, fault, words);
        let format = t.opk(op::BITWISE_AND, d.policy, 0x7f000);
        let unbound = t.testk(op::I_EQUAL, format, 0);
        let raw = t.testk(op::I_EQUAL, d.mode, 3);
        let large = t.testk(op::U_GREATER_THAN, d.stride, 1);
        let zero = t.testk(op::I_EQUAL, d.stride, 0);
        let stride = t.sel_b(raw, large, zero);
        let bad = t.or_b(unbound, stride);
        fast_scalar::reject(t, fault, bad, fast_scalar::POLICY);
        let buf = t.buffer(i)?;
        let exec = t.sreg(EXEC_LO);
        let size = t.cu(bytes);
        let length = t.cu64(u64::from(span));
        let bound = t.op64(op::I_ADD, d.base, d.bytes);
        let good = t.m.c_bool(true);
        fast_scalar::guard(t, fault, |t| {
            t.lanes(exec, |t, lane| {
                if i.field("OFFEN") == Some(1) {
                    let offset = t.vreg((i.raw[1] & 255) + (i.raw[0] >> 13 & 1), lane);
                    let wrap = t.testk(op::U_GREATER_THAN, offset, u32::MAX - buf.inst_off);
                    fast_scalar::reject(t, fault, wrap, fast_scalar::WRAP);
                }
                let (address, fetch) = t.formatted_address(&buf, lane, size, good, true);
                let low = t.lo(address);
                let residue = t.opk(op::BITWISE_AND, low, bytes.min(4) - 1);
                let unaligned = t.nz(residue);
                let bad = t.and_b(fetch, unaligned);
                fast_scalar::reject(t, fault, bad, fast_scalar::ALIGN);
                let start = t.opk64(op::BITWISE_AND, address, !3);
                let end = t.op64(op::I_ADD, start, length);
                let outside = t.test(op::U_GREATER_THAN, end, bound);
                let bad = t.and_b(fetch, outside);
                fast_scalar::reject(t, fault, bad, fast_scalar::POLICY);
                let first = fast_scalar::check(t, fault, start, length, fetch);
                let absent = t.cu(u32::MAX);
                let first = t.sel(fetch, first, absent);
                let within = t.opk(op::BITWISE_AND, low, 3);
                let shift = t.opk(op::SHIFT_LEFT_LOGICAL, within, 3);
                for (key, value) in [(TYPED_INDEX, first), (TYPED_SHIFT, shift)] {
                    let ptr = t.array_ptr(key, lane);
                    t.st(ptr, value);
                }
                Ok(())
            })
        })?;
        let reason = t.ld(fault);
        for (input, bit) in [
            (fast_scalar::POLICY | fast_scalar::ALIGN, 20),
            (fast_scalar::WRAP, 22),
            (fast_scalar::DENIED, 23),
        ] {
            let bits = t.opk(op::BITWISE_AND, reason, input);
            let bad = t.nz(bits);
            wave.fail(t, bad, 1 << bit);
        }
        fast_scalar::guard(t, fault, |t| {
            t.lanes(exec, |t, lane| {
                let ptr = t.array_ptr(TYPED_INDEX, lane);
                let first = t.ld(ptr);
                let fetch = t.testk(op::I_NOT_EQUAL, first, u32::MAX);
                let mut words = [t.cu(0); 4];
                for (j, word) in words.iter_mut().take((span / 4) as usize).enumerate() {
                    let index = t.opk(op::I_ADD, first, j as u32);
                    *word = t.window_load(index, fetch);
                }
                if bytes < 4 {
                    let ptr = t.array_ptr(TYPED_SHIFT, lane);
                    let shift = t.ld(ptr);
                    words[0] = t.op(op::SHIFT_RIGHT_LOGICAL, words[0], shift);
                }
                let result = t.decode_typed(element, words);
                for (j, value) in result.into_iter().take(n as usize).enumerate() {
                    t.set_vreg(dst + j as u32, lane, value);
                }
                Ok(())
            })
        })
    })
}

const TYPED_INDEX: u32 = 268;
const TYPED_SHIFT: u32 = 269;
