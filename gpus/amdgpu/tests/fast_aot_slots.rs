use relift_gpu_amdgpu::lower::Options;
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::path::Path;

const MESSAGE: [u32; 2] = [0x887c6a10, 0xbf900009];

fn instructions(words: &[u32]) -> Vec<[u32; 2]> {
    words.iter().map(|&word| [word, 0x09080706]).collect()
}

const PRIM: u32 = 0xf8000941;
const POS: u32 = 0xf80008cf;
const LAST: u32 = 0xf80008df;
const PARAM: u32 = 0xf8000200;
const TRIANGLE: u32 = 2 | (1 << 10) | (2 << 20);

#[derive(Clone, Copy, PartialEq)]
enum Change {
    None,
    Short,
    MissingSend,
    DoubleSend,
    WrongWave,
    Early,
    Invisible(usize),
    Missing(usize),
    Extra,
    Duplicate,
    BadWord(u32),
    BadOr,
    Unready,
    OutOfRange,
    Primitive(u32),
}

struct Case {
    waves: u32,
    counts: [u32; 2],
    declared: [u32; 2],
    reserved: [u32; 2],
    exports: Vec<u32>,
    change: Change,
}

impl Default for Case {
    fn default() -> Self {
        Self {
            waves: 1,
            counts: [3, 1],
            declared: [128; 2],
            reserved: [128; 2],
            exports: vec![PRIM, POS],
            change: Change::None,
        }
    }
}

fn branch(m: &mut Module, condition: u32, body: impl FnOnce(&mut Module)) {
    let yes = m.id();
    let done = m.id();
    m.emit_void(op::SELECTION_MERGE, &[done, 0]);
    m.emit_void(op::BRANCH_CONDITIONAL, &[condition, yes, done]);
    m.emit_void(op::LABEL, &[yes]);
    body(m);
    m.emit_void(op::BRANCH, &[done]);
    m.emit_void(op::LABEL, &[done]);
}

fn prefix(count: u32) -> u64 {
    u64::MAX.checked_shr(64 - count.min(64)).unwrap_or(0)
}

impl Case {
    fn module(&self) -> Vec<u32> {
        let layout = Options::fast_slots(
            self.waves,
            self.declared,
            self.reserved,
            MESSAGE,
            &instructions(&self.exports),
        )
        .unwrap();
        assert_eq!(layout.words(), 7696);
        let mut m = Module::new();
        inst(&mut m.caps, op::CAPABILITY, &[1]);
        inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
        let uint = m.t_u32();
        let boolean = m.t_bool();
        let input = m.t_ptr(1, uint);
        let local = m.global(input, 1);
        m.deco(local, 11, &[29]);
        let array = m.t_runtime_array(uint);
        m.deco(array, 6, &[4]);
        let block = m.t_struct_unique(&[array]);
        m.deco(block, 2, &[]);
        m.member_deco(block, 0, 35, &[0]);
        let ptr = m.t_ptr(12, block);
        let scratch = m.global(ptr, 12);
        m.deco(scratch, 34, &[0]);
        m.deco(scratch, 33, &[3]);
        let main = m.id();
        let mut entry = vec![5, main];
        entry.extend(str_words("main"));
        entry.extend([local, scratch]);
        inst(&mut m.head, op::ENTRY_POINT, &entry);
        inst(
            &mut m.modes,
            op::EXECUTION_MODE,
            &[main, 17, self.waves, 1, 1],
        );
        let void = m.t_void();
        let sig = m.t_fn(void);
        m.emit_void(op::FUNCTION, &[void, main, 0, sig]);
        let start = m.id();
        m.emit_void(op::LABEL, &[start]);
        let fault_type = m.t_ptr(7, uint);
        let fault = m.id();
        let initial = m.c_u32(0);
        m.emit_void(op::VARIABLE, &[fault_type, fault, 7, initial]);
        let wave = m.emit(op::LOAD, uint, &[local]);
        let slots = layout.bind(scratch, wave, fault);
        let zero = m.c_u32(0);
        let leader = m.emit(op::I_EQUAL, boolean, &[wave, zero]);
        let send = |m: &mut Module| {
            let [v, p] = self.counts;
            let packed = match self.change {
                Change::BadWord(word) => word,
                _ => v | (p << 12),
            };
            let m0 = m.c_u32(packed);
            let mut operands = [
                m.c_u32(p << 12),
                m.c_u32(if self.change == Change::BadOr {
                    packed
                } else {
                    v
                }),
            ];
            if self.waves == 1 {
                operands.swap(0, 1);
            }
            let ready = m.c_bool(self.change != Change::Unready);
            slots.request(m, m0, operands, ready);
        };
        if self.change == Change::WrongWave {
            send(&mut m);
        } else if !matches!(
            self.change,
            Change::Early | Change::MissingSend | Change::Short
        ) {
            branch(&mut m, leader, send);
        }
        if self.change == Change::DoubleSend {
            branch(&mut m, leader, send);
        }
        for (plane, word) in self.exports.iter().copied().enumerate() {
            if self.change == Change::Short {
                break;
            }
            let count = self.counts[usize::from(plane == 0)];
            let mut masks = [prefix(count), prefix(count.saturating_sub(64))];
            if self.change == Change::Missing(plane) {
                masks[0] &= !1;
            }
            if self.change == Change::Extra && plane == 1 {
                masks[0] |= 1 << 63;
            }
            let exec = [0, 32].map(|shift| {
                let [a, b] = masks.map(|mask| m.c_u32((mask >> shift) as u32));
                m.select(uint, leader, a, b)
            });
            let visible = m.c_bool(self.change != Change::Invisible(plane));
            let issue = |m: &mut Module| {
                slots
                    .export(m, plane, exec, visible, |m, reg, lane| {
                        let component = reg - 6;
                        assert_ne!(word & (1 << component), 0);
                        if plane == 0 {
                            let regular = m.c_u32(match self.change {
                                Change::Primitive(value) => value,
                                Change::OutOfRange => 3,
                                _ => TRIANGLE,
                            });
                            let reverse = m.c_u32(2 | (1 << 20));
                            let odd = m.c_u32(1);
                            let second = m.emit(op::I_EQUAL, boolean, &[lane, odd]);
                            return m.select(uint, second, reverse, regular);
                        }
                        let base = m.c_u32(0x80000000 | (plane as u32) << 16 | component << 8);
                        let stride = m.c_u32(64);
                        let offset = m.emit(op::I_MUL, uint, &[wave, stride]);
                        let slot = m.emit(op::I_ADD, uint, &[offset, lane]);
                        m.emit(op::BITWISE_OR, uint, &[base, slot])
                    })
                    .unwrap();
            };
            issue(&mut m);
            if plane == 0 && self.change == Change::Early {
                branch(&mut m, leader, send);
            }
            if plane == 1 && self.change == Change::Duplicate {
                issue(&mut m);
            }
        }
        let ptr = m.t_ptr(12, uint);
        let status = m.emit(op::ACCESS_CHAIN, ptr, &[scratch, zero, wave]);
        let value = m.emit(op::LOAD, uint, &[fault]);
        m.emit_void(op::STORE, &[status, value]);
        let group = m.c_u32(2);
        let semantics = m.c_u32(0x148);
        m.emit_void(op::CONTROL_BARRIER, &[group, group, semantics]);
        branch(&mut m, leader, |m| {
            slots.validate(m);
            let combined = m.emit(op::LOAD, uint, &[fault]);
            let offset = m.c_u32(10);
            let group_fault = m.emit(op::ACCESS_CHAIN, ptr, &[scratch, zero, offset]);
            m.emit_void(op::STORE, &[group_fault, combined]);
        });
        m.emit_void(op::RETURN, &[]);
        m.emit_void(op::FUNCTION_END, &[]);
        m.finish()
    }

