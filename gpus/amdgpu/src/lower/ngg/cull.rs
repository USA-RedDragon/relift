mod broadcast;
pub(super) mod payload;
use crate::Isa;
use crate::cfg::{Flow, Graph, vmem_wait_count};
pub use broadcast::{NggLdsBroadcast, ngg_lds_broadcast};
pub use payload::{NggLdsAccess, ngg_lds_payload};

#[derive(Clone, Copy, Default)]
struct Path {
    barrier: Option<usize>,
    pending: bool,
    read: bool,
}

impl Path {
    fn merge(self, slot: &mut Option<Self>) -> Option<()> {
        let other = slot.get_or_insert(self);
        if other.barrier != self.barrier {
            return None;
        }
        other.pending |= self.pending;
        other.read &= self.read;
        Some(())
    }
}

/// On a forward graph a common previous barrier at every join and exit
/// inductively proves a single rendezvous sequence. Access kind is shared
/// across the entire epoch: disjoint branch arms can run on different waves.
/// This orders issued accesses, not their addresses, active lanes or values.
pub(super) fn publication(graph: &Graph) -> Option<()> {
    let mut incoming = vec![None; graph.nodes.len()];
    *incoming.first_mut()? = Some(Path::default());
    let mut exit = None;
    let mut epoch = None;
    let mut writer = false;
    let mut allocation = false;
    let mut primitive = false;
    let mut position = false;
    for (at, node) in graph.nodes.iter().enumerate() {
        let mut path = incoming[at]?;
        let i = &node.inst;
        if i.isa != Isa::Ps5 || i.field("LDS") == Some(1) || i.field("GDS") == Some(1) {
            return None;
        }
        match i.name() {
            "DS_WRITE_B32" | "DS_READ_B32" => {
                let read = i.name() == "DS_READ_B32";
                if *epoch.get_or_insert(read) != read || (read && !writer) {
                    return None;
                }
                writer |= !read;
                path.pending = true;
                path.read |= read;
            }
            "S_WAITCNT" if vmem_wait_count(i).is_some() && i.raw[0] & 0x3f00 == 0 => {
                path.pending = false;
            }
            "S_BARRIER" if !path.pending && i.raw[0] & 0xffff == 0 => {
                path.barrier = Some(at);
                epoch = None;
            }
            "S_BARRIER" => return None,
            "EXP" | "S_SENDMSG" => {
                if path.pending || !path.read {
                    return None;
                }
                if i.name() == "S_SENDMSG" {
                    if i.raw[0] & 0xffff != 9 {
                        return None;
                    }
                    allocation = true;
                } else {
                    primitive |= i.field("TGT") == Some(20);
                    position |= i.field("TGT") == Some(12);
                }
            }
            _ if i.encoding().name == "ENC_DS" => return None,
            _ => {}
        }
        match node.flow {
            Flow::SetPc | Flow::SwapPc => return None,
            Flow::End if path.pending => return None,
            Flow::End => path.merge(&mut exit)?,
            flow => {
                for to in flow.successors() {
                    if to <= at {
                        return None;
                    }
                    path.merge(incoming.get_mut(to)?)?;
                }
            }
        }
    }
    (allocation && primitive && position).then_some(())
}

pub(super) const BROADCAST: &str = "NGG LDS launch unproved; wave-zero v5 broadcast";

pub(super) fn refusal(graph: &Graph) -> &'static str {
    match payload_check(graph) {
        Ok(()) => "NGG LDS launch unproved",
        Err(stop) => stop,
    }
}

/// The static launch check is only a prerequisite. A Wave32 AUTO draw,
/// no fast launch, one triangle and the cull predicate still need proof.
pub fn analyze_ngg_triangle(graph: &Graph, launch: Result<(), String>) -> String {
    if graph
        .nodes
        .iter()
        .any(|node| super::paths::store(&node.inst))
    {
        return "NGG guest-visible store".into();
    }
    if let Err(stop) = payload_check(graph) {
        return stop.into();
    }
    match launch {
        Err(stop) => stop,
        Ok(()) if ngg_lds_broadcast(graph).is_some() => BROADCAST.into(),
        Ok(()) => payload::triangle_stop(graph).into(),
    }
}

fn payload_check(graph: &Graph) -> Result<(), &'static str> {
    let mut vcc_read = false;
    if publication(graph).is_none() {
        Err("NGG LDS/repack unproved")
    } else if (3..=32)
        .step_by(3)
        .any(|n| payload::trace(graph, n, &mut vcc_read).is_some())
    {
        Ok(())
    } else if vcc_read {
        Err("NGG LDS VCC unproved")
    } else {
        Err("NGG LDS payload unproved")
    }
}
