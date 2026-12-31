use relift_gpu_amdgpu::lower::Options;
use relift_gpu_nv::spirv::{Module, inst, op, str_words};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::HashMap;
use std::path::PathBuf;

const BASE: [u64; 4] = [0x10000, 0x20000, 0x30000, 0x40000];
const PRIM: usize = 16;
const POS: usize = 656;
const GUARD: u32 = 0xdec0_adde;
const WORDS: usize = 7696;

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|word| word.to_le_bytes()).collect()
}

fn fixture(name: &str, ext: &str, data: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_COMMIT_FIXTURES") {
        let path = PathBuf::from(dir).join(name).with_extension(ext);
        relift_cache::write_if_changed(&path, &bytes(data)).unwrap();
    }
}

struct Scene {
    waves: u32,
    requests: [[u32; 4]; 2],
    scratch: Vec<u32>,
    publication: Vec<u32>,
}

impl Scene {
    fn new(waves: u32, vertices: u32, triangles: u32) -> Self {
        let mut scratch = vec![0; WORDS];
        let mut publication = vec![GUARD; 901];
        for k in 0..vertices as usize {
            let xy = match k {
                0 => [-1.0_f32, -1.0],
                1 => [0.0, -1.0],
                2 => [-1.0, 1.0],
                _ => [0.0, 1.0],
            };
            let p = [xy[0], xy[1], k as f32 / 256.0, 1.0].map(f32::to_bits);
            let i = POS + 5 * k;
            scratch[i] = 15;
            scratch[i + 1..i + 5].copy_from_slice(&p);
            publication[k * 4..k * 4 + 4].copy_from_slice(&p);
        }
        for k in 0..triangles as usize {
            let last = vertices - 1;
            let [a, b, c] = match k {
                0 => [0, 1, 2],
                1 => [2, 1, last],
                _ => [last, last, 0],
            };
            let i = PRIM + 5 * k;
            scratch[i] = 1;
            scratch[i + 1] = a | (b << 10) | (c << 20);
            let dst = 512 + 3 * k;
            publication[dst..dst + 3].copy_from_slice(&[a, b, c]);
        }
        publication[896..].copy_from_slice(&[3 * triangles, 1, 0, 0, 0]);
        Self {
            waves,
            requests: [[1, vertices, triangles, 0], [0; 4]],
            scratch,
            publication,
        }
    }

    fn inputs(&self) -> Vec<u32> {
        let len = 48 + 98 * self.waves as usize;
        let mut abi = vec![0; len];
        abi[42..48].copy_from_slice(&[1, len as u32, self.waves, 7, 0xc0, 1]);
        for (id, w) in abi[48..].as_chunks_mut::<98>().0.iter_mut().enumerate() {
            let n = id as u32;
            w[..10].copy_from_slice(&[127, n, n << 24, 1, 0, 0, 0, 0, 127, 127]);
            w[10..17].copy_from_slice(&[8, 9, 10, 11, 12, 13, 14]);
            w[21..25].copy_from_slice(&self.requests[id]);
            w[32] = 1;
            w[34] = 47 + n;
        }
        abi
    }