    fn run(&self, name: &str) -> Vec<u32> {
        let spv = self.module();
        let env = Env {
            uniforms: [((0, 3), 0x10000)].into_iter().collect(),
            denorm: Denorm::Preserve,
            canonical_nan: false,
            mul_zero_positive: false,
            arrays: Default::default(),
            io: Default::default(),
            images: Default::default(),
            log_stores: false,
            local_id: [0; 3],
            group_id: [0; 3],
            local_index: 0,
            subgroup_size: 1,
            fold_identity: false,
        };
        let words = if self.change == Change::Short {
            16
        } else {
            7696
        };
        let mut init = vec![0; words * 4];
        init.extend([0xa5; 16]);
        let mem = Memory {
            regions: vec![(0x10000, init)],
        };
        let result = run_workgroup(
            &spv,
            &env,
            &Memory { regions: vec![] },
            mem,
            [self.waves, 1, 1],
            1,
            4_000_000,
        )
        .unwrap();
        assert!(result.notes.is_empty(), "{name}: {:?}", result.notes);
        let bytes = &result.mem.regions[0].1;
        assert_eq!(&bytes[words * 4..], &[0xa5; 16]);
        if let Some(dir) = std::env::var_os("RELIFT_SLOTS_FIXTURES") {
            let path = Path::new(&dir).join(name);
            let code: Vec<u8> = spv.iter().flat_map(|x| x.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path.with_extension("spv"), &code).unwrap();
            relift_cache::write_if_changed(&path.with_extension("raw"), bytes).unwrap();
        }
        bytes
            .as_chunks::<4>()
            .0
            .iter()
            .map(|word| u32::from_le_bytes(*word))
            .collect()
    }

    fn exact(&self, name: &str) {
        let actual = self.run(name);
        let mut expected = vec![0; 7696];
        expected.extend([0xa5a5a5a5; 4]);
        expected[4] = 1;
        expected[6] = self.counts[0];
        expected[8] = self.counts[1];
        for (plane, word) in self.exports.iter().enumerate() {
            let en = word & 15;
            for slot in 0..128 {
                let physical = plane + usize::from(plane >= 2 && self.exports[1] == POS);
                let at = 16 + 640 * physical + 5 * slot;
                expected[at] = 0;
                if slot >= self.counts[usize::from(plane == 0)] as usize {
                    continue;
                }
                expected[at] = en;
                for c in 0..4 {
                    if en & (1 << c) != 0 {
                        expected[at + 1 + c] = if plane == 0 {
                            if slot % 64 == 1 { 0x00100002 } else { TRIANGLE }
                        } else {
                            0x80000000 | (plane as u32) << 16 | (c as u32) << 8 | slot as u32
                        };
                    }
                }
            }
        }
        for (i, (a, b)) in actual.iter().zip(expected).enumerate() {
            assert_eq!(*a, b, "{name} scratch word {i}");
        }
    }

