//! RDNA 2 §§3.9, 7.2.1, 13.3: whole-quad sample and saved live-mask export.
use super::QuadTexture;
use crate::{
    Inst, Isa,
    lower::{Stage, tx, validate_target},
};

const USER: usize = 100;
const UNDEFINED: usize = 101;
const SAMPLE: usize = 102;
const DEFAULTS: [usize; 4] = [7, 8, 9, 12];

#[derive(Clone)]
struct Edge {
    scalar: [usize; 108],
    vector: [usize; 256],
    pending: bool,
}

fn require(ok: bool, what: &str) -> Result<(), String> {
    if ok {
        Ok(())
    } else {
        Err(format!("discard {what}"))
    }
}

fn inline(a: usize) -> bool {
    matches!(a,128..=208 | 240..=248 | 255)
}
fn pair(d: usize) -> bool {
    d <= 104 && d.is_multiple_of(2)
}
fn span(p: &[Inst]) -> usize {
    p.iter().map(Inst::words).sum()
}

impl Edge {
    fn incoming(users: usize) -> Self {
        let mut s = Self {
            scalar: [UNDEFINED; 108],
            vector: [UNDEFINED; 256],
            pending: false,
        };
        s.scalar[..users].fill(USER);
        s.vector[..3].fill(USER);
        s
    }
    fn has(&self, d: usize, n: usize, origin: usize) -> bool {
        self.scalar
            .get(d..d + n)
            .is_some_and(|xs| xs.iter().all(|&x| x == origin))
    }
    fn join_prefix(&mut self, p: &[Inst], data: usize) -> Result<(), String> {
        let (cv, mov, wait) = (&p[29], &p[30], &p[31]);
        let w = cv.raw[0];
        let v = (w >> 17 & 255) as usize;
        require(
            cv.name() == "V_CVT_F32_UBYTE3"
                && cv.encoding().name == "ENC_VOP1"
                && self.has((w & 511) as usize, 1, USER)
                && !(data..data + 4).contains(&v),
            "join overwrite",
        )?;
        self.vector[v] = 29;
        let w = mov.raw[0];
        let d = (w >> 16 & 127) as usize;
        require(
            mov.name() == "S_MOV_B32" && matches!(d, 106 | 107) && inline((w & 255) as usize),
            "threshold",
        )?;
        self.scalar[d] = 30;
        require(wait.raw[0] == 0xbf8c3f70, "VM wait")?;
        for (j, def) in DEFAULTS.into_iter().enumerate() {
            require(
                self.vector[data + j] == if self.pending { 28 } else { def },
                "default",
            )?;
            self.vector[data + j] = SAMPLE + j;
        }
        self.pending = false;
        Ok(())
    }
    fn merge(&mut self, other: Self) {
        for (a, b) in self
            .scalar
            .iter_mut()
            .zip(other.scalar)
            .chain(self.vector.iter_mut().zip(other.vector))
        {
            if *a != b {
                *a = UNDEFINED;
            }
        }
    }
    fn color(&mut self, k: usize, i: &Inst) -> Result<(), String> {
        let [w, z, ..] = i.raw;
        let a = (w & 255) as usize;
        let b = (w >> 8 & 255) as usize;
        let d = (w >> 16 & 127) as usize;
        let mut dst = (w >> 17 & 255) as usize;
        let src = (w & 511) as usize;
        let x = self.vector[a];
        let y = self.vector[(w >> 9 & 255) as usize];
        let enc = i.encoding().name;
        let binary = enc == "ENC_VOP2" && src >= 256;
        let both = |u, v| (x, y) == (u, v) || (x, y) == (v, u);
        let write = |s: &mut Self, d: usize, n: usize| -> Result<(), String> {
            require(
                d + n <= 108 && !s.scalar[d..d + n].contains(&34),
                "live restore",
            )?;
            s.scalar[d..d + n].fill(k);
            Ok(())
        };
        let op = i.name();
        match k {
            32 | 69..=71 => {
                let (u, v) = match k {
                    32 => (29, SAMPLE + 3),
                    69 => (66, SAMPLE + 1),
                    70 => (67, SAMPLE),
                    _ => (68, SAMPLE + 2),
                };
                require(op == "V_MUL_F32" && binary && both(u, v), "sample use")?;
            }
            37 | 41 | 42 => {
                require(
                    op == if k == 41 { "S_AND_B32" } else { "S_BFE_U32" }
                        && b == 255
                        && i.words() == 2
                        && self.has(a, 1, USER),
                    "scalar source",
                )?;
                return write(self, d, 1);
            }
            38..=40 => require(
                op == ["V_CVT_F32_UBYTE1", "V_CVT_F32_UBYTE0", "V_CVT_F32_UBYTE2"][k - 38]
                    && enc == "ENC_VOP1"
                    && self.has(src, 1, USER),
                "scalar source",
            )?,
            43 | 55 | 60 => {
                let def = match k {
                    43 => 37,
                    55 => 41,
                    _ => 42,
                };
                return require(
                    op == "S_CMP_LE_U32" && self.has(a, 1, def) && (128..=192).contains(&b),
                    "scalar source",
                );
            }
            44 => {
                require(op == "S_MOV_B32" && inline(a), "scalar source")?;
                return write(self, d, 1);
            }
            45 | 59 | 64 => {
                require(
                    op == "S_CSELECT_B64"
                        && w & 65535 == 0x807e
                        && if k == 64 { d == 106 } else { pair(d) },
                    "mask select",
                )?;
                return write(self, d, 2);
            }
            46..=48 => require(
                op == "V_MADAK_F32"
                    && enc == "VOP2_INST_LITERAL"
                    && self.has(src, 1, 44)
                    && y == k - 8,
                "arithmetic",
            )?,
            49 | 50 | 54 | 56..=58 | 65 => {
                let def = match k {
                    49 => 38,
                    50 => 39,
                    54 => 40,
                    65 => 32,
                    _ => k - 5,
                };
                require(
                    op == "V_MUL_F32"
                        && matches!(enc, "VOP2_INST_LITERAL" | "ENC_VOP2")
                        && inline(src)
                        && y == def,
                    "arithmetic",
                )?;
            }
            51..=53 | 61..=63 => require(
                op == if k < 60 { "V_LOG_F32" } else { "V_EXP_F32" }
                    && enc == "ENC_VOP1"
                    && src >= 256
                    && x == k - 5,
                "arithmetic",
            )?,
            66..=68 => {
                let (mask, left, right) = if k == 68 {
                    require(binary, "mask select")?;
                    (106, x, y)
                } else {
                    require(
                        enc == "ENC_VOP3"
                            && w & 0xff00 == 0
                            && z >> 27 == 0
                            && z & 0x20100 == 0x20100,
                        "mask select",
                    )?;
                    dst = a;
                    (
                        (z >> 18 & 511) as usize,
                        self.vector[(z & 255) as usize],
                        self.vector[(z >> 9 & 255) as usize],
                    )
                };
                let (select, linear) = [(45, 49), (59, 50), (64, 54)][k - 66];
                require(
                    op == "V_CNDMASK_B32"
                        && self.has(mask, 2, select)
                        && left == k - 5
                        && right == linear,
                    "mask select",
                )?;
            }
            72 | 73 => require(
                op == "V_CVT_PKRTZ_F16_F32"
                    && binary
                    && if k == 72 {
                        both(69, 70)
                    } else {
                        (x, y) == (71, 65)
                    },
                "packed export",
            )?,
            _ => return Err("discard arithmetic".into()),
        }
        self.vector[dst] = k;
        Ok(())
    }
}

