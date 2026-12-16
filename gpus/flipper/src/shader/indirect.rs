//! GX indirect lookups and the running TEV coordinate. The pixel and the
//! three points used by the block LOD calculation follow the same fixed
//! point path. Behavioural reference: Dolphin SW Tev.cpp:240-385,407-448.

use alloc::vec::Vec;

use super::{Config, G, GLSL_FABS, GLSL_SMAX, REGS_BP, TexAt, op, sample_map};
use crate::config::Indirect;

type Pair = [u32; 2];
type Stu = [u32; 3];

/// The pixel, then block positions (0,0), (1,0), (0,1), and the original
/// absolute derivatives before conversion to s17.7.
#[derive(Clone, Copy)]
pub(super) struct Block {
    pub uv: [Pair; 4],
    pub d: [u32; 4],
}

pub(super) fn needs_block(c: &Config) -> bool {
    c.stages
        .iter()
        .any(|s| s.texmap.is_some() && s.indirect.modifies_coords() && !s.indirect.original_lod)
}

pub(super) struct Pipeline {
    samples: Vec<[Stu; 4]>,
    prev: [Pair; 4],
    points: usize,
}

impl Pipeline {
    pub(super) fn new(g: &mut G, c: &Config, maps: &[u32; 8], coords: &[Option<Block>]) -> Self {
        let zero = g.ci(0);
        let points = if needs_block(c) { 4 } else { 1 };
        let mut samples = Vec::new();
        for (index, lookup) in c.indirect.iter().enumerate() {
            let coord = coords[usize::from(lookup.texcoord)].expect("resolved IREF");
            let m = lookup.texmap;
            let mut sample = [[zero; 3]; 4];
            let warps = c
                .stages
                .iter()
                .any(|s| usize::from(s.indirect.lookup) == index && s.indirect.matrix != 0);
            for (k, out) in sample
                .iter_mut()
                .take(if warps { points } else { 1 })
                .enumerate()
            {
                let [s, t] = [0, 1].map(|axis| {
                    let shift = g.ci(i32::from(lookup.scale[axis]));
                    g.ibin(op::SHIFT_RIGHT_ARITHMETIC, coord.uv[k][axis], shift)
                });
                let tc = TexAt { s, t, d: coord.d };
                let [_, green, blue, alpha] = sample_map(g, maps[usize::from(m)], m, &tc);
                *out = [alpha, blue, green];
            }
            samples.push(sample);
        }
        Self {
            samples,
            prev: [[zero; 2]; 4],
            points,
        }
    }

    /// Even a stage without a direct sample can feed the next add-prev.
    pub(super) fn advance(
        &mut self,
        g: &mut G,
        cmd: Indirect,
        coord: Option<Block>,
        channel: u8,
    ) -> (Option<TexAt>, u32) {
        let zero = g.ci(0);
        let samples = self.samples.get(usize::from(cmd.lookup));
        let bump = match (channel, cmd.bump, samples) {
            (5 | 6, 1..=3, Some(values)) => {
                let x = values[0][usize::from(cmd.bump - 1)];
                let shift = g.ci(i32::from(cmd.format % 8));
                let high = g.ibin(op::SHIFT_LEFT_LOGICAL, x, shift);
                let mask = g.ci(0xf8);
                let bump = g.ibin(op::BITWISE_AND, high, mask);
                if channel == 6 {
                    let five = g.ci(5);
                    let low = g.ibin(op::SHIFT_RIGHT_LOGICAL, bump, five);
                    g.ibin(op::BITWISE_OR, bump, low)
                } else {
                    bump
                }
            }
            _ => zero,
        };
        let Some(coord) = coord else {
            self.prev = [[zero; 2]; 4];
            return (None, bump);
        };
        if cmd.modifies_coords() {
            let matrix = (cmd.matrix != 0 && samples.is_some()).then(|| Matrix::read(g, cmd));
            for (k, prev) in self.prev.iter_mut().take(self.points).enumerate() {
                let uv = coord.uv[k];
                let offset = match (&matrix, samples) {
                    (Some(m), Some(v)) => m.transform(g, cmd, uv, v[k]),
                    _ => [zero; 2],
                };
                *prev = [0, 1].map(|axis| {
                    let base = match cmd.wrap[axis] {
                        0 => uv[axis],
                        w @ 1..=5 => {
                            let mask = g.ci((1 << (16 - w)) - 1);
                            g.ibin(op::BITWISE_AND, uv[axis], mask)
                        }
                        _ => zero,
                    };
                    let mut next = g.ibin(op::I_ADD, base, offset[axis]);
                    if cmd.add_prev {
                        next = g.ibin(op::I_ADD, next, prev[axis]);
                    }
                    let width = g.cu(24);
                    g.e(op::BIT_FIELD_S_EXTRACT, g.i, &[next, zero, width])
                });
            }
        } else {
            self.prev = coord.uv;
        }
        let d = if self.points == 4 && cmd.modifies_coords() && !cmd.original_lod {
            [0, 1, 2, 3].map(|j| {
                let a = self.prev[1][j % 2];
                let b = self.prev[2 + j / 2][j % 2];
                let delta = g.ibin(op::I_SUB, a, b);
                let delta = g.e(op::CONVERT_S_TO_F, g.f, &[delta]);
                let abs = g.ext(g.f, GLSL_FABS, &[delta]);
                let unit = g.cf(1.0 / 128.0);
                g.fbin(op::F_MUL, abs, unit)
            })
        } else {
            coord.d
        };
        let [s, t] = self.prev[0];
        (Some(TexAt { s, t, d }), bump)
    }
}

