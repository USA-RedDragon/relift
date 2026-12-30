use super::super::{
    DECO_ARRAY_STRIDE, DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, STORAGE_BUFFER,
    fault, inst,
};
use super::{Graph, Isa, Options, Res, Route, Tx, lower, op, stop};

mod batch;
pub(super) mod buffers;
pub use buffers::CheckedBuffer;
pub(super) mod checkeddesc;
pub(super) mod coverage;
pub(super) mod export;
mod late;
pub(super) mod roots;
pub use roots::CheckedRead;
pub(super) mod scalar;
mod scalarbuffer;
pub(super) mod spill;

/// In program order, not visit order. Root names the low register of the
/// pointer at issue. Without a CheckedRead recipe it must be an immutable
/// launch pair. Offset is the immediate byte displacement.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CheckedSite {
    pub root: u32,
    pub offset: u32,
    pub words: u32,
}

impl CheckedSite {
    pub const LIMIT: usize = 33;
    pub const BATCH_LIMIT: usize = 384;
}

pub(super) struct Proof {
    pub(super) recipes: Vec<CheckedRead>,
    pub(super) buffers: Vec<CheckedBuffer>,
    pub(super) on_demand: bool,
    pub(super) sites: Vec<CheckedSite>,
    pub(super) reads: Vec<Option<(u32, u32)>>,
    pub(super) cutoff: Option<u32>,
    pub(super) runs: Option<Vec<u32>>,
}

/// Isolated private attempts only. Require original single-sample coverage,
/// no early tests, immutable launch and inputs, no publication until a clean
/// fence and host validation. Quad programs require fragment quad control,
/// maximal reconvergence and fine rasterization, like checked images. They
/// retain helpers but reject a leading cutoff. Otherwise helpers and pixels
/// retired by the leading position test exit before any request.
/// For ADDTID, the caller guarantees enough private, wave-disjoint LDS.
/// GLOBAL uses the same immutable root; a three-word read occupies two
/// contiguous sites (two words then one), never a four-word overfetch.
///
/// Set 1: ABI 0 as usual, zeroed 12-word rl_ps_request at 135, immutable
/// view at 136. View header: epoch low/high, attempt, root version, byte
/// extent. Each site has a direct 28-word slot: the exact expected request
/// (including this attempt) then 16 payload words. Zero slots are absent.
/// Repack only validated entries for this epoch; payload padding is unused.
///
/// Color-only, no depth, stencil or sample effects. Bind the exact channel
/// masks by target. Discard every private attachment on any request or
/// fault, even if another invocation finished; restart from all originals.
/// A terminal null writes nothing. A later miss kills this invocation,
/// including any earlier stores to its fragment outputs.
pub fn lower_pixel_checked(words: &[u32], options: &Options) -> Res<(Vec<u32>, Vec<CheckedSite>)> {
    let (module, sites, _) = build(words, options, Directory::Absent, false, None)?;
    Ok((module, sites))
}

type Buffered = (Vec<u32>, Vec<CheckedSite>, Vec<CheckedBuffer>);

