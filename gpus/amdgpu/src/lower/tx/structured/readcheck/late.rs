use super::{
    Buffered, CheckedBuffer, Directory, Graph, Options, Proof, Res, Tx, View, buffers, build, stop,
};
use crate::cfg::{WaveSize, scalar_writes};

impl CheckedBuffer {
    /// Private checked attempts only. Unlike the frozen directory API, no
    /// backing may be fetched until a real invocation reports that use.
    /// Append one 14-word record per recipe to binding 136 after all byte
    /// slots: state (0 unknown, 1 ready, 2 invalid), epoch lo/hi, attempt,
    /// graph site, root version, four descriptor words, four directory words.
    /// Unknown records are zero. A miss at 135 is [1, 2, epoch lo/hi,
    /// attempt, graph site, six zeros]. Reconstruct from the frozen recipe
    /// and validated inputs, never from a shader address. Repack each retry.
    /// Keep 134 valid even on a miss. Only ready entries authorize access;
    /// faulted or requesting attempts must never publish their outputs.
    pub fn lower_on_demand(words: &[u32], options: &Options) -> Res<Buffered> {
        build(words, options, Directory::OnDemand, false, None, None)
    }
}

impl Proof {
    pub(super) fn late_buffers(&mut self, graph: &Graph, options: &Options) -> Res<()> {
        let wave = if options.wave64 {
            WaveSize::Wave64
        } else {
            WaveSize::Wave32
        };
        let mut pred = vec![Vec::new(); graph.nodes.len()];
        let mut writes = Vec::with_capacity(graph.nodes.len());
        for (n, node) in graph.nodes.iter().enumerate() {
            for j in node.flow.successors() {
                pred[j].push(n);
            }
            let i = &node.inst;
            let mask = if let Some((index, dst)) = self.reads[n] {
                ((1u128 << self.sites[index as usize].words) - 1) << dst
            } else if buffers::vector(i) || i.name() == "EXP" {
                0
            } else if let Some(data) = super::super::scalar::decode(i) {
                data.writes
            } else {
                scalar_writes(i, wave)
            };
            if mask & (3 << self.sites[0].root) != 0 {
                return Err(stop("checked buffer mutable root"));
            }
            writes.push(mask);
        }
        for (site, node) in graph.nodes.iter().enumerate() {
            let i = &node.inst;
            if !buffers::vector(i) {
                continue;
            }
            let descriptor = buffers::decode(i)?.root;
            if self.buffers.len() == 16 {
                return Err(stop("checked buffer slot limit"));
            }
            let source = self.reaching(graph, &pred, &writes, site, descriptor, options)?;
            let (kind, end) = crate::lower::vmem::pixel_buffer_layout(i);
            self.buffers.push(CheckedBuffer {
                site,
                descriptor,
                source,
                kind,
                end,
            });
        }
        Ok(())
    }

    fn reaching(
        &self,
        graph: &Graph,
        pred: &[Vec<usize>],
        writes: &[u128],
        site: usize,
        descriptor: u32,
        options: &Options,
    ) -> Res<Option<(u32, u32)>> {
        let mask = 15u128 << descriptor;
        let mut pending = vec![(site, false)];
        let mut seen = vec![[false; 2]; pred.len()];
        let mut source: Option<Option<(u32, u32)>> = None;
        while let Some((n, waited)) = pending.pop() {
            if std::mem::replace(&mut seen[n][usize::from(waited)], true) {
                continue;
            }
            if n == 0 {
                if descriptor + 4 > options.user_sgprs {
                    return Err(stop("checked buffer unavailable descriptor"));
                }
                if source.replace(None).is_some_and(|old| old.is_some()) {
                    return Err(stop("checked buffer changing descriptor"));
                }
            }
            for &p in &pred[n] {
                let i = &graph.nodes[p].inst;
                if writes[p] & mask == 0 {
                    let wait = i.name() == "S_WAITCNT" && i.raw[0] & 0x3f00 == 0;
                    pending.push((p, waited || wait));
                    continue;
                }
                let Some((index, dst)) = self.reads[p] else {
                    return Err(stop("checked buffer modified descriptor"));
                };
                if writes[p] & mask != mask {
                    return Err(stop("checked buffer split descriptor"));
                }
                if !waited {
                    return Err(stop("checked buffer pending descriptor"));
                }
                let tuple = Some((index, descriptor - dst));
                if source.replace(tuple).is_some_and(|old| old != tuple) {
                    return Err(stop("checked buffer changing descriptor"));
                }
            }
        }
        source.ok_or_else(|| stop("checked buffer no reaching descriptor"))
    }
}

impl View<'_> {
    pub(super) fn authorize_buffer(&self, t: &mut Tx, slot: u32, valid: u32) {
        let index = slot as usize;
        let recipe = self.proof.buffers[index];
        self.descriptions(t, index..index + 1, valid, |t, _| {
            let mut words = [0; 8];
            for (k, word) in words[..4].iter_mut().enumerate() {
                *word = t.sreg(recipe.descriptor + k as u32);
            }
            words[4..].copy_from_slice(&buffers::entry(t, slot));
            (recipe.site, words)
        });
    }
}
