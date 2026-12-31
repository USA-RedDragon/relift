//! Detached authored loop exchange, not a point catalog or execution grant.
//! LE u32 magic, wire version, profile, then ordered sections prefixed by
//! word count. Empty options are absent. Never persist private inputs.

use super::geometry::GeometryVariant;
use super::loop_record::loop_pos1::{ClipPin, ClipRecord};
use super::loop_record::{LoopPin, LoopRecord};
use relift_gpu_amdgpu::lower::fast_aot::Obligation;

mod read;

type Result<T> = std::result::Result<T, &'static str>;
const MAGIC: u32 = u32::from_le_bytes(*b"FSLP");
const VERSION: u32 = 1;
const PARAM: u32 = 1;
const CLIP: u32 = 2;
const INVALID: &str = "FAST loop wire field";

/// Stable wire IDs start at one. The opaque duty is present only for the
/// extended context. Neither the enum representation nor a set is a seal.
const DUTIES: &[Obligation] = {
    use Obligation::*;
    &[
        DirectPointDraw,
        MatchingProgramAndControls,
        NoSystemDebugger,
        WaveMembership,
        EntryValues,
        UserPlacement,
        LaneReadiness,
        CounterRetirement,
        FloatSemantics,
        ImmutableReadAuthority,
        DescriptorPolicy,
        LdsOwnershipAndVisibility,
        OneReachedAllocation,
        AllocationVisibility,
        PhysicalSlots,
        LinkedOutputs,
        CapacityAndDisjointBindings,
        FaultFreeCommit,
        UnknownContextEffect,
    ]
};

fn index(i: usize) -> Result<u32> {
    u32::try_from(i).map_err(|_| "FAST loop wire extent")
}

struct Writer(Vec<u32>);

impl Writer {
    fn field(&mut self, words: impl IntoIterator<Item = u32>) -> Result<()> {
        let at = self.0.len();
        self.0.push(0);
        self.0.extend(words);
        self.0[at] = index(self.0.len() - at - 1)?;
        Ok(())
    }

    fn variant(&mut self, v: &GeometryVariant) -> Result<()> {
        let e = v.entry;
        let prefix = [
            v.waves, e.version, e.indices, e.values, e.vectors, e.stride, e.images, e.ranges,
            e.words,
        ];
        self.field(prefix.into_iter().chain(v.compute.iter().copied()))
    }
}

fn encode(r: &LoopRecord, clip: Option<&ClipRecord>) -> Result<Vec<u8>> {
    let g = &r.geometry;
    let profile = if clip.is_some() { CLIP } else { PARAM };
    let mut w = Writer(vec![MAGIC, VERSION, profile]);
    let duties = DUTIES.len() - usize::from(!g.context.contains_key(&0x2ab));
    if r.version != 1 || g.version != 1 || g.required != DUTIES[..duties] {
        return Err("FAST loop wire contract");
    }
    w.field([
        g.version,
        u32::from(g.stage),
        g.wave_size,
        g.groups,
        g.start_valid,
    ])?;
    for a in [&g.header, &g.payload, &g.reachable] {
        w.field(a.iter().copied())?;
    }
    for m in [&g.sh, &g.context] {
        w.field(m.iter().flat_map(|(&k, &v)| [k, v]))?;
    }
    for a in [&g.users, &g.entry_users, &g.omitted_users] {
        w.field(a.iter().copied().map(u32::from))?;
    }
    w.field(
        g.rows
            .iter()
            .flat_map(|&(reg, mask)| [u32::from(reg), mask as u32, (mask >> 32) as u32]),
    )?;
    w.field(g.ranges)?;
    w.field(g.math.into_iter().flatten())?;
    w.field(g.link_key.into_iter().flatten())?;
    w.field(g.link_extension.into_iter().flatten())?;
    w.field([
        g.images,
        g.image_capacity,
        g.publication_abi,
        g.scratch_words,
        g.publication_words,
        u32::from(g.math_required),
        u32::from(g.nan_stop),
    ])?;
    w.field(1..=index(duties)?)?;
    w.field(g.reader.iter().copied())?;
    for v in &g.variants {
        w.variant(v)?;
    }
    let f = &r.fault;
    w.field([
        r.version,
        r.slots.declared[0],
        r.slots.declared[1],
        r.slots.reserved[0],
        r.slots.reserved[1],
        r.sgprs,
        r.vgprs,
        r.lds_words,
        index(r.barrier)?,
        index(r.allocation)?,
        f.root,
        f.limit,
        f.worker_base,
        f.end_base,
        f.group,
        f.status,
        f.success,
    ])?;
    let mut words = Vec::new();
    for b in &r.reads {
        words.extend([
            index(b.node)?,
            u32::from(b.pair[0]),
            u32::from(b.pair[1]),
            b.descriptor,
            b.offset,
            b.destination,
        ]);
    }
    w.field(words.drain(..))?;
    for check in &r.guards {
        let a = &check.worker;
        words.extend([
            index(a.header)?,
            index(a.exit)?,
            index(a.latch)?,
            u32::from(a.root),
            a.bound,
            a.start,
            a.turns,
            index(check.read)?,
        ]);
    }
    w.field(words.drain(..))?;
    for &(node, word) in &r.waits {
        words.extend([index(node)?, word]);
    }
    w.field(words)?;
    w.field(clip.into_iter().flat_map(|c| {
        let l = c.layout;
        let d = c.required;
        [
            l.target,
            l.mask,
            u32::from(l.done),
            l.format,
            l.output,
            l.clip_word,
            l.param_word,
            l.params,
            u32::from(d.shader_clip_distance),
            d.distances,
            d.vertex_outputs,
            d.fragment_inputs,
        ]
    }))?;
    Ok(w.0.into_iter().flat_map(u32::to_le_bytes).collect())
}

impl LoopPin {
    pub fn encode_wire(&self) -> Result<Vec<u8>> {
        encode(self.record(), None)
    }

    /// Decode one complete candidate against an independent compiler pin.
    pub fn decode_wire(&self, bytes: &[u8]) -> Result<LoopRecord> {
        let (row, _) = read::decode::<0>(bytes, PARAM, self.record())?;
        self.verify(std::slice::from_ref(&row))?;
        Ok(row)
    }
}

impl ClipPin {
    pub fn encode_wire(&self) -> Result<Vec<u8>> {
        let c = self.record();
        encode(&c.body, Some(&c))
    }

    /// Clip requirements are identity, not evidence of enabled device features.
    pub fn decode_wire(&self, bytes: &[u8]) -> Result<ClipRecord> {
        let row = read::clip(bytes, &self.record().body)?;
        self.verify(std::slice::from_ref(&row))?;
        Ok(row)
    }
}