    fn rejects(&self, name: &str, bit: u32) {
        let out = self.run(name);
        let bit = bit << 24;
        assert_eq!(out[10] & bit, bit, "{name} missing sticky fault {bit}");
    }
}

#[test]
fn exact_slots() {
    Case::default().exact("partial");
    Case {
        counts: [0, 0],
        ..Case::default()
    }
    .exact("zero");
    Case {
        waves: 2,
        change: Change::Invisible(1),
        ..Case::default()
    }
    .exact("inactive");
    Case {
        counts: [64, 64],
        ..Case::default()
    }
    .exact("single_limit");
    Case {
        waves: 2,
        counts: [67, 65],
        exports: vec![PRIM, POS, PARAM | 7],
        ..Case::default()
    }
    .exact("cross");
    let mut exports = vec![PRIM, POS ^ 0x800, LAST];
    exports.extend((0..9).map(|n| PARAM | (n << 4) | if n == 8 { 1 } else { 15 }));
    Case {
        waves: 2,
        counts: [128; 2],
        exports,
        ..Case::default()
    }
    .exact("full");
}

#[test]
fn request_faults() {
    for (name, change, bit) in [
        ("absent", Change::MissingSend, 1),
        ("twice", Change::DoubleSend, 1),
        ("illegal", Change::WrongWave, 1),
        ("early", Change::Early, 4),
        ("bit10", Change::BadWord(0x1403), 2),
        ("bit11", Change::BadWord(0x1803), 2),
        ("bit23", Change::BadWord(0x801003), 2),
        ("mismatch", Change::BadWord(0x1004), 2),
        ("overlap", Change::BadOr, 2),
        ("not_ready", Change::Unready, 2),
    ] {
        Case {
            waves: 2,
            change,
            ..Case::default()
        }
        .rejects(name, bit);
    }
    for (name, counts) in [
        ("no_v", [0, 1]),
        ("no_p", [1, 0]),
        ("wave_v", [65, 1]),
        ("wave_p", [3, 65]),
    ] {
        Case {
            counts,
            ..Case::default()
        }
        .rejects(name, 2);
    }
    for (name, counts) in [("over_v", [129, 1]), ("over_p", [3, 129])] {
        Case {
            waves: 2,
            counts,
            ..Case::default()
        }
        .rejects(name, 2);
    }
    for (name, limits) in [("vertex", [2, 1]), ("triangle", [3, 0])] {
        Case {
            declared: limits,
            ..Case::default()
        }
        .rejects(&format!("declared_{name}"), 2);
        Case {
            reserved: limits,
            ..Case::default()
        }
        .rejects(&format!("reserved_{name}"), 2);
    }
}

#[test]
fn export_faults() {
    for (name, change, bit) in [
        ("short", Change::Short, 32),
        ("duplicate", Change::Duplicate, 16),
        ("hole", Change::Missing(1), 32),
        ("extra", Change::Extra, 32),
        ("null", Change::Primitive(1 << 31), 64),
        ("flags", Change::Primitive(1 << 30), 64),
        ("index", Change::OutOfRange, 128),
    ] {
        Case {
            change,
            ..Case::default()
        }
        .rejects(name, bit);
    }
    for plane in 0..4 {
        let mut case = Case {
            waves: 2,
            counts: [65; 2],
            exports: vec![PRIM, POS ^ 0x800, LAST, PARAM | 3],
            change: Change::Invisible(plane),
            ..Case::default()
        };
        case.rejects(&format!("visibility_{plane}"), 8);
        case.change = Change::Missing(plane);
        case.rejects(&format!("missing_{plane}"), 32);
    }
}

#[test]
fn exact_layout() {
    for words in [
        vec![POS, PRIM],
        vec![PRIM, POS | 0x400],
        vec![PRIM, POS, LAST],
        vec![PRIM, POS, PARAM],
        vec![PRIM, POS, PARAM | 0x11],
    ] {
        assert!(
            Options::fast_slots(1, [128; 2], [128; 2], MESSAGE, &instructions(&words)).is_err()
        );
    }
    for bad in [[0x887b6a10, MESSAGE[1]], [MESSAGE[0], 0xbf900008]] {
        assert!(
            Options::fast_slots(1, [128; 2], [128; 2], bad, &instructions(&[PRIM, POS])).is_err()
        );
    }
    for waves in [0, 3] {
        assert!(
            Options::fast_slots(
                waves,
                [128; 2],
                [128; 2],
                MESSAGE,
                &instructions(&[PRIM, POS])
            )
            .is_err()
        );
    }
}