/// RDNA 2 §§3.9, 7.2.1. Single-sample helper SampleID measured zero on gfx1036,
/// Mesa 26.2.6, SPI_PS_INPUT_ENA = ADDR = 0x2002; not measured on gfx1013.
pub fn lower_guarded_discard(p: &[Inst], users: u32, dx10: bool) -> Result<QuadTexture, String> {
    require((2..=32).contains(&users), "USER_SGPR")?;
    validate_target(Isa::Ps5, p, Stage::Pixel).map_err(|e| e.to_string())?;
    require(p.len() == 80, "schedule")?;
    let mut state = Edge::incoming(users as usize);
    let mut bypass = None;
    let mut table = 0;
    let mut image_word = 0;
    let mut sampler_word = 0;
    let mut live = 0;
    for (k, i) in p.iter().enumerate() {
        let [w, z, ..] = i.raw;
        let a = (w & 255) as usize;
        let b = (w >> 8 & 255) as usize;
        let d = (w >> 16 & 127) as usize;
        let v = (w >> 17 & 255) as usize;
        let x = (z & 255) as usize;
        let y = (z >> 8 & 255) as usize;
        let op = i.name();
        match k {
            0 => require(op == "S_INST_PREFETCH", "entry")?,
            1 => require(w == (0xbefc0300 | users), "primitive mask")?,
            2 => {
                require(w & 0xff80ffff == 0xbe80047e && pair(d), "saved mask")?;
                state.scalar[d..d + 2].fill(2);
            }
            3 => require(w == 0xbefe0a7e, "entry")?,
            4 => {
                require(op == "S_CMP_LG_U32" && (128..=208).contains(&a), "guard")?;
                require(state.has(b, 1, USER), "guard source")?;
            }
            5 | 6 | 10 | 11 => {
                let dest = (w >> 18 & 255) as usize;
                let first = k < 10;
                require(
                    op == if first {
                        "V_INTERP_P1_F32"
                    } else {
                        "V_INTERP_P2_F32"
                    } && a == usize::from(!first)
                        && state.vector[a] == USER
                        && b == usize::from(matches!(k, 6 | 11))
                        && (first || state.vector[dest] == k - 5),
                    "center",
                )?;
                state.vector[dest] = k;
            }
            7..=9 | 12 => {
                require(
                    op == "V_MOV_B32"
                        && matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL")
                        && inline((w & 511) as usize),
                    "default",
                )?;
                state.vector[v] = k;
            }
            13 => {
                require(
                    op == "S_CBRANCH_SCC0" && w as u16 as usize == span(&p[14..29]),
                    "guard",
                )?;
                bypass = Some(state.clone());
            }
            14 => {
                require(
                    op == "V_BFE_U32"
                        && w & 0xff00 == 0
                        && z == 0x02051102
                        && state.vector[2] == USER,
                    "ancillary BFE",
                )?;
                state.vector[a] = 14;
            }
            15..=17 | 22 => {
                if k == 15 {
                    require(state.has(a, 1, USER), "sampler offset source")?;
                } else if k == 16 {
                    require(state.has(a, 1, USER), "image offset source")?;
                }
                let valid = match k {
                    15 => op == "S_AND_B32" && b == 255 && i.words() == 2,
                    16 => op == "S_LSHR_B32" && b == 136,
                    17 => op == "S_LSHL_B32" && state.has(a, 1, 15) && b == 132,
                    _ => op == "S_LSHL_B32" && state.has(a, 1, 16) && b == 133,
                };
                require(valid && matches!(d, 106 | 107), "descriptor")?;
                state.scalar[d] = k;
            }
            18 | 21 | 23 => {
                let dst = (w >> 6 & 127) as usize;
                let src = (w & 63) as usize * 2;
                let offset = (z >> 25) as usize;
                let (size, ctrl) = match k {
                    18 => (8, 0xf40c0000),
                    21 => (4, 0xf4280000),
                    _ => (8, 0xf42c0000),
                };
                require(
                    dst + size <= 106
                        && dst.is_multiple_of(4)
                        && z & 0x01f00003 == 0
                        && w & !0x1fff == ctrl
                        && !state.scalar[dst..dst + size]
                            .iter()
                            .any(|s| matches!(s, 2 | 19 | 21)),
                    "descriptor",
                )?;
                if k == 18 {
                    require(offset == 125, "descriptor")?;
                    require(state.has(src, 2, USER), "descriptor table root")?;
                    table = dst;
                } else {
                    require(
                        (src == table || src == table + 4)
                            && state.has(src, 4, 18)
                            && state.has(offset, 1, if k == 21 { 17 } else { 22 }),
                        "descriptor",
                    )?;
                    let word = (src - table) as u32;
                    if k == 21 {
                        sampler_word = word;
                    } else {
                        image_word = word;
                    }
                }
                state.scalar[dst..dst + size].fill(k);
            }
            19 => {
                let dst = y & 127;
                require(
                    op == "V_CMP_EQ_U32"
                        && i.encoding().name == "VOPC_VOP_SDWA_SDST_ENC"
                        && z & 0xffff80ff == 0x06868081
                        && state.vector[(w >> 9 & 255) as usize] == 14
                        && pair(dst)
                        && !state.scalar[dst..dst + 2]
                            .iter()
                            .any(|s| matches!(s, 2 | 18)),
                    "SDWA",
                )?;
                state.scalar[dst..dst + 2].fill(19);
            }
            20 | 26 => require(w == 0xbf8cc07f, "descriptor wait")?,
            24 => {
                require(
                    op == "S_QUADMASK_B64" && d == 106 && state.has(a, 2, 19),
                    "quad mask",
                )?;
                state.scalar[106..].fill(24);
            }
            25 => {
                require(
                    op == "S_LSHL_B32" && a == 106 && d == 106 && b == 140,
                    "quad mask",
                )?;
                state.scalar[d] = 25;
            }
            27 => {
                require(
                    op == "S_OR_B32"
                        && d % 4 == 3
                        && state.has(d, 1, 21)
                        && ((a, b) == (d, 106) || (a, b) == (106, d)),
                    "sampler OR",
                )?;
                state.scalar[d] = 27;
            }
            28 => {
                let r = (z >> 16 & 31) as usize * 4;
                let s = (z >> 21 & 31) as usize * 4;
                require(
                    w == 0xf0800f09
                        && z >> 26 == 0
                        && x < 255
                        && y <= 252
                        && state.vector[x..x + 2] == [10, 11]
                        && state.has(r, 8, 23)
                        && state.has(s, 3, 21)
                        && state.has(s + 3, 1, 27),
                    "sample",
                )?;
                state.vector[y..y + 4].fill(28);
                state.pending = true;
                let mut other = bypass.take().ok_or("discard guard")?;
                state.join_prefix(p, y)?;
                other.join_prefix(p, y)?;
                state.merge(other);
            }
            29..=31 => (),
            32 | 37..=73 => state.color(k, i)?,
            33 => {
                require(
                    op == "V_CMP_GT_F32"
                        && i.encoding().name == "ENC_VOPC"
                        && state.has((w & 511) as usize, 1, 30)
                        && state.vector[(w >> 9 & 255) as usize] == 32,
                    "ordered compare",
                )?;
                state.scalar[106..].fill(33);
            }
            34 => {
                require(
                    op == "S_ANDN2_B64"
                        && pair(d)
                        && state.has(a, 2, 2)
                        && b == 106
                        && state.has(b, 2, 33),
                    "saved mask",
                )?;
                state.scalar[d..d + 2].fill(34);
                live = d;
            }
            35 => require(
                op == "S_CBRANCH_SCC0" && w as u16 as usize == span(&p[36..77]),
                "SCC branch",
            )?,
            36 => require(w & !255 == 0xbefe0a00 && a == live, "live expansion")?,
            74 => require(
                w & !255 == 0xbefe0400 && a == live && state.has(a, 2, 34),
                "live restore",
            )?,
            75 => require(
                w == 0xf8001c0f && state.vector[x] == 72 && state.vector[y] == 73,
                "packed export",
            )?,
            76 | 79 => require(w == 0xbf810000, "empty tail")?,
            77 => require(w == 0xbefe0480, "empty tail")?,
            78 => require(matches!(w, 0xf8001800 | 0xf8001c00), "empty tail")?,
            _ => return Err("discard schedule".into()),
        }
    }
    let spv = tx::lower_discard(p, users, dx10).map_err(|e| e.to_string())?;
    Ok(QuadTexture {
        spv,
        guard: 4,
        table: 18,
        image: [16, 22, 23],
        sampler: [15, 17, 21],
        image_word,
        sampler_word,
    })
}
