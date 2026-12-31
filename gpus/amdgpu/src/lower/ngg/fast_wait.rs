//! Wave64 retirement only. This does not establish instruction support,
//! defined operands, immutable input ownership, LDS phases or allocation
//! visibility. Check those independently before synchronous emission.

use super::fast_admit::{Cache, Failure, arithmetic};
use super::fast_graph::OrdinaryGraph;
use crate::Inst;
use crate::lower::normalize_pixel_wait;
use crate::lower::tx::{EXEC_LO, VCC_LO};
use std::collections::{BTreeMap, BTreeSet};

type Check<T = ()> = Result<T, &'static str>;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum Word {
    S(u32),
    V(u32),
    Store,
    Message,
}

use Word::{Message, S, Store, V};

/// RDNA 2 §§2.1, 3.3, 4.4, 11.4. Store the minimum number of younger
/// same-type issues for each dependency, not the total queue length.
/// Absent on a predecessor means no obligation there. An issue contributes
/// once even with multiple destinations, empty EXEC or two Wave64 passes.
#[derive(Clone, Default, Eq, PartialEq)]
struct Ordered(BTreeMap<Word, u8>);

impl Ordered {
    fn merge(&mut self, other: &Self) {
        for (&word, &age) in &other.0 {
            self.0
                .entry(word)
                .and_modify(|here| *here = age.min(*here))
                .or_insert(age);
        }
    }

    fn issue(&mut self, words: &[Word]) {
        for age in self.0.values_mut() {
            *age = age.saturating_add(1);
        }
        self.0.extend(words.iter().map(|&word| (word, 0)));
    }

    fn wait(&mut self, limit: u8) {
        self.0.retain(|_, age| *age < limit);
    }
}

#[derive(Clone, Default, Eq, PartialEq)]
struct Pending {
    vm: Ordered,
    lds: Ordered,
    messages: Ordered,
    scalar: BTreeSet<Word>,
    exports: [Ordered; 3],
}

impl Pending {
    fn merge(&mut self, other: &Self) {
        self.vm.merge(&other.vm);
        self.lds.merge(&other.lds);
        self.messages.merge(&other.messages);
        self.scalar.extend(&other.scalar);
        for (here, incoming) in self.exports.iter_mut().zip(&other.exports) {
            here.merge(incoming);
        }
    }

    /// A bound on the sum also bounds each constituent. Different types
    /// never advance one another. SMEM can even return parts of one load
    /// separately (§7.3). All-ones fields give no new evidence.
    fn wait(&mut self, i: &Inst) {
        let vm = crate::cfg::vmem_wait_count(i).unwrap() as u8;
        let lgkm = ((i.raw[0] >> 8) & 63) as u8;
        let exp = ((i.raw[0] >> 4) & 7) as u8;
        if vm != 63 {
            self.vm.wait(vm);
        }
        if lgkm != 63 {
            self.lds.wait(lgkm);
            self.messages.wait(lgkm);
            if lgkm == 0 {
                self.scalar.clear();
            }
        }
        if exp != 7 {
            for queue in &mut self.exports {
                queue.wait(exp);
            }
        }
    }

    fn memory(&self, effect: &Effect) -> Check {
        for word in &effect.read {
            if self.vm.0.contains_key(word) {
                return Err("vmRead");
            }
            if self.lds.0.contains_key(word) {
                return Err("ldsRead");
            }
            if self.scalar.contains(word) {
                return Err("scalarRead");
            }
        }
        for word in &effect.write {
            if self.vm.0.contains_key(word) {
                return Err("vmOverwrite");
            }
            if self.lds.0.contains_key(word) {
                return Err("ldsOverwrite");
            }
            if self.scalar.contains(word) {
                return Err("scalarOverwrite");
            }
        }
        match effect.issue {
            Issue::Barrier if self.lds.0.contains_key(&Store) => Err("ldsStoreBarrier"),
            Issue::Send if self.messages.0.contains_key(&Message) => Err("messageOverlap"),
            _ => Ok(()),
        }
    }

    fn export(&self, effect: &Effect) -> Check {
        for word in &effect.write {
            if self.exports.iter().any(|q| q.0.contains_key(word)) {
                return Err(match word {
                    S(_) => "exportExec",
                    _ => "exportVector",
                });
            }
        }
        Ok(())
    }

