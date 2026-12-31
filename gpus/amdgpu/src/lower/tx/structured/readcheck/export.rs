use super::{Graph, Res, Tx, require, stop};
use crate::cfg::Flow;
use crate::lower::sampled_exports;
use std::borrow::Cow;

pub(super) fn split<'a>(words: &'a [u32], options: &super::Options) -> Option<(&'a [u32], u32)> {
    let [0x7c22_04ff, k, branch, rest @ ..] = words else {
        return None;
    };
    if options.ps_input_addr != 0x302
        || *branch & !0x7fff != 0xbf88_0000
        || !f32::from_bits(*k).is_normal()
    {
        return None;
    }
    let (body, tail) = rest.split_at_checked((*branch & 0x7fff) as usize)?;
    match tail {
        [0xf800_1890, _, 0xbf81_0000] => (),
        [mov, 0xf800_1800 | 0xf800_1890, _, 0xbf81_0000] if *mov == clear(options.wave64) => (),
        _ => return None,
    }
    Some((body, *k))
}

pub(in super::super) fn clear(wide: bool) -> u32 {
    if wide { 0xbefe_0480 } else { 0xbefe_0380 }
}

pub(super) fn normalize<'a>(words: &'a [u32], graph: &Graph, wide: bool) -> Res<Cow<'a, [u32]>> {
    let mut body = Cow::Borrowed(words);
    let nodes = &graph.nodes;
    for (n, node) in nodes.iter().enumerate() {
        if node.inst.name() != "EXP" || !matches!(node.inst.raw[0], 0xf800_1800 | 0xf800_1890) {
            continue;
        }
        let Some(prev) = n.checked_sub(1).map(|k| &nodes[k]) else {
            continue;
        };
        if prev.inst.raw[0] != clear(wide) || prev.flow != Flow::Next(n) {
            continue;
        }
        if nodes
            .iter()
            .any(|other| other.word != prev.word && other.flow.successors().any(|k| k == n))
        {
            return Err(stop("checked disabled export bypasses EXEC clear"));
        }
        let normalized = body.to_mut();
        normalized[prev.word] = 0xbf80_0000;
        normalized[node.word] = 0xf800_1890;
    }
    Ok(body)
}

#[derive(Clone, Default, PartialEq, Eq)]
struct Path {
    colors: Vec<usize>,
    done: bool,
}

pub(in super::super) fn prove(graph: &Graph, format: u32) -> Res<()> {
    let nodes = &graph.nodes;
    let mut incoming = vec![None; nodes.len()];
    incoming[0] = Some(Path::default());
    let mut pending = vec![0];
    let mut mask = None;
    while let Some(n) = pending.pop() {
        let node = &nodes[n];
        let mut path = incoming[n].clone().unwrap();
        let i = &node.inst;
        if i.name() == "EXP" {
            if path.done {
                return Err(stop("checked export after DONE"));
            }
            let en = i.raw[0] & 15;
            match i.field("TGT") {
                Some(8) if en & 4 != 0 => return Err(stop("checked sample mask export")),
                Some(8) if en & 2 != 0 => return Err(stop("checked stencil export")),
                Some(8) => return Err(stop("checked depth export")),
                Some(9) => {
                    if !path.colors.is_empty()
                        || i.raw[0] != 0xf800_1890
                        || !matches!(node.flow, Flow::Next(k) if nodes[k].flow == Flow::End)
                    {
                        return Err(stop("checked null requires sole terminal VM DONE"));
                    }
                    path.done = true;
                }
                Some(0..=7) => {
                    if en == 0 {
                        return Err(stop("checked disabled color without retirement"));
                    }
                    if path.colors.is_empty() && i.field("VM") != Some(1) {
                        return Err(stop("checked early EXP requires VM first"));
                    }
                    if path.colors.len() == 8 {
                        return Err(stop("checked MRT export count"));
                    }
                    path.colors.push(n);
                    if i.field("DONE") == Some(1) {
                        let colors: Vec<_> = path.colors.drain(..).map(|k| nodes[k].inst).collect();
                        let channels = sampled_exports(&colors, format).map_err(|e| stop(&e))?;
                        if mask.replace(channels).is_some_and(|m| m != channels) {
                            return Err(stop("checked differing color masks"));
                        }
                        path.done = true;
                    }
                }
                _ => return Err(stop("checked non-color export")),
            }
        }
        if node.flow == Flow::End && !path.done {
            return Err(stop("checked missing export DONE"));
        }
        for to in node.flow.successors() {
            match &incoming[to] {
                Some(old) if *old != path => return Err(stop("checked incompatible export paths")),
                Some(_) => (),
                None => {
                    incoming[to] = Some(path.clone());
                    pending.push(to);
                }
            }
        }
    }
    Ok(())
}

pub(in super::super) fn retire(t: &mut Tx) {
    let never = t.m.c_bool(false);
    require(t, never, |_| {});
}
