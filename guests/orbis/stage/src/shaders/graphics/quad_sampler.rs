use super::{Inst, Isa, pixel};
use relift_gpu_amdgpu::{Decode, cfg::Layout};
use std::borrow::Cow;

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Zero {
    #[default]
    Unknown,
    Compared,
    Quad(usize),
    Shifted(usize),
}

fn zero_pair(s: &[Zero; 128], r: u32) -> bool {
    r <= 106 && r.is_multiple_of(2) && s[r as usize..r as usize + 2] == [Zero::Compared; 2]
}

fn scalar(word: u32) -> Result<Inst, String> {
    Isa::Ps5
        .decode(&[word])
        .map_err(|_| "quad sampler scalar encoding".into())
}

pub(super) fn fold(p: &[Inst], inputs: u32, wide: bool) -> Result<Cow<'_, [Inst]>, String> {
    if !p.iter().any(|i| i.name().starts_with("S_QUADMASK_")) {
        return Ok(Cow::Borrowed(p));
    }
    if !wide || inputs & !0x1c00 != 0x2302 {
        return Err("quad sampler requires single-sample wave64 launch".into());
    }
    let anc = pixel::Launch::new(inputs, inputs)?
        .vgpr(13)
        .ok_or("quad sampler ANCILLARY")?;
    let layout = Layout::new(p).ok_or("quad sampler layout")?;
    let mut out = p.to_vec();
    let mut incoming = true;
    let mut extracted = [false; 256];
    let mut s = [Zero::Unknown; 128];
    let mut joined = 0;
    let mut used = Vec::new();
    for (k, i) in p.iter().enumerate() {
        let n = i.name();
        let e = i.encoding().name;
        let [w, z, ..] = i.raw;
        if let Some(j) = layout.target(k) {
            if j <= k {
                return Err("quad sampler back edge".into());
            }
            joined = joined.max(j);
        }
        if n.starts_with("V_CMP_") {
            let d = if e.contains("VOP3") {
                w & 255
            } else if e.contains("SDWA") && i.field("SD") == Some(1) {
                z >> 8 & 127
            } else {
                106
            };
            let eq = n == "V_CMP_EQ_U32"
                && ((e == "ENC_VOPC" && w & 511 == 129)
                    || (e == "VOPC_VOP_SDWA_SDST_ENC" && z & 0xffff80ff == 0x06868081));
            let fact = if k >= joined && eq && extracted[(w >> 9 & 255) as usize] {
                Zero::Compared
            } else {
                Zero::Unknown
            };
            s.get_mut(d as usize..d as usize + 2)
                .ok_or("quad sampler compare destination")?
                .fill(fact);
            continue;
        }
        if n == "V_SWAP_B32" || n.contains("MOVREL") {
            return Err("quad sampler indirect vector write".into());
        }
        if e.contains("MIMG") || n.starts_with("V_") && !n.starts_with("V_CMPX_") {
            let sample_id = k >= joined
                && incoming
                && n == "V_BFE_U32"
                && w & 0xff00 == 0
                && z == 0x02051100 | anc;
            let (d, size) = if e.contains("MIMG") {
                (z >> 8 & 255, (w & 0xf00).count_ones())
            } else {
                let d = i.field("VDST").ok_or("quad sampler vector destination")?;
                let width = i
                    .op()
                    .operands
                    .iter()
                    .filter(|o| o.output && o.field == Some("VDST"))
                    .map(|o| u32::from(o.bits).div_ceil(32))
                    .max()
                    .unwrap_or(1)
                    .max(1);
                (d, width)
            };
            incoming &= !(d..d + size).contains(&anc);
            extracted
                .get_mut(d as usize..(d + size) as usize)
                .ok_or("quad sampler vector range")?
                .fill(sample_id);
            if n.contains("_CO_") {
                s.fill(Zero::Unknown);
            }
            continue;
        }
        if e == "ENC_SMEM" {
            let d = (w >> 6 & 127) as usize;
            s[d..(d + (1 << (w >> 18 & 7))).min(128)].fill(Zero::Unknown);
            continue;
        }
        if n.starts_with("V_CMPX_") || i.field("SDST") == Some(126) {
            extracted.fill(false);
            if n.starts_with("V_CMPX_") {
                s[106..108].fill(Zero::Unknown);
            }
        }
        let Some(d) = i.field("SDST").filter(|&r| r < 128) else {
            continue;
        };
        let a = w & 255;
        let b = w >> 8 & 255;
        let read = |x: u32| s.get(x as usize).copied().unwrap_or_default();
        let mut width = if n.ends_with("64") { 2 } else { 1 };
        let mut value = Zero::Unknown;
        match (n, read(a)) {
            ("S_QUADMASK_B64", _)
                if k >= joined && d <= 106 && d.is_multiple_of(2) && zero_pair(&s, a) =>
            {
                out[k] = scalar(0x87808080 | d << 16)?;
                value = Zero::Quad(used.len());
                used.push(false);
            }
            ("S_QUADMASK_B32" | "S_QUADMASK_B64", _) => {
                return Err("quad sampler mask not proved zero".into());
            }
            ("S_LSHL_B32", Zero::Quad(index)) => {
                if k < joined || b != 140 || d > 106 || !a.is_multiple_of(2) {
                    return Err("quad sampler shift".into());
                }
                if d == 106 {
                    if a != d || read(d + 1) != Zero::Quad(index) {
                        return Err("quad sampler VCC high".into());
                    }
                    width = 2;
                    out[k] = scalar(0x87808080 | d << 16)?;
                } else {
                    out[k] = scalar(0x87008080 | d << 16)?;
                }
                value = Zero::Shifted(index);
            }
            ("S_OR_B32", _) => {
                let (source, index) = match (read(a), read(b)) {
                    (Zero::Shifted(index), _) => (b, index),
                    (_, Zero::Shifted(index)) => (a, index),
                    _ => return Err("quad sampler OR not proved zero".into()),
                };
                if d % 4 != 3 || source % 4 != 3 || source >= 106 || d >= 106 {
                    return Err("quad sampler word".into());
                }
                out[k] = scalar(0x88008000 | d << 16 | source)?;
                used[index] = true;
            }
            _ => {}
        }
        s[d as usize..(d as usize + width).min(128)].fill(value);
    }
    if used.contains(&false) {
        return Err("quad sampler mask has no word-three OR".into());
    }
    Ok(Cow::Owned(out))
}