/// Same private-attempt contract as lower_pixel_checked, plus a validated,
/// immutable binding 134 for the entire draw. See CheckedBuffer.
pub fn lower_pixel_checked_buffers(words: &[u32], options: &Options) -> Res<Buffered> {
    build(words, options, Directory::Frozen, false, None)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Directory {
    Absent,
    Frozen,
    OnDemand,
}

fn build(
    words: &[u32],
    options: &Options,
    directory: Directory,
    batch: bool,
    recipes: Option<&mut Vec<CheckedRead>>,
) -> Res<Buffered> {
    let (body, cutoff) = export::split(words, options).map_or((words, None), |(p, k)| (p, Some(k)));
    let decode = |code: &[u32]| Graph::decode(Isa::Ps5, code).map_err(|_| stop("checked control"));
    let mut graph = decode(body)?;
    let body = export::normalize(body, &graph, options.wave64)?;
    if matches!(body, std::borrow::Cow::Owned(_)) {
        graph = decode(&body)?;
    }
    if graph.nodes.iter().any(|n| super::dpp::present(&n.inst)) {
        if batch || directory != Directory::Absent {
            return Err(stop("checked DPP batch or buffer directory"));
        }
        let (module, sites) = super::checkedimage::quad::unsampled(&graph, &body, options, cutoff)?;
        return Ok((module, sites, Vec::new()));
    }
    let private = spill::prove(&graph, options.wave64)?;
    if batch && private {
        return Err(stop("checked batch private LDS"));
    }
    super::facts::firstlane::screen(&graph, options.wave64)?;
    coverage::screen(&graph)?;
    export::prove(&graph, options.color_format)?;
    let mut proof = Proof {
        recipes: Vec::new(),
        buffers: Vec::new(),
        on_demand: directory == Directory::OnDemand,
        sites: Vec::new(),
        reads: vec![None; graph.nodes.len()],
        cutoff,
        runs: None,
    };
    let limit = if batch {
        CheckedSite::BATCH_LIMIT
    } else {
        CheckedSite::LIMIT
    };
    let mut written = 0u128;
    let mut root = None;
    let mut unsupported = None;
    for (n, node) in graph.nodes.iter().enumerate() {
        let i = &node.inst;
        let w = i.raw[0];
        if let Some(words) = spill::width(i) {
            if proof.on_demand {
                return Err(stop("checked on-demand GLOBAL"));
            }
            if batch {
                return Err(stop("checked batch GLOBAL"));
            }
            let site = spill::global(&graph, n, words, options.user_sgprs)?;
            if root.replace(site.root).is_some_and(|r| r != site.root) {
                return Err(stop("checked GLOBAL multiple roots"));
            }
            if proof.sites.len() + 1 + usize::from(words == 3) > CheckedSite::LIMIT {
                return Err(stop("checked site limit"));
            }
            proof.reads[n] = Some((proof.sites.len() as u32, 256 + (i.raw[1] >> 24)));
            if words == 3 {
                proof.sites.push(CheckedSite { words: 2, ..site });
                proof.sites.push(CheckedSite {
                    offset: site.offset + 8,
                    words: 1,
                    ..site
                });
            } else {
                proof.sites.push(site);
            }
            continue;
        }
        if private && (w == spill::ZERO_M0 || spill::addtid(i)) {
            continue;
        }
        if i.encoding().name != "ENC_SMEM" {
            match i.name() {
                "S_MOV_B32" if w == 0xbefc_0300 | options.user_sgprs => (),
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_BRANCH" | "S_NOP" | "S_WAITCNT"
                | "S_ENDPGM" | "S_INST_PREFETCH" => (),
                _ if let Some(op) = coverage::effect(i) => {
                    written |= coverage::writes(i, op, options.wave64)?;
                }
                _ if let Some(bits) = super::facts::branch::writes(&graph, n, options.wave64)? => {
                    written |= bits;
                }
                name if name.starts_with("S_") => written |= scalar::writes(i)?,
                "EXP" => (),
                name if name.starts_with("V_") && !name.starts_with("V_CMPX") => (),
                _ if buffers::vector(i) => {
                    if directory == Directory::Absent {
                        return Err(stop("checked buffer directory required"));
                    }
                    if !proof.on_demand {
                        proof.record_buffer(&graph, n, options)?;
                    }
                }
                name if name.starts_with("IMAGE_") => {
                    unsupported.get_or_insert("checked image dependency");
                }
                _ => {
                    unsupported.get_or_insert("checked coverage or scalar effect unproved");
                }
            }
            continue;
        }
        let (dst, site) = if recipes.is_some() {
            roots::decode(i)?
        } else {
            pointer(i)?
        };
        let base = site.root;
        let words = site.words;
        if recipes.is_none()
            && (base + 2 > options.user_sgprs || root.replace(base).is_some_and(|r| r != base))
        {
            return Err(stop("checked dependent or multiple roots"));
        }
        if proof.sites.len() >= limit {
            return Err(stop("checked site limit"));
        }
        written |= ((1u128 << words) - 1) << dst;
        proof.reads[n] = Some((proof.sites.len() as u32, dst));
        proof.sites.push(site);
    }
    if let Some(out) = recipes {
        roots::prove(&graph, options, &mut proof)?;
        out.clone_from(&proof.recipes);
    } else {
        let root = root.ok_or_else(|| stop("checked no reads"))?;
        if written & (3u128 << root) != 0 {
            return Err(stop("checked dependent or overwritten root"));
        }
    }
    if let Some(why) = unsupported {
        return Err(stop(why));
    }
    if proof.on_demand {
        proof.late_buffers(&graph, options)?;
    }
    if batch && proof.runs.is_none() {
        proof.runs = Some(batch::runs(&graph, &proof)?);
    }
    let module = lower(&body, options, Route::Checked(&proof))?;
    Ok((module, proof.sites, proof.buffers))
}

fn span(i: &crate::Inst) -> Res<(u32, u32)> {
    match i.raw[0] >> 6 & 127 {
        108..=123 => return Err(stop("checked load TTMP destination")),
        124 => return Err(stop("checked load M0 destination")),
        125 => return Err(stop("checked load NULL destination")),
        126..=127 => return Err(stop("checked load EXEC destination")),
        _ => (),
    }
    Tx::pixel_snapshot_span(i)
}

pub(super) fn pointer(i: &crate::Inst) -> Res<(u32, CheckedSite)> {
    let (dst, words) = span(i)?;
    if i.raw[1] >> 25 != 125 {
        return Err(stop("checked dependent or dynamic offset"));
    }
    if i.name().starts_with("S_BUFFER_") {
        return Err(stop("checked buffer descriptor"));
    }
    load(i, dst, words, 0xf400_0000)
}

fn load(i: &crate::Inst, dst: u32, words: u32, opcode: u32) -> Res<(u32, CheckedSite)> {
    let w = i.raw[0];
    let base = (w & 63) * 2;
    let z = i.raw[1];
    if base > 106 {
        return Err(stop(if base == 124 {
            "checked base M0"
        } else {
            "checked base special register"
        }));
    }
    if w & (1 << 16) != 0 {
        return Err(stop("checked pointer load controls: GLC"));
    }
    if w & (1 << 14) != 0 {
        return Err(stop("checked pointer load controls: DLC"));
    }
    if w & !0x1fff != opcode | (words.trailing_zeros() << 18) || z & 0x01e0_0000 != 0 {
        return Err(stop("checked pointer load controls: reserved encoding"));
    }
    if z & (1 << 20) != 0 {
        return Err(stop("checked pointer load controls: negative immediate"));
    }
    if z & 3 != 0 {
        return Err(stop("checked pointer load controls: unaligned immediate"));
    }
    Ok((
        dst,
        CheckedSite {
            root: base,
            offset: z & 0xfffff,
            words,
        },
    ))
}

pub(super) struct View<'a> {
    proof: &'a Proof,
    descriptors: &'a [checkeddesc::CheckedDescriptor],
    reporter: Option<u32>,
    request: u32,
    data: u32,
}

