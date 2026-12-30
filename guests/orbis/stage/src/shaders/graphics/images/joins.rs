use relift_gpu_amdgpu::cfg::Layout;
use relift_gpu_amdgpu::{Decode, Inst, Isa};
use std::ops::Range;

fn branch(op: u32, words: usize) -> Result<Inst, &'static str> {
    let delta = i16::try_from(words).map_err(|_| "image join branch range")?;
    Isa::Ps5
        .decode(&[op & 0xffff_0000 | delta as u32])
        .map_err(|_| "image join branch encoding")
}

fn samples(p: &[Inst], start: usize, incoming: &[usize]) -> Range<usize> {
    let mut end = start;
    while let Some([sample, wait]) = p.get(end..end + 2) {
        if !sample.name().starts_with("IMAGE_SAMPLE")
            || wait.name() != "S_WAITCNT"
            || wait.raw[0] & 0xc00f != 0
            || incoming[end + 1] != 0
            || end != start && incoming[end] != 0
        {
            break;
        }
        end += 2;
    }
    start..end
}

pub(super) fn split(p: &[Inst]) -> Result<Vec<Inst>, &'static str> {
    let layout = Layout::new(p).ok_or("image join layout")?;
    let mut incoming = vec![0; p.len()];
    let mut targets = vec![None; p.len()];
    for (k, i) in p.iter().enumerate() {
        if matches!(i.name(), "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") {
            let end = layout
                .target(k)
                .filter(|&j| j > k && j < p.len())
                .ok_or("image join edge")?;
            targets[k] = Some(end);
            incoming[end] += 1;
        }
    }
    let mut copies = vec![None; p.len()];
    for (k, target) in targets.iter_mut().enumerate() {
        let Some(end) = *target else { continue };
        if incoming[end] != 1 || p[end - 1].name() == "S_BRANCH" {
            continue;
        }
        let span = samples(p, end, &incoming);
        if span.is_empty() || span.end == p.len() {
            continue;
        }
        if p[k].name() == "S_BRANCH" {
            *target = Some(span.end);
            copies[k] = Some(span);
        } else {
            copies[end] = Some(span);
        }
    }
    if copies.iter().all(Option::is_none) {
        return Err("image descriptor has no unique draw arm");
    }
    let mut out = Vec::new();
    let mut starts = Vec::new();
    let mut edges = Vec::new();
    let mut cursor = 0;
    for (k, i) in p.iter().enumerate() {
        let before = cursor;
        if let Some(span) = copies[k].take() {
            for op in &p[span] {
                out.push(*op);
                cursor += op.words();
            }
            if i.name() != "S_BRANCH" {
                out.push(branch(0xbf82_0000, cursor - before)?);
                cursor += 1;
            }
        }
        starts.push(if i.name() == "S_BRANCH" {
            before
        } else {
            cursor
        });
        cursor += i.words();
        if let Some(end) = targets[k] {
            edges.push((out.len(), cursor, end));
        }
        out.push(*i);
    }
    for (site, next, to) in edges {
        let delta = starts[to].checked_sub(next).ok_or("image join crossing")?;
        out[site] = branch(out[site].raw[0], delta)?;
    }
    Ok(out)
}