struct Matrix {
    columns: [Pair; 3],
    left: u32,
    right: u32,
}

impl Matrix {
    /// BP 06..0e. Only five exponent bits are wired, not the six the SDK writes.
    fn read(g: &mut G, cmd: Indirect) -> Self {
        let base = REGS_BP + 6 + 3 * u32::from(cmd.matrix - 1);
        let zero = g.ci(0);
        let mut exponent = zero;
        let columns = [0, 1, 2].map(|k| {
            let word = g.reg_c(base + k);
            let word = g.e(op::BITCAST, g.i, &[word]);
            let start = g.cu(22);
            let bits = g.cu(if k == 2 { 1 } else { 2 });
            let part = g.e(op::BIT_FIELD_U_EXTRACT, g.i, &[word, start, bits]);
            let shift = g.cu(2 * k);
            let part = g.ibin(op::SHIFT_LEFT_LOGICAL, part, shift);
            exponent = g.ibin(op::BITWISE_OR, exponent, part);
            [0, 11].map(|bit| {
                let start = g.cu(bit);
                let width = g.cu(11);
                g.e(op::BIT_FIELD_S_EXTRACT, g.i, &[word, start, width])
            })
        });
        let bias = g.ci(17);
        let l = g.ibin(op::I_SUB, exponent, bias);
        let r = g.ibin(op::I_SUB, bias, exponent);
        Self {
            columns,
            left: g.ext(g.i, GLSL_SMAX, &[l, zero]),
            right: g.ext(g.i, GLSL_SMAX, &[r, zero]),
        }
    }

    fn transform(&self, g: &mut G, cmd: Indirect, uv: Pair, sample: Stu) -> Pair {
        let shift = g.ci(8 - i32::from(cmd.format));
        let bias = g.ci(if cmd.format == 8 { -128 } else { 1 });
        let v = [0, 1, 2].map(|j| {
            let x = g.ibin(op::SHIFT_RIGHT_LOGICAL, sample[j], shift);
            if cmd.bias & (1 << j) != 0 {
                g.ibin(op::I_ADD, x, bias)
            } else {
                x
            }
        });
        [0, 1].map(|axis| {
            let x = match cmd.mode {
                0 => {
                    let products =
                        [0, 1, 2].map(|j| g.ibin(op::I_MUL, v[j], self.columns[j][axis]));
                    let sum = g.ibin(op::I_ADD, products[0], products[1]);
                    let sum = g.ibin(op::I_ADD, sum, products[2]);
                    let three = g.ci(3);
                    g.ibin(op::SHIFT_RIGHT_ARITHMETIC, sum, three)
                }
                1 | 2 => {
                    // OpSDiv rounds negative products toward zero, unlike an arithmetic shift.
                    const OP_S_DIV: u16 = 135;
                    let product = g.ibin(op::I_MUL, uv[axis], v[usize::from(cmd.mode - 1)]);
                    let divisor = g.ci(256);
                    g.ibin(OP_S_DIV, product, divisor)
                }
                _ => g.ci(0),
            };
            let x = g.ibin(op::SHIFT_RIGHT_ARITHMETIC, x, self.right);
            g.ibin(op::SHIFT_LEFT_LOGICAL, x, self.left)
        })
    }
}