fn buffer(t: &mut Tx, binding: u32) -> u32 {
    let m = &mut t.m;
    let arr = m.id();
    inst(&mut m.types, op::TYPE_RUNTIME_ARRAY, &[arr, t.u32t]);
    m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
    let block = m.t_struct_unique(&[arr]);
    m.deco(block, DECO_BLOCK, &[]);
    m.member_deco(block, 0, DECO_OFFSET, &[0]);
    let ptr = m.t_ptr(STORAGE_BUFFER, block);
    let data = m.global(ptr, STORAGE_BUFFER);
    m.deco(data, DECO_DESCRIPTOR_SET, &[1]);
    m.deco(data, DECO_BINDING, &[binding]);
    t.interface.push(data);
    data
}

fn require(t: &mut Tx, valid: u32, fail: impl FnOnce(&mut Tx)) {
    let [bad, next] = [(); 2].map(|_| t.m.id());
    t.m.emit_void(op::SELECTION_MERGE, &[next, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[valid, next, bad]);
    t.m.emit_void(op::LABEL, &[bad]);
    fail(t);
    t.m.emit_void(op::KILL, &[]);
    t.m.emit_void(op::LABEL, &[next]);
}

fn check(t: &mut Tx, valid: u32, fault: u32) {
    require(t, valid, |t| {
        let bits = t.cu(fault);
        t.fault(bits);
    });
}

impl Proof {
    pub(super) fn bind(&self, t: &mut Tx, helpers: bool) -> View<'_> {
        let helper = t.helper_invocation();
        let helper = t.m.emit(op::LOAD, t.boolt, &[helper]);
        let real = t.not_b(helper);
        if !helpers {
            require(t, real, |_| {});
        }
        if let Some(k) = self.cutoff {
            let zero = t.cu(0);
            let x = t.vreg(2, zero);
            let threshold = t.cu(k);
            let live = t.ftest(op::F_ORD_LESS_THAN, threshold, x);
            require(t, live, |_| {});
        }
        let request = buffer(t, 135);
        let data = buffer(t, 136);
        t.m.deco(data, 24, &[]);
        if self.runs.is_some() {
            batch::header(t, request, self.sites.len() as u32);
        }
        View {
            proof: self,
            descriptors: &[],
            reporter: helpers.then_some(real),
            request,
            data,
        }
    }
}

fn ptr(t: &mut Tx, data: u32, index: u32) -> u32 {
    let zero = t.cu(0);
    let index = t.cu(index);
    t.m.emit(op::ACCESS_CHAIN, t.pword, &[data, zero, index])
}

