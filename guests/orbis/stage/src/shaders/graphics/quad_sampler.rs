use super::{Inst, Isa, pixel};
use relift_gpu_amdgpu::{Decode, cfg::Layout};
use std::borrow::Cow;

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Zero {
    #[default]
    Unknown,
    Moved,
    Compared,
    Quad(usize),
    Shifted(usize),
}

#[derive(Clone, Copy)]
struct Facts {
    extracted: [bool; 256],
    scalar: [Zero; 128],
}

impl Facts {
    fn intersect(&mut self, other: &Self) {
        for (known, incoming) in self.extracted.iter_mut().zip(other.extracted) {
            *known &= incoming;
        }
        for (known, incoming) in self.scalar.iter_mut().zip(other.scalar) {
            if *known != incoming {
                *known = Zero::Unknown;
            }
        }
    }
}

fn zero_pair(s: &[Zero; 128], r: u32) -> bool {
    r <= 106 && r.is_multiple_of(2) && s[r as usize..r as usize + 2] == [Zero::Compared; 2]
}

fn scalar(word: u32) -> Result<Inst, String> {
    Isa::Ps5
        .decode(&[word])
        .map_err(|_| "quad sampler scalar encoding".into())
}

pub(super) fn check_word(word: u32) -> Result<(), String> {
    if word & 0x0fff_f000 != 0 {
        return Err("quad sampler literal sets bits 12..27".into());
    }
    if word & 0x3000_0000 != 0 {
        return Err("quad sampler literal sets bits 28..29".into());
    }
    Ok(())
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
    let mut facts = Facts {
        extracted: [false; 256],
        scalar: [Zero::Unknown; 128],
    };
    let mut joins = std::collections::BTreeMap::<usize, Facts>::new();
    let mut used = Vec::new();
    for (k, i) in p.iter().enumerate() {
        let n = i.name();
        let e = i.encoding().name;
        let [w, z, ..] = i.raw;
        if let Some(other) = joins.remove(&k) {
            facts.intersect(&other);
        }
        if let Some(j) = layout.target(k) {
            if j <= k {
                return Err("quad sampler back edge".into());
            }
            joins
                .entry(j)
                .and_modify(|f| f.intersect(&facts))
                .or_insert(facts);
        }
        let Facts {
            extracted,
            scalar: s,
        } = &mut facts;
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
            let fact = if eq && extracted[(w >> 9 & 255) as usize] {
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
        if n.starts_with("IMAGE_SAMPLE") || n == "IMAGE_GET_LOD" {
            let word = ((z >> 21 & 31) * 4 + 3) as usize;
            if let Zero::Shifted(index) = s[word] {
                used[index] = true;
            }
        }
        if e.contains("MIMG") || n.starts_with("V_") && !n.starts_with("V_CMPX_") {
            let sample_id =
                incoming && n == "V_BFE_U32" && w & 0xff00 == 0 && z == 0x02051100 | anc;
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
            ("S_MOV_B32", _) if d < 106 => value = Zero::Moved,
            ("S_QUADMASK_B64", _) if d <= 106 && d.is_multiple_of(2) && zero_pair(s, a) => {
                out[k] = scalar(0x87808080 | d << 16)?;
                value = Zero::Quad(used.len());
                used.push(false);
            }
            ("S_QUADMASK_B32" | "S_QUADMASK_B64", _) => {
                return Err("quad sampler mask not proved zero".into());
            }
            ("S_LSHL_B32", Zero::Quad(index)) => {
                if b != 140 || d > 106 || !a.is_multiple_of(2) {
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
                let literal = source == 255 && i.words() == 2;
                if d % 4 != 3
                    || d >= 106
                    || !literal && read(source) != Zero::Moved && (source % 4 != 3 || source >= 106)
                {
                    return Err("quad sampler word".into());
                }
                if literal {
                    check_word(z)?;
                }
                out[k] = Isa::Ps5
                    .decode(&[0x88008000 | d << 16 | source, z])
                    .map_err(|_| "quad sampler OR encoding")?;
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

#[cfg(test)]
fn survivor_quad() -> [u32; 34] {
    let mut words = super::pixel_tests::ZERO_QUAD;
    words[24] += 3;
    words[15..25].rotate_left(3);
    words
}

#[test]
fn discard_zero_quad_sampler_survivors() {
    let words = survivor_quad();
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let p = fold(&p, 0x2b02, true).expect("quad on coverage fallthrough");
    let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
    assert_eq!(plan.samples, [[0, 8]]);
    for (at, skip, reason) in [
        (10, 2, "mask not proved zero"),
        (12, 2, "mask not proved zero"),
        (15, 1, "OR not proved zero"),
        (16, 1, "OR not proved zero"),
    ] {
        let mut bad = super::pixel_tests::ZERO_QUAD.to_vec();
        bad.insert(at, 0xbf840000 | skip);
        let p = Isa::Ps5.decode_all(&bad).unwrap();
        let why = fold(&p, 0x2b02, true).err().unwrap();
        assert!(why.contains(reason), "{at}: {why}");
    }
}

#[test]
fn discard_zero_quad_sampler_literal() {
    for (entry, users, sampler) in [(true, 7, 5), (false, 2, 41)] {
        let mut words = super::pixel_tests::ZERO_QUAD.to_vec();
        if entry {
            words[26] = 0x00240804;
            words[17] = 0x8807ff6a;
        } else {
            words[17] = 0x881b6aff;
        }
        words.insert(18, 0x80000000);
        let p = Isa::Ps5.decode_all(&words).unwrap();
        let p = fold(&p, 0x2b02, true).expect("literal quad word");
        let or = p.iter().find(|i| i.name() == "S_OR_B32").unwrap();
        assert_eq!(or.words(), 2);
        assert_eq!(or.raw[0] & 0xffff, 0x80ff);
        assert_eq!(or.raw[1], 0x80000000);
        let plan = super::snapshot::prove_discard(&p, users, true).unwrap();
        assert_eq!(plan.samples, [[0, sampler]]);
        let mut text = String::new();
        plan.emit_samples(&mut text, 0).unwrap();
        assert!(text.contains(&format!(
            "{{ {sampler}u, 0, 0, 2147483648u }}, .literal_word3 = true"
        )));
        if entry {
            assert!(super::snapshot::prove_discard(&p, users - 1, true).is_err());
        } else {
            let mut pending = words.clone();
            pending[5] = 0xbf800000;
            let p = Isa::Ps5.decode_all(&pending).unwrap();
            let p = fold(&p, 0x2b02, true).unwrap();
            let reason = super::snapshot::prove_discard(&p, users, true)
                .err()
                .unwrap();
            assert!(reason.contains("pending overwrite"), "{reason}");
        }
        for bit in [12, 27, 28, 29] {
            words[18] = 1 << bit;
            let p = Isa::Ps5.decode_all(&words).unwrap();
            let reason = fold(&p, 0x2b02, true).err().unwrap();
            assert!(reason.contains("literal sets bits"), "{reason}");
        }
    }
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
        let literal = std::env::var_os("RELIFT_QUAD_LITERAL").is_some();
        let mut code = words.to_vec();
        let direct = std::env::var_os("RELIFT_QUAD_DIRECT").is_some();
        let moved = std::env::var_os("RELIFT_QUAD_MOVED").is_some();
        if moved {
            code.splice(17..18, [0xbe8003ff, 0x80000000, 0x881b6a00]);
        } else if direct {
            code[16] = 0x8f1b8c6a;
            code[17] = 0xbf800000;
        } else if literal {
            code[24] += 4;
            code[15..25].rotate_left(3);
            code.splice(24..25, [0x881b6aff, 0x80000000]);
        }
        let p = Isa::Ps5.decode_all(&code).unwrap();
        let p = fold(&p, 0x2b02, true).unwrap();
        let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
        assert_eq!(
            plan.samples,
            [[0, if literal || direct || moved { 41 } else { 8 }]]
        );
        let mut options = Options::graphics(Stage::Pixel, 2, 0x2b02);
        options.wave64 = true;
        options.color_format = 9;
        options.float_mode = 0xc0;
        options.ieee = false;
        options.combined_sampler = true;
        options.dx10_clamp = Some(false);
        if moved {
            let mut undefined = code.clone();
            undefined[17] = 0xbe8a03ff;
            undefined[19] = 0x881b6a0a;
            let bad = Isa::Ps5.decode_all(&undefined).unwrap();
            let bad = fold(&bad, 0x2b02, true).unwrap();
            let why = lower_pixel_discard_snapshot(&bad, &options).unwrap_err();
            assert!(
                why.to_string()
                    .contains("conditional scalar or coverage dependencies")
            );
        }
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

#[test]
fn discard_zero_quad_sampler_direct() {
    let mut words = super::pixel_tests::ZERO_QUAD;
    words[16] = 0x8f1b8c6a;
    words[17] = 0xbf800000;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let p = fold(&p, 0x2b02, true).expect("direct quad word");
    let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
    assert_eq!(plan.samples, [[0, 41]]);
    let mut text = String::new();
    plan.emit_samples(&mut text, 0).unwrap();
    assert!(text.contains("{ 41u, 0, 0, 0u }, .literal_word3 = true"));
    for (at, word, reason) in [
        (15, 0xbeea2d0c, "mask not proved zero"),
        (16, 0x8f1a8c6a, "no word-three OR"),
        (17, 0xbe9b0380, "no word-three OR"),
        (26, 0x00240804, "no word-three OR"),
    ] {
        let mut bad = words;
        bad[at] = word;
        let p = Isa::Ps5.decode_all(&bad).unwrap();
        let why = fold(&p, 0x2b02, true).err().unwrap();
        assert!(why.contains(reason), "{at}: {why}");
    }
    words[5] = 0xbf800000;
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let p = fold(&p, 0x2b02, true).unwrap();
    let why = super::snapshot::prove_discard(&p, 2, true).err().unwrap();
    assert!(why.contains("pending overwrite"), "{why}");
}

#[test]
fn discard_zero_quad_sampler_moved() {
    let mut words = super::pixel_tests::ZERO_QUAD.to_vec();
    words.splice(17..18, [0xbe8a03ff, 0x80000000, 0x881b6a0a]);
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let p = fold(&p, 0x2b02, true).expect("moved quad word");
    let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
    let mut text = String::new();
    plan.emit_samples(&mut text, 0).unwrap();
    assert!(text.contains("{ 41u, 0, 0, 2147483648u }, .literal_word3 = true"));
    let mut bypass = words.clone();
    bypass.insert(17, 0xbf840002);
    let p = Isa::Ps5.decode_all(&bypass).unwrap();
    assert_eq!(fold(&p, 0x2b02, true).err().unwrap(), "quad sampler word");
    for (bit, field) in [
        (12, "12..27"),
        (27, "12..27"),
        (28, "28..29"),
        (29, "28..29"),
    ] {
        words[18] = 1 << bit;
        let p = Isa::Ps5.decode_all(&words).unwrap();
        let p = fold(&p, 0x2b02, true).unwrap();
        let why = super::snapshot::prove_discard(&p, 2, true).err().unwrap();
        assert_eq!(why, format!("quad sampler literal sets bits {field}"));
    }
}

#[test]
fn discard_zero_quad_sampler_moved_frozen() {
    let mut words = super::pixel_tests::ZERO_QUAD.to_vec();
    words.splice(17..18, [0xbe8a031b, 0x881b0a6a]);
    let prove = |words: &[u32]| {
        let p = Isa::Ps5.decode_all(words).unwrap();
        let p = fold(&p, 0x2b02, true).unwrap();
        super::snapshot::prove_discard(&p, 2, true)
    };
    assert_eq!(prove(&words).unwrap().samples, [[0, 8]]);
    words[17] = 0xbe8a031a;
    let why = prove(&words).err().unwrap();
    assert!(why.contains("split source"), "{why}");
    words[17] = 0xbe8a031b;
    words[5] = 0xbf800000;
    let why = prove(&words).err().unwrap();
    assert!(why.contains("unavailable scalar"), "{why}");
}

#[test]
fn discard_scheduled_sample() {
    use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_discard_snapshot};
    use std::fmt::Write;
    let mut options = Options::graphics(Stage::Pixel, 2, 0x2b02);
    options.wave64 = true;
    options.color_format = 9;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    options.dx10_clamp = Some(false);
    let mut text = String::new();
    for (index, scale) in [0.0625_f32, 0.125, 0.25].into_iter().enumerate() {
        let lower = |body: &[u32]| {
            let mut code = super::pixel_tests::ZERO_QUAD.to_vec();
            code[8..10].fill(0xbf800000);
            code[19] = scale.to_bits();
            code[24] += body.len() as u32 - 1;
            code.splice(27..28, body.iter().copied());
            let p = Isa::Ps5.decode_all(&code).unwrap();
            let p = fold(&p, 0x2b02, true).unwrap();
            let plan = super::snapshot::prove_discard(&p, 2, true).unwrap();
            assert_eq!(plan.samples, [[0, 8]]);
            lower_pixel_discard_snapshot(&p, &options)
        };
        let mut body = [
            0x7e180d02, 0x401a090c, 0x3f800000, 0x7d1008f9, 0x0606000c, 0xbf8c3f70,
        ];
        let spv = lower(&body).expect("scheduled sample");
        body[5] = 0xbf8c0000;
        assert_eq!(lower(&body).unwrap(), spv);
        body[5] = 0xbf8c3f70;
        body.rotate_right(1);
        assert_eq!(lower(&body).unwrap(), spv);
        for bad in [0x7e180d08, 0x7e160d02, 0x10181702, 0x7e180d0a] {
            let why = lower(&[bad, 0xbf8c3f70]).unwrap_err().to_string();
            assert!(why.contains("pending sample result"), "{why}");
        }
        for [op, arg] in [
            [0x7d1008f9, 0x06060008],
            [0x7d1016f9, 0x06060002],
            [0x401a1502, 0x3f800000],
            [0x021a08f9, 0x0606060a],
            [0x021a12f9, 0x06060604],
            [0xd564000c, 0x00000907],
            [0xd5640007, 0x00000902],
        ] {
            let why = lower(&[op, arg, 0xbf8c3f70]).unwrap_err().to_string();
            assert!(why.contains("pending sample result"), "{why}");
        }
        for bad in [0xbf800000, 0xbf8c3f71, 0xbf8c7f70] {
            let why = lower(&[bad]).unwrap_err().to_string();
            assert!(why.contains("missing sample vmcnt(0)"), "{why}");
        }
        body.rotate_left(1);
        let survivors = |change: Option<(usize, u32)>| {
            let mut code = super::pixel_tests::ZERO_QUAD.to_vec();
            code[0] = 0xbefc0308;
            code[6] = 0xbe86047e;
            code[8..10].fill(0xbf800000);
            code[19] = scale.to_bits();
            code.insert(28, 0xbefe0406);
            code.splice(27..28, body.iter().copied());
            code.splice(
                21..25,
                [
                    0x7c0804ff,
                    0x41880000,
                    0x8a866a06,
                    0xbf840007 + body.len() as u32,
                    0xbefe0a06,
                ],
            );
            if let Some((at, word)) = change {
                code[at] = word;
            }
            let p = Isa::Ps5.decode_all(&code).unwrap();
            let p = fold(&p, 0x2b02, true).unwrap();
            if change.is_none() {
                let plan = super::snapshot::prove_discard(&p, 8, true).unwrap();
                assert_eq!(plan.samples, [[0, 8]]);
            }
            let mut launch = options.clone();
            launch.user_sgprs = 8;
            lower_pixel_discard_snapshot(&p, &launch)
        };
        let spv = survivors(None).expect("in-place saved coverage");
        for change in [
            (7, 0xbf800000),
            (23, 0x8a866a04),
            (23, 0x8a867e06),
            (24, 0xbf840004 + body.len() as u32),
            (28 + body.len(), 0xbefe0404),
        ] {
            assert!(survivors(Some(change)).is_err(), "{change:?}");
        }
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
    if let Some(path) = std::env::var_os("RELIFT_SCHEDULED_SAMPLE_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), text.as_bytes()).unwrap();
    }
}