    fn step(&mut self, effect: &Effect) {
        match effect.issue {
            Issue::Vm => self.vm.issue(&effect.write),
            Issue::Scalar => self.scalar.extend(&effect.write),
            Issue::Read => self.lds.issue(&effect.write),
            Issue::Write => self.lds.issue(&[Store]),
            Issue::Send => self.messages.issue(&[Message]),
            Issue::Export(class) => self.exports[class].issue(&effect.read),
            Issue::Wait(i) => self.wait(&i),
            Issue::None | Issue::Barrier | Issue::End => {}
        }
    }
}

/// Check every edge, including paths whose predicates may be correlated.
/// No register read or clobber may precede guaranteed completion. The
/// synchronous emitter must keep every read and its fault checks at issue.
/// At END no instruction can observe an outstanding destination: exports
/// checked their sources at issue and protected them against later writes.
/// Other successors still carry the dependency. LDS stores must drain.
pub fn prove(graph: &OrdinaryGraph<'_>) -> Check {
    inspect(graph).map_err(|error| error.code)
}

/// Like `prove`, retaining the conditional emitter's diagnostic on refusal.
pub fn prove_detailed(graph: &OrdinaryGraph<'_>) -> Result<(), String> {
    inspect(graph).map_err(|error| error.to_string())
}

fn inspect(graph: &OrdinaryGraph<'_>) -> Result<(), Failure> {
    let mut cache = Cache::default();
    let nodes = &graph.graph().nodes;
    graph.converge(Pending::merge, |incoming| {
        let mut memory = Ok(());
        let mut export = Ok(());
        for (index, node) in nodes.iter().enumerate() {
            let mut state = incoming[index]
                .take()
                .ok_or("FAST missing wait predecessor")?;
            let effect = match Effect::decode(node.inst, &mut cache, graph.store_capacity.is_some())
            {
                Ok(effect) => effect,
                Err(reason) => {
                    memory?;
                    return Err(reason);
                }
            };
            memory = memory.and_then(|()| state.memory(&effect));
            export = export.and_then(|()| state.export(&effect));
            state.step(&effect);
            if matches!(effect.issue, Issue::End) && state.lds.0.contains_key(&Store) {
                memory = memory.and(Err("ldsStoreEnd"));
            }
            for next in node.flow.successors() {
                incoming[next]
                    .get_or_insert_with(Pending::default)
                    .merge(&state);
            }
        }
        memory.and(export).map_err(Failure::from)
    })
}

#[derive(Default)]
enum Issue {
    #[default]
    None,
    Vm,
    Scalar,
    Read,
    Write,
    Send,
    Export(usize),
    Wait(Inst),
    Barrier,
    End,
}

#[derive(Default)]
struct Effect {
    read: Vec<Word>,
    write: Vec<Word>,
    issue: Issue,
}

const UNKNOWN: &str = "unknownEffect";

impl Effect {
    fn decode(mut i: Inst, cache: &mut Cache, log: bool) -> Result<Self, Failure> {
        let mut e = Self::default();
        normalize_pixel_wait(&mut i).map_err(|_| "waitEncoding")?;
        if i.name() == "S_WAITCNT" {
            e.issue = Issue::Wait(i);
            return Ok(e);
        }
        if log && let Ok(site) = crate::lower::tx::fast_store::Site::parse(&i) {
            use crate::lower::Register;
            e.read.extend(site.reads().filter_map(|r| match r {
                Register::Scalar(n) => Some(S(n)),
                Register::Vector(n) => Some(V(n)),
                Register::Scc => None,
            }));
            return Ok(e);
        }
        let global = i.encoding().name == "ENC_FLAT_GLBL";
        if global || arithmetic(&i) || super::fast_aot::image(&i) {
            use crate::lower::Register;
            let image;
            let mut load;
            let row = if global {
                load = crate::lower::RegisterAccess::default();
                crate::lower::tx::fast_global::Load::parse(&i)?.record(&mut load);
                e.issue = Issue::Vm;
                &load
            } else if super::fast_aot::image(&i) {
                e.issue = Issue::Vm;
                image = super::fast_aot::observe_form(&i).map_err(|reason| Failure {
                    code: UNKNOWN,
                    detail: Some(reason),
                })?;
                &image
            } else {
                &cache
                    .admit(&i)
                    .map_err(|error| Failure {
                        code: UNKNOWN,
                        detail: Some(error.to_string()),
                    })?
                    .row
            };
            let word = |reg| match reg {
                Register::Scalar(s) => Some(S(s)),
                Register::Vector(v) => Some(V(v)),
                Register::Scc => None,
            };
            e.read.extend(row.read.iter().copied().filter_map(word));
            e.write.extend(row.write.iter().copied().filter_map(word));
            return Ok(e);
        }
        match i.name() {
            "S_ENDPGM" => e.issue = Issue::End,
            "S_BARRIER" => e.issue = Issue::Barrier,
            "S_SENDMSG" if i.raw[0] & 0xffff == 9 => {
                e.read.push(S(124));
                e.issue = Issue::Send;
            }
            "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => e.source(VCC_LO, 2),
            "S_NOP" | "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_EXECZ"
            | "S_CBRANCH_EXECNZ" => {}
            "EXP" => e.export(&i)?,
            "DS_READ_B32" | "DS_WRITE_B32" if i.field("GDS") == Some(0) => {
                e.read.push(V(i.raw[1] & 255));
                if i.name() == "DS_READ_B32" {
                    e.write.push(V(i.raw[1] >> 24));
                    e.issue = Issue::Read;
                } else {
                    e.read.push(V((i.raw[1] >> 8) & 255));
                    e.issue = Issue::Write;
                }
            }
            _ if i.encoding().name == "ENC_SMEM" => e.smem(&i)?,
            _ if matches!(i.encoding().name, "ENC_MUBUF" | "ENC_MTBUF") => e.buffer(&i)?,
            _ => return Err(UNKNOWN.into()),
        }
        Ok(e)
    }