    fn check(mut self, name: &str, reason: u32) {
        let code = Options::fast_commit_audit(self.waves).unwrap();
        let abi = self.inputs();
        let mut want = self.scratch.clone();
        if want.len() >= 16 {
            for n in 0..self.waves as usize {
                let [sent, vertices, triangles, fault] = self.requests[n];
                if want.len() < WORDS {
                    want[n] = 512;
                } else {
                    want[n] = fault << 24;
                    want[2 + n] = u32::from(fault == 0);
                    want[4 + n] = sent;
                    want[6 + n] = vertices;
                    want[8 + n] = triangles;
                }
            }
            want[10] = reason;
            want[11] = if reason == 0 { 1 } else { 2 };
        }
        if reason != 0 {
            self.publication.fill(GUARD);
        }
        for (ext, data) in [
            ("spv", &code),
            ("abi", &abi),
            ("in", &self.scratch),
            ("want", &want),
            ("pub", &self.publication),
        ] {
            fixture(name, ext, data);
        }
        let env = Env {
            denorm: Denorm::Preserve,
            canonical_nan: false,
            mul_zero_positive: false,
            uniforms: HashMap::from([
                ((0, 0), BASE[0]),
                ((0, 1), BASE[1]),
                ((0, 2), BASE[2]),
                ((0, 3), BASE[3]),
            ]),
            arrays: HashMap::new(),
            io: HashMap::new(),
            images: HashMap::new(),
            log_stores: true,
            local_id: [0; 3],
            group_id: [0; 3],
            local_index: 0,
            subgroup_size: 1,
            fold_identity: false,
        };
        let inputs = [
            abi,
            vec![GUARD],
            vec![GUARD; self.publication.len()],
            self.scratch,
        ];
        let mem = Memory {
            regions: BASE
                .into_iter()
                .zip(inputs.iter().map(|v| bytes(v)))
                .collect(),
        };
        let done = run_workgroup(
            &code,
            &env,
            &Memory { regions: vec![] },
            mem,
            [self.waves, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
        let writes: Vec<_> = done
            .stores
            .iter()
            .filter(|s| (BASE[2]..BASE[3]).contains(&s.addr))
            .collect();
        if reason != 0 {
            assert!(writes.is_empty(), "{name}: publication before validation");
        } else {
            assert!(writes.iter().all(|s| s.invocation == 0 && s.bytes == 4));
            assert_eq!(
                writes.last().unwrap().addr,
                BASE[2] + 896 * 4,
                "{name}: count last"
            );
            let leader = done.stores.iter().rfind(|s| s.invocation == 0).unwrap();
            assert_eq!(leader.addr, BASE[3] + 11 * 4, "{name}: status last");
        }
        for (binding, expected) in [&inputs[0], &inputs[1], &self.publication, &want]
            .into_iter()
            .enumerate()
        {
            let got = &done.mem.regions[binding].1;
            assert_eq!(got.len(), expected.len() * 4);
            for (k, word) in got.as_chunks::<4>().0.iter().enumerate() {
                assert_eq!(
                    u32::from_le_bytes(*word),
                    expected[k],
                    "{name} binding {binding} word {k}"
                );
            }
        }
    }
}

#[test]
fn positions_and_ordered_indices() {
    Scene::new(1, 4, 3).check("one", 0);
    let mut two = Scene::new(2, 65, 3);
    two.requests.swap(0, 1);
    two.check("two", 0);
    Scene::new(2, 128, 128).check("full", 0);
    Scene::new(2, 0, 0).check("empty", 0);
}

#[test]
fn last_index_is_transactional() {
    let mut scene = Scene::new(2, 128, 128);
    scene.scratch[PRIM + 127 * 5 + 1] |= 128 << 20;
    scene.check("bad_last", 128);
}

#[test]
fn failures_leave_publication_untouched() {
    for (name, word, value, reason) in [
        ("missing", POS + 64 * 5, 0, 32),
        ("extra", PRIM + 3 * 5, 1, 32),
        ("partial", POS, 7, 32),
        ("null", PRIM + 1, 1 << 31, 64),
        ("flag", PRIM + 1, 1 << 30, 64),
        ("pos1", 1296, 15, 256),
        ("param8", 7691, 1, 512),
    ] {
        let mut scene = Scene::new(2, 65, 3);
        scene.scratch[word] = value;
        scene.check(name, reason);
    }
    let mut duplicate = Scene::new(2, 65, 3);
    duplicate.requests[1][3] = 1;
    duplicate.check("fault_second", 6);
    let mut twice = Scene::new(2, 65, 3);
    twice.requests[1] = twice.requests[0];
    twice.check("two_senders", 8);
    let mut none = Scene::new(1, 0, 0);
    none.requests[0][0] = 0;
    none.check("no_sender", 8);
    let mut stray = Scene::new(2, 0, 0);
    stray.requests[1][2] = 3;
    stray.check("stray", 16);
    Scene::new(1, 4, 0).check("uneven", 16);
    Scene::new(1, 65, 3).check("too_many_vertices", 16);
    Scene::new(1, 4, 65).check("too_many_triangles", 16);
    let mut short = Scene::new(1, 4, 3);
    short.publication.truncate(900);
    short.check("short_output", 1);
    for (name, len) in [("short_scratch", 16), ("no_header", 12)] {
        let mut scene = Scene::new(2, 4, 3);
        scene.scratch.truncate(len);
        scene.check(name, 1);
    }
}

#[test]
fn final_barrier_covers_storage_and_shared_memory() {
    for waves in [1, 2] {
        let code = Options::fast_commit_audit(waves).unwrap();
        let mut words = &code[5..];
        let mut constants = HashMap::new();
        let mut barriers = Vec::new();
        while let Some(&word) = words.first() {
            let (i, rest) = words.split_at((word >> 16) as usize);
            words = rest;
            match word as u16 {
                op::CONSTANT => {
                    constants.insert(i[2], i[3]);
                }
                op::CONTROL_BARRIER => {
                    barriers.push([i[1], i[2], i[3]].map(|id| constants[&id]));
                }
                _ => {}
            }
        }
        assert!(barriers.len() >= 2);
        assert_eq!(barriers.last(), Some(&[2, 2, 0x148]));
    }
}

#[test]
fn v1_reader_has_no_extra_links() {
    for (version, pos1, params, why) in [
        (2, false, 0, "version"),
        (1, true, 0, "POS1"),
        (1, false, 9, "PARAM"),
    ] {
        let err = Options::fast_commit_reader(version, pos1, params).unwrap_err();
        assert!(err.to_string().contains(why));
    }
    let reader = Options::fast_commit_reader(1, false, 0).unwrap();
    fixture("reader", "spv", &reader);
    fixture("red", "spv", &red());
}

fn red() -> Vec<u32> {
    let mut m = Module::new();
    let f = m.t_f32();
    let vec4 = m.t_vec(f, 4);
    let output = m.t_ptr(3, vec4);
    let color = m.global(output, 3);
    m.deco(color, 30, &[0]);
    let main = m.id();
    inst(&mut m.caps, op::CAPABILITY, &[1]);
    inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
    let mut entry = vec![4, main];
    entry.extend(str_words("main"));
    entry.push(color);
    inst(&mut m.head, op::ENTRY_POINT, &entry);
    inst(&mut m.modes, op::EXECUTION_MODE, &[main, 7]);
    let void = m.t_void();
    let signature = m.t_fn(void);
    let label = m.id();
    let zero = m.c_f32(0);
    let one = m.c_f32(1.0_f32.to_bits());
    let red = m.c_composite(vec4, &[one, zero, zero, one]);
    m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
    m.emit_void(op::LABEL, &[label]);
    m.emit_void(op::STORE, &[color, red]);
    m.emit_void(op::RETURN, &[]);
    m.emit_void(op::FUNCTION_END, &[]);
    m.finish()
}
