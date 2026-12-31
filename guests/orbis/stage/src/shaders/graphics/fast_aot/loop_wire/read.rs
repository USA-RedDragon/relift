use super::super::geometry::GeometryRecord;
use super::super::loop_record::loop_pos1::{ClipRequirements, Layout};
use super::super::loop_record::{BoundRead, Check, FaultPolicy};
use super::*;
use relift_gpu_amdgpu::lower::fast_body::{EntryLayout, SlotKey};
use relift_gpu_amdgpu::lower::fast_graph::LoadedGuard;
use std::collections::BTreeMap;

fn byte(x: u32) -> Result<u8> {
    u8::try_from(x).map_err(|_| INVALID)
}

fn flag(x: u32) -> Result<bool> {
    match x {
        0 => Ok(false),
        1 => Ok(true),
        _ => Err(INVALID),
    }
}

struct Reader<'a>(&'a [u32]);

impl<'a> Reader<'a> {
    fn field(&mut self) -> Result<&'a [u32]> {
        let (&len, rest) = self.0.split_first().ok_or(INVALID)?;
        let (words, tail) = rest.split_at_checked(len as usize).ok_or(INVALID)?;
        self.0 = tail;
        Ok(words)
    }

    fn fixed<const N: usize>(&mut self) -> Result<[u32; N]> {
        self.field()?.try_into().map_err(|_| INVALID)
    }

    fn optional<const N: usize>(&mut self) -> Result<Option<[u32; N]>> {
        match self.field()? {
            [] => Ok(None),
            words => words.try_into().map(Some).map_err(|_| INVALID),
        }
    }

    fn rows<const N: usize>(&mut self) -> Result<&'a [[u32; N]]> {
        let (rows, []) = self.field()?.as_chunks::<N>() else {
            return Err(INVALID);
        };
        Ok(rows)
    }

    fn table(&mut self) -> Result<BTreeMap<u32, u32>> {
        let mut out = BTreeMap::new();
        for &[k, v] in self.rows::<2>()? {
            if out.last_key_value().is_some_and(|(&prev, _)| prev >= k) {
                return Err(INVALID);
            }
            out.insert(k, v);
        }
        Ok(out)
    }

    fn users(&mut self) -> Result<Box<[u8]>> {
        self.field()?.iter().copied().map(byte).collect()
    }

    fn variant(&mut self) -> Result<GeometryVariant> {
        let &[
            waves,
            version,
            indices,
            values,
            vectors,
            stride,
            images,
            ranges,
            words,
            ref compute @ ..,
        ] = self.field()?
        else {
            return Err(INVALID);
        };
        if !matches!(version, 1..=4) || compute.is_empty() {
            return Err(INVALID);
        }
        Ok(GeometryVariant {
            waves,
            entry: EntryLayout {
                version,
                indices,
                values,
                vectors,
                stride,
                images,
                ranges,
                words,
            },
            compute: compute.into(),
        })
    }

    fn geometry(&mut self) -> Result<GeometryRecord> {
        let [version, stage, wave_size, groups, start_valid] = self.fixed::<5>()?;
        let header = self.field()?.into();
        let payload = self.field()?.into();
        let reachable = self.field()?.into();
        let sh = self.table()?;
        let context = self.table()?;
        let users = self.users()?;
        let entry_users = self.users()?;
        let omitted_users = self.users()?;
        let rows = self
            .rows::<3>()?
            .iter()
            .map(|&[r, lo, hi]| Ok((byte(r)?, u64::from(lo) | (u64::from(hi) << 32))))
            .collect::<Result<_>>()?;
        let ranges = self.optional::<1>()?.map(|[n]| n);
        let math = self.optional()?;
        let link_key = self.optional()?;
        let link_extension = self.optional()?;
        let [
            images,
            image_capacity,
            publication_abi,
            scratch_words,
            publication_words,
            math_required,
            nan_stop,
        ] = self.fixed::<7>()?;
        let ids = self.field()?;
        let n = DUTIES.len() - usize::from(!context.contains_key(&0x2ab));
        if version != 1
            || !matches!(publication_abi, 2 | 3)
            || ids.iter().copied().ne(1..=index(n)?)
        {
            return Err("FAST loop wire contract");
        }
        Ok(GeometryRecord {
            version,
            stage: byte(stage)?,
            wave_size,
            header,
            payload,
            reachable,
            sh,
            context,
            groups,
            start_valid,
            users,
            entry_users,
            omitted_users,
            rows,
            ranges,
            images,
            image_capacity,
            publication_abi,
            link_key,
            link_extension,
            scratch_words,
            publication_words,
            math,
            math_required: flag(math_required)?,
            nan_stop: flag(nan_stop)?,
            required: DUTIES[..n].to_vec(),
            reader: self.field()?.into(),
            variants: [self.variant()?, self.variant()?],
        })
    }
}

