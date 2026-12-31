//! Checked FAST triangle links. No dispatch or guest admission.

use super::fast_commit::{audit_site, load, plane, reject, store, transaction, version_check};
use super::fast_entry::{Hooks, Leader, Wave, lower};
use super::{LowerError, Options, Res, Tx, fast_slots, inst, op, str_words};
use crate::{Decode, Isa};
use relift_gpu_nv::spirv::Module;

const KEY: u32 = 901;
const DATA: u32 = KEY + 9;
const PLANE: u32 = 4 * 128;

/// Include this entire value in the module and draw key. The caller supplies
/// the same checked EXP stream as fast_slots, and binds the actual pixel
/// module, normalized declared input count and same-draw register values.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Links {
    key: [u32; 9],
    extension: Option<[u32; 4]>,
}

fn stop(reason: &str) -> LowerError {
    LowerError::Unsupported(format!("FAST links {reason}"))
}

impl Options {
    /// Unpacked triangle link. Geometry controls are SPI_SHADER_IDX_FORMAT,
    /// SPI_SHADER_POS_FORMAT, PA_CL_VS_OUT_CNTL and SPI_VS_OUT_CONFIG.
    /// Version 2 covers up to nine parameters; version 3 covers ten through 32.
    /// Pixel masks are the four packed param_channels words; flat includes
    /// every flat location, controls are all declared SPI_PS_INPUT_CNTL_i.
    pub fn fast_links(
        version: u32,
        geometry: [u32; 4],
        exports: &[[u32; 2]],
        pixel: [u32; 4],
        flat: u32,
        controls: &[u32],
        provoking_last: bool,
    ) -> Res<Links> {
        if provoking_last {
            return Err(stop("last provoking vertex"));
        }
        let [index, pos, out, config] = geometry;
        if index != 1 {
            return Err(stop("SPI_SHADER_IDX_FORMAT"));
        }
        let (clip, params) = match exports {
            [[0xf8000941, ..], [0xf80008cf, ..], rest @ ..] => {
                if pos != 4 || out != 0 {
                    return Err(stop("POS0 controls"));
                }
                (0, rest)
            }
            [
                [0xf8000941, ..],
                [0xf80000cf, ..],
                [word @ (0xf80008d1 | 0xf80008df), ..],
                rest @ ..,
            ] => {
                let mask = word & 15;
                if pos != 0x44 || out != 0x00400000 | mask {
                    return Err(stop("POS1 clip controls"));
                }
                (mask, rest)
            }
            _ => return Err(stop("PRIM/POS sequence")),
        };
        if params.len() > crate::lower::fast_aot::MAX_PARAMS || (params.is_empty() && clip == 0) {
            return Err(stop("PARAM count"));
        }
        let count = params.len() as u32;
        version_check(version, Links::version(count))?;
        let expected = if count == 0 { 0x80 } else { 2 * (count - 1) };
        if config != expected {
            return Err(stop("SPI_VS_OUT_CONFIG"));
        }
        let mut writes = [0; 4];
        for (n, [word, ..]) in params.iter().copied().enumerate() {
            let en = word & 15;
            if word & !15 != (0xf8000200 | ((n as u32) << 4)) || en == 0 {
                return Err(stop(&format!("PARAM{n} export")));
            }
            writes[n / 8] |= en << (4 * (n % 8));
        }
        if controls.len() > params.len() || (controls.is_empty() && count != 0) {
            return Err(stop("missing PARAM link"));
        }
        for n in 0..32 {
            let read = (pixel[n / 8] >> (4 * (n % 8))) & 15;
            let is_flat = (flat >> n) & 1;
            let Some(&control) = controls.get(n) else {
                if read != 0 || is_flat != 0 {
                    return Err(stop(&format!("PARAM{n} undeclared input")));
                }
                continue;
            };
            if control & 0x320 != 0 {
                return Err(stop(&format!("PARAM{n} DEFAULT_VAL")));
            }
            if control & 31 != n as u32 {
                return Err(stop(&format!("PARAM{n} OFFSET")));
            }
            if (control >> 10) & 1 != is_flat {
                return Err(stop(&format!("PARAM{n} FLAT_SHADE")));
            }
            if control & !0x41f != 0 {
                return Err(stop(&format!("PARAM{n} input mode")));
            }
            let write = (writes[n / 8] >> (4 * (n % 8))) & 15;
            if read == 0 || read & !write != 0 {
                return Err(stop(&format!("PARAM{n} channel proof")));
            }
        }
        Ok(Links {
            key: [
                version,
                clip,
                count,
                writes[0],
                writes[1],
                controls.len() as u32,
                flat,
                pixel[0],
                pixel[1],
            ],
            extension: (count > fast_slots::LEGACY_PARAMS)
                .then_some([writes[2], writes[3], pixel[2], pixel[3]]),
        })
    }
}