    fn source(&mut self, code: u32, width: u32) {
        match code {
            0..=127 => self.read.extend((code..code + width).map(S)),
            251 => self.source(VCC_LO, 2),
            256..=511 => self.read.push(V(code - 256)),
            _ => {}
        }
    }

    fn smem(&mut self, i: &Inst) -> Check {
        let (base, suffix) = if let Some(s) = i.name().strip_prefix("S_BUFFER_LOAD_") {
            (4, s)
        } else {
            (2, i.name().strip_prefix("S_LOAD_").ok_or(UNKNOWN)?)
        };
        let width = match suffix {
            "DWORD" => 1,
            "DWORDX2" => 2,
            "DWORDX4" => 4,
            "DWORDX8" => 8,
            "DWORDX16" => 16,
            _ => return Err(UNKNOWN),
        };
        let dst = i.field("SDATA").ok_or(UNKNOWN)?;
        if dst + width > VCC_LO + 2 {
            return Err("scalarSpan");
        }
        self.source(2 * i.field("SBASE").ok_or(UNKNOWN)?, base);
        self.source(i.field("SOFFSET").ok_or(UNKNOWN)?, 1);
        self.write.extend((dst..dst + width).map(S));
        self.issue = Issue::Scalar;
        Ok(())
    }

    /// RDNA 2 ISA §§3.3, 11.1–11.4: VM_CNT orders both MUBUF and MTBUF loads.
    fn buffer(&mut self, i: &Inst) -> Check {
        if i.field("TFE") != Some(0) || i.field("LDS") == Some(1) {
            return Err("bufferControls");
        }
        let width = match i.name() {
            "TBUFFER_LOAD_FORMAT_X" => 1,
            "TBUFFER_LOAD_FORMAT_XY" => 2,
            "TBUFFER_LOAD_FORMAT_XYZ" => 3,
            "TBUFFER_LOAD_FORMAT_XYZW" => 4,
            name => crate::lower::tx::fast_buffer::width(name).ok_or(UNKNOWN)?,
        };
        let addr = i.field("VADDR").ok_or(UNKNOWN)?;
        let count = i.field("OFFEN").ok_or(UNKNOWN)? + i.field("IDXEN").ok_or(UNKNOWN)?;
        let dst = i.field("VDATA").ok_or(UNKNOWN)?;
        if addr + count > 256 || dst + width > 256 {
            return Err("vectorSpan");
        }
        self.source(4 * i.field("SRSRC").ok_or(UNKNOWN)?, 4);
        self.source(i.field("SOFFSET").ok_or(UNKNOWN)?, 1);
        self.read.extend((addr..addr + count).map(V));
        self.write.extend((dst..dst + width).map(V));
        self.issue = Issue::Vm;
        Ok(())
    }

    fn export(&mut self, i: &Inst) -> Check {
        let class = match i.raw[0] >> 4 & 63 {
            12..=16 => 0,
            20 => 1,
            32..=63 => 2,
            _ => return Err("exportType"),
        };
        if i.raw[0] & 0x400 != 0 {
            return Err("exportCompressed");
        }
        self.source(EXEC_LO, 2);
        for (channel, reg) in i.raw[1].to_le_bytes().into_iter().enumerate() {
            if i.raw[0] & (1 << channel) != 0 {
                self.read.push(V(reg.into()));
            }
        }
        self.issue = Issue::Export(class);
        Ok(())
    }
}