/// Bound each section by its independently compiled extent before allocating
/// from the offer. No multiplication or addition uses an offered length.
fn extents(pin: &LoopRecord, clip: usize) -> Result<[usize; 24]> {
    let g = &pin.geometry;
    let product = |n: usize, k: usize| n.checked_mul(k).ok_or(INVALID);
    Ok([
        5,
        g.header.len(),
        g.payload.len(),
        g.reachable.len(),
        product(g.sh.len(), 2)?,
        product(g.context.len(), 2)?,
        g.users.len(),
        g.entry_users.len(),
        g.omitted_users.len(),
        product(g.rows.len(), 3)?,
        g.ranges.as_slice().len(),
        g.math.as_slice().as_flattened().len(),
        g.link_key.as_slice().as_flattened().len(),
        g.link_extension.as_slice().as_flattened().len(),
        7,
        g.required.len(),
        g.reader.len(),
        g.variants[0].compute.len().checked_add(9).ok_or(INVALID)?,
        g.variants[1].compute.len().checked_add(9).ok_or(INVALID)?,
        17,
        product(pin.reads.len(), 6)?,
        product(pin.guards.len(), 8)?,
        product(pin.waits.len(), 2)?,
        clip,
    ])
}

pub(super) fn decode<const N: usize>(
    bytes: &[u8],
    profile: u32,
    pin: &LoopRecord,
) -> Result<(LoopRecord, [u32; N])> {
    let (chunks, []) = bytes.as_chunks::<4>() else {
        return Err(INVALID);
    };
    let [magic, version, kind, rest @ ..] = chunks else {
        return Err(INVALID);
    };
    if u32::from_le_bytes(*magic) != MAGIC || u32::from_le_bytes(*version) != VERSION {
        return Err("FAST loop wire version");
    }
    let kind = u32::from_le_bytes(*kind);
    if kind == 3 {
        return Err("FAST loop wire plain profile unavailable");
    }
    if kind != profile {
        return Err("FAST loop wire profile");
    }
    let mut tail = rest;
    for n in extents(pin, N)? {
        let (len, body) = tail.split_first().ok_or(INVALID)?;
        if u32::from_le_bytes(*len) != index(n)? {
            return Err("FAST loop wire extent");
        }
        tail = body.get(n..).ok_or(INVALID)?;
    }
    if !tail.is_empty() {
        return Err("FAST loop wire trailing data");
    }
    let words: Vec<_> = rest.iter().copied().map(u32::from_le_bytes).collect();
    let mut r = Reader(&words);
    let geometry = r.geometry()?;
    let [
        version,
        d0,
        d1,
        r0,
        r1,
        sgprs,
        vgprs,
        lds_words,
        barrier,
        allocation,
        root,
        limit,
        worker_base,
        end_base,
        group,
        status,
        success,
    ] = r.fixed::<17>()?;
    if version != 1 {
        return Err(INVALID);
    }
    let mut reads = Vec::new();
    for &[node, lo, hi, descriptor, offset, destination] in r.rows::<6>()? {
        reads.push(BoundRead {
            node: node as usize,
            pair: [byte(lo)?, byte(hi)?],
            descriptor,
            offset,
            destination,
        });
    }
    let mut guards = Vec::new();
    for &[header, exit, latch, root, bound, start, turns, read] in r.rows::<8>()? {
        guards.push(Check {
            worker: LoadedGuard {
                header: header as usize,
                exit: exit as usize,
                latch: latch as usize,
                root: byte(root)?,
                bound,
                start,
                turns,
            },
            read: read as usize,
        });
    }
    let waits = r
        .rows::<2>()?
        .iter()
        .map(|&[node, word]| (node as usize, word))
        .collect();
    let clip = r.fixed::<N>()?;
    if !r.0.is_empty() {
        return Err("FAST loop wire trailing data");
    }
    Ok((
        LoopRecord {
            version,
            geometry,
            slots: SlotKey {
                declared: [d0, d1],
                reserved: [r0, r1],
            },
            sgprs,
            vgprs,
            lds_words,
            barrier: barrier as usize,
            allocation: allocation as usize,
            reads: reads.into(),
            guards: guards.into(),
            waits,
            fault: FaultPolicy {
                root,
                limit,
                worker_base,
                end_base,
                group,
                status,
                success,
            },
        },
        clip,
    ))
}

pub(super) fn clip(bytes: &[u8], pin: &LoopRecord) -> Result<ClipRecord> {
    let (
        body,
        [
            target,
            mask,
            done,
            format,
            output,
            clip_word,
            param_word,
            params,
            shader_clip_distance,
            distances,
            vertex_outputs,
            fragment_inputs,
        ],
    ) = decode::<12>(bytes, CLIP, pin)?;
    Ok(ClipRecord {
        body,
        layout: Layout {
            target,
            mask,
            done: flag(done)?,
            format,
            output,
            clip_word,
            param_word,
            params,
        },
        required: ClipRequirements {
            shader_clip_distance: flag(shader_clip_distance)?,
            distances,
            vertex_outputs,
            fragment_inputs,
        },
    })
}