impl Links {
    pub(super) fn version(count: u32) -> u32 {
        if count > fast_slots::LEGACY_PARAMS {
            3
        } else {
            2
        }
    }

    /// Committed words 901..910. Key this together with extension().
    pub fn key(&self) -> [u32; 9] {
        self.key
    }

    /// Committed v3 words 910..914: writer then reader masks for PARAM16..31.
    pub fn extension(&self) -> Option<[u32; 4]> {
        self.extension
    }

    fn data(&self) -> u32 {
        DATA + if self.extension.is_some() { 4 } else { 0 }
    }

    pub fn scratch_words(&self) -> u32 {
        fast_slots::scratch_words(self.key[2])
    }

    fn channels(&self, n: u32, reader: bool) -> u32 {
        let group = (n / 8) as usize;
        let word = if group < 2 {
            self.key[if reader { 7 } else { 3 } + group]
        } else {
            self.extension.expect("high PARAM requires v3")[if reader { group } else { group - 2 }]
        };
        (word >> (4 * (n % 8))) & 15
    }

    /// Required binding 2 capacity, in u32 words.
    pub fn words(&self) -> u32 {
        self.data() + PLANE * (self.key[2] + u32::from(self.key[1] != 0))
    }

    fn planes(&self) -> impl Iterator<Item = (u32, u32)> {
        let count = self.key[2].max(fast_slots::LEGACY_PARAMS);
        std::iter::once((2, self.key[1]))
            .chain((0..count).map(move |n| (3 + n, self.channels(n, false))))
    }

    fn active(&self) -> impl Iterator<Item = (u32, u32, u32)> {
        self.planes()
            .filter(|&(_, en)| en != 0)
            .enumerate()
            .map(|(n, (id, en))| (id, en, self.data() + PLANE * n as u32))
    }

    /// PARAM22..31 share the high fault bit. No coverage failure is discarded.
    pub(super) fn check(&self, t: &mut Tx, wave: Wave, faults: u32, base: u32, vertex: u32) {
        for (id, en) in self.planes() {
            let actual = load(t, wave, base, plane(id));
            let expected = t.selk(vertex, en, 0);
            let bad = t.test(op::I_NOT_EQUAL, actual, expected);
            let last_plane_bit = if wave.log.is_some() { 30 } else { 31 };
            reject(t, faults, bad, 1 << (id + 6).min(last_plane_bit));
        }
    }

    pub(super) fn header(&self, t: &mut Tx, output: u32) {
        for (n, value) in self
            .key
            .into_iter()
            .chain(self.extension.into_iter().flatten())
            .enumerate()
        {
            let index = t.cu(KEY + n as u32);
            let word = t.cu(value);
            store(t, output, index, word);
        }
    }

    pub(super) fn copy(&self, t: &mut Tx, wave: Wave, output: u32, base: u32, dest: u32) {
        for (id, en, offset) in self.active() {
            for c in 0..4 {
                if en & (1 << c) != 0 {
                    let word = load(t, wave, base, plane(id) + 1 + c);
                    let index = t.opk(op::I_ADD, dest, offset + c);
                    store(t, output, index, word);
                }
            }
        }
    }

    pub(super) fn leader(&self) -> Leader {
        let links = self.clone();
        Box::new(move |t, wave| transaction(t, wave, Some(&links)))
    }

    /// Authored job 11 sender and sticky-fault exercise with seeded planes.
    /// The joined producer must instead supply its own checked body.
    pub fn audit(&self, waves: u32) -> Res<Vec<u32>> {
        let program = Isa::Ps5
            .decode_all(&[0xbf800000, 0xbf8a0000, 0xbf800000, 0xbf810000])
            .map_err(|e| stop(&e.to_string()))?;
        let hooks = Hooks {
            emit: Some(audit_site),
            linked: Some(self.leader()),
            scratch_words: self.scratch_words(),
            ..Hooks::default()
        };
        lower(
            &program,
            waves,
            &[8, 9, 10, 11, 12, 13, 14],
            &[(5, 1)],
            hooks,
        )
    }