#[test]
fn discard_zero_quad_sampler_pixels() {
    use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_discard_snapshot};
    use std::fmt::Write;
    let mut text = String::new();
    for (index, scale) in [0.0625_f32, 0.125, 0.25].into_iter().enumerate() {
        let mut words = super::pixel_tests::ZERO_QUAD;
        words[8..10].fill(0xbf800000);
        words[19] = scale.to_bits();
        let p = Isa::Ps5.decode_all(&words).unwrap();
        let p = fold(&p, 0x2b02, true).unwrap();
        let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
        assert_eq!(plan.samples, [[0, 8]]);
        let mut options = Options::graphics(Stage::Pixel, 2, 0x2b02);
        options.wave64 = true;
        options.color_format = 9;
        options.float_mode = 0xc0;
        options.ieee = false;
        options.combined_sampler = true;
        options.dx10_clamp = Some(false);
        let spv = lower_pixel_discard_snapshot(&p, &options).unwrap();
        writeln!(text, "static const uint32_t QuadSampler{index}[] = {{").unwrap();
        for row in spv.chunks(8) {
            for word in row {
                write!(text, "0x{word:08x}, ").unwrap();
            }
            text.pop();
            text.push('\n');
        }
        text.push_str("};\n");
    }
    if let Some(path) = std::env::var_os("RELIFT_QUAD_SAMPLER_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}