impl View<'_> {
    fn load(&self, t: &mut Tx, index: u32) -> u32 {
        let p = ptr(t, self.data, index);
        t.ld(p)
    }

    fn report(&self, t: &mut Tx, start: u32, fields: &[u32; 12]) {
        if let Some(real) = self.reporter {
            require(t, real, |_| {});
        }
        let p = ptr(t, self.request, start);
        let z = t.cu(0);
        let one = t.cu(1);
        let old =
            t.m.emit(op::ATOMIC_COMPARE_EXCHANGE, t.u32t, &[p, one, z, z, one, z]);
        let winner = t.testk(op::I_EQUAL, old, 0);
        let [write, done] = [(); 2].map(|_| t.m.id());
        t.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        t.m.emit_void(op::BRANCH_CONDITIONAL, &[winner, write, done]);
        t.m.emit_void(op::LABEL, &[write]);
        for (i, &field) in fields.iter().enumerate().skip(1) {
            let p = ptr(t, self.request, start + i as u32);
            t.st(p, field);
        }
        t.m.emit_void(op::BRANCH, &[done]);
        t.m.emit_void(op::LABEL, &[done]);
    }

    fn probe(&self, t: &mut Tx, site: u32, split: bool) -> (u32, [u32; 12]) {
        let s = self.proof.sites[site as usize];
        let slot = 5 + 28 * site;
        for (buf, needed) in [
            (self.request, 12),
            (self.data, slot + if split { 56 } else { 28 }),
        ] {
            let len = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[buf, 0]);
            let valid = t.testk(op::U_GREATER_THAN_EQUAL, len, needed);
            check(t, valid, fault::RESOURCE);
        }
        let lo = t.sreg(s.root);
        let hi = t.sreg(s.root + 1);
        let base = t.pair(lo, hi);
        let (dynamic, va) = if let Some(&read) = self.proof.recipes.get(site as usize) {
            let extent = self.load(t, 4);
            let (offset, va) = roots::address(t, read, base, extent);
            (Some(offset), va)
        } else {
            let last = s.offset + if split { 12 } else { s.words * 4 };
            let nonzero = t.nz64(base);
            let fits = t.testk64(op::U_LESS_THAN_EQUAL, base, (1 << 48) - u64::from(last));
            let valid = t.and_b(nonzero, fits);
            check(t, valid, fault::WRAP);
            let low = t.opk(op::BITWISE_AND, lo, 3);
            let aligned = t.testk(op::I_EQUAL, low, 0);
            check(t, aligned, fault::MISALIGNED);
            let extent = self.load(t, 4);
            let within = t.testk(op::U_GREATER_THAN_EQUAL, extent, last);
            check(t, within, fault::OUTSIDE);
            let va = t.opk64(op::I_ADD, base, u64::from(s.offset));
            (None, va)
        };
        let fields = [
            t.cu(1),
            t.cu(1),
            self.load(t, 0),
            self.load(t, 1),
            self.load(t, 2),
            t.cu(site),
            t.cu(s.root),
            self.load(t, 3),
            dynamic.unwrap_or_else(|| t.cu(s.offset)),
            t.lo(va),
            t.hi(va),
            t.cu(s.words),
        ];
        let mut hit = t.m.c_bool(true);
        for (index, &expected) in fields.iter().enumerate() {
            let value = self.load(t, slot + index as u32);
            let equal = t.test(op::I_EQUAL, value, expected);
            hit = t.and_b(hit, equal);
        }
        (hit, fields)
    }

    pub(super) fn issue(&self, t: &mut Tx, node: usize, i: &crate::Inst) -> bool {
        let Some((site, dst)) = self.proof.reads[node] else {
            return spill::emit(t, i);
        };
        let split = spill::width(i) == Some(3);
        self.copy(t, site, dst, split);
        if split {
            self.copy(t, site + 1, dst + 2, false);
        }
        true
    }

    fn copy(&self, t: &mut Tx, site: u32, dst: u32, split: bool) {
        if let Some(runs) = &self.proof.runs {
            self.batch(t, site, runs[site as usize]);
        } else {
            let (hit, fields) = self.probe(t, site, split);
            require(t, hit, |t| self.report(t, 0, &fields));
        }
        let s = self.proof.sites[site as usize];
        let slot = 5 + 28 * site;
        for j in 0..s.words {
            let value = self.load(t, slot + 12 + j);
            if dst >= 256 {
                let lane = t.cu(0);
                t.set_vreg(dst - 256 + j, lane, value);
            } else {
                t.set_sreg(dst + j, value);
            }
        }
    }
}