    /// Read only a successful matching transaction, with base vertex zero.
    /// The host must enable shaderClipDistance for POS1 and use the original
    /// triangle list with first-provoking rasterization.
    pub fn reader(&self) -> Vec<u32> {
        let mut m = Module::new();
        let u = m.t_u32();
        let i = m.t_i32();
        let f = m.t_f32();
        let vec4 = m.t_vec(f, 4);
        let array = m.t_runtime_array(u);
        m.deco(array, 6, &[4]);
        let block = m.t_struct_unique(&[array]);
        m.deco(block, 2, &[]);
        m.member_deco(block, 0, 35, &[0]);
        let storage = m.t_ptr(12, block);
        let output = m.global(storage, 12);
        m.deco(output, 34, &[0]);
        m.deco(output, 33, &[2]);
        m.deco(output, 24, &[]);
        let input = m.t_ptr(1, i);
        let vertex = m.global(input, 1);
        m.deco(vertex, 11, &[42]);
        let out = m.t_ptr(3, vec4);
        let position = m.global(out, 3);
        m.deco(position, 11, &[0]);
        let mut outputs = vec![(position, vec4, 0, 15, 4)];
        for (id, en, offset) in self.active() {
            if id == 2 {
                let count = en.count_ones();
                let distances = m.t_array(f, count);
                let ptr = m.t_ptr(3, distances);
                let clip = m.global(ptr, 3);
                m.deco(clip, 11, &[3]);
                inst(&mut m.caps, op::CAPABILITY, &[32]);
                outputs.push((clip, distances, offset, en, count));
            } else if id - 3 < self.key[5] {
                let n = id - 3;
                let var = m.global(out, 3);
                m.deco(var, 30, &[n]);
                if self.key[6] & (1 << n) != 0 {
                    m.deco(var, 14, &[]);
                }
                let read = self.channels(n, true);
                outputs.push((var, vec4, offset, read, 4));
            }
        }
        let main = m.id();
        inst(&mut m.caps, op::CAPABILITY, &[1]);
        inst(&mut m.head, op::MEMORY_MODEL, &[0, 1]);
        let mut entry = vec![0, main];
        entry.extend(str_words("main"));
        entry.extend([vertex, output]);
        entry.extend(outputs.iter().map(|item| item.0));
        inst(&mut m.head, op::ENTRY_POINT, &entry);
        let void = m.t_void();
        let signature = m.t_fn(void);
        let label = m.id();
        m.emit_void(op::FUNCTION, &[void, main, 0, signature]);
        m.emit_void(op::LABEL, &[label]);
        let id = m.emit(op::LOAD, i, &[vertex]);
        let index = m.bitcast(u, id);
        let stride = m.c_u32(4);
        let base = m.emit(op::I_MUL, u, &[index, stride]);
        let word = m.t_ptr(12, u);
        let zero = m.c_u32(0);
        for (var, ty, offset, mask, count) in outputs {
            let parts = [0, 1, 2, 3].map(|c| {
                if mask & (1 << c) == 0 {
                    return m.c_f32(0);
                }
                let k = m.c_u32(offset + c);
                let at = m.emit(op::I_ADD, u, &[base, k]);
                let ptr = m.emit(op::ACCESS_CHAIN, word, &[output, zero, at]);
                let bits = m.emit(op::LOAD, u, &[ptr]);
                m.bitcast(f, bits)
            });
            let value = m.emit(op::COMPOSITE_CONSTRUCT, ty, &parts[..count as usize]);
            m.emit_void(op::STORE, &[var, value]);
        }
        m.emit_void(op::RETURN, &[]);
        m.emit_void(op::FUNCTION_END, &[]);
        m.finish()
    }
}
#[test]
fn exactly_one_commit_hook() {
    for (both, why) in [
        (false, "missing commit hook"),
        (true, "ambiguous commit hook"),
    ] {
        let mut hooks = Hooks {
            emit: Some(audit_site),
            ..Hooks::default()
        };
        if both {
            hooks.commit = Some(super::fast_commit::commit);
            hooks.linked = Some(Box::new(super::fast_commit::commit));
        }
        let error = lower(&[], 1, &[8, 9, 10, 11, 12, 13, 14], &[(5, 1)], hooks).unwrap_err();
        assert!(error.to_string().contains(why), "{error}");
    }
}
