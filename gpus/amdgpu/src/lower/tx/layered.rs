use super::{Inst, LowerError, Options, Res, Stage, Variant, translate};

#[derive(Clone, Copy, PartialEq, Eq, Default)]
enum Origin {
    #[default]
    Empty,
    User(u32),
    Table(u32),
    Buffer(u32),
    Sampler(u32),
    Counter,
    Index,
}

fn reject(field: &str) -> LowerError {
    LowerError::Unsupported(format!("pixel layered sample {field}"))
}

/// Prove the two pointer chains and the split T# before replacing scalar
/// loads with the ordered draw snapshot. A dependent use must see LGKM=0.
fn descriptors(p: &[Inst]) -> Res<()> {
    use Origin::*;
    let mut s = [Empty; 128];
    let mut pending = [false; 128];
    for (k, v) in s[..6].iter_mut().enumerate() {
        *v = User(k as u32);
    }
    for i in p {
        let [w, x, ..] = i.raw;
        match i.name() {
            "S_INST_PREFETCH" => (),
            "S_WAITCNT" if w == 0xbf8c_c07f => pending.fill(false),
            "S_MOV_B32" if w & 255 < 128 && i.words() == 1 => {
                let src = (w & 127) as usize;
                let dst = (w >> 16 & 127) as usize;
                if pending[src] || pending[dst] || s[src] == Empty || !(dst < 106 || dst == 124) {
                    return Err(reject("scalar dependency"));
                }
                s[dst] = s[src];
            }
            "S_LSHL_B32" if w == 0x8f6a_8404 && s[4] == User(4) && !pending[4] => s[106] = Index,
            "S_LOAD_DWORD"
            | "S_LOAD_DWORDX2"
            | "S_LOAD_DWORDX4"
            | "S_LOAD_DWORDX8"
            | "S_BUFFER_LOAD_DWORDX4" => {
                let root = (w as usize & 63) * 2;
                let dst = (w as usize >> 6) & 127;
                let offset = x & 0x1f_ffff;
                let (count, first, make): (usize, u32, fn(u32) -> Origin) =
                    match (w & !0x1fff, x >> 25, offset, s[root], s[root + 1]) {
                        (0xf40c_0000, 125, 8 | 48, User(2), User(3)) => (8, offset, Table),
                        (0xf404_0000, 125, 40, User(2), User(3)) => (2, offset, Table),
                        (0xf400_0000, 125, 0, Table(8), Table(12)) if dst == 107 => {
                            (1, 0, |_| Counter)
                        }
                        (0xf408_0000, 125, 0, User(0), User(1)) => (4, 0, Buffer),
                        (0xf428_0000, 106, 0, Buffer(0), Buffer(4))
                            if root <= 102
                                && s[root + 2..root + 4] == [Buffer(8), Buffer(12)]
                                && !pending[root + 2]
                                && !pending[root + 3]
                                && s[106] == Index =>
                        {
                            (4, 0, Sampler)
                        }
                        _ => return Err(reject("scalar address")),
                    };
                if pending[root]
                    || pending[root + 1]
                    || x & 0x01e0_0000 != 0
                    || dst + count > 108
                    || (count > 1 && (!dst.is_multiple_of(count.min(4)) || dst + count > 106))
                    || pending[dst..dst + count].contains(&true)
                {
                    return Err(reject("scalar load timing"));
                }
                for k in 0..count {
                    s[dst + k] = make(first + 4 * k as u32);
                    pending[dst + k] = true;
                }
            }
            _ => return Err(reject("scalar operation")),
        }
    }
    if s[124] != User(5)
        || s[107] != Counter
        || pending[107]
        || pending[..8].contains(&true)
        || (0..8).any(|k| s[k] != Table(16 + 4 * k as u32) || s[24 + k] != Table(48 + 4 * k as u32))
        || (0..4).any(|k| s[8 + k] != Sampler(4 * k as u32))
    {
        return Err(reject("descriptor origins"));
    }
    Ok(())
}

/// RDNA 2 §8.2, §10.4. Require integer, masked XY-layer coordinates and
/// the independent perspective UV and alpha inputs before admitting a fetch.
fn coordinates(p: &[Inst]) -> Res<()> {
    let [
        layer,
        x,
        y,
        u,
        v,
        lmask,
        xmask,
        ymask,
        u2,
        v2,
        a,
        load,
        lgkm,
        sample,
        a2,
        vm,
    ] = p
    else {
        return Err(reject("coordinates"));
    };
    let cvt = |i: &Inst, d, s| {
        i.name() == "V_CVT_I32_F32"
            && i.encoding().name == "ENC_VOP1"
            && i.field("VDST") == Some(d)
            && i.field("SRC0") == Some(s)
    };
    let mask = |i: &Inst, d, s, k: u32| {
        i.name() == "V_AND_B32"
            && i.encoding().name == "ENC_VOP2"
            && i.field("VDST") == Some(d)
            && i.field("VSRC1") == Some(s)
            && i.field("SRC0") == Some(128 + k)
    };
    if !cvt(layer, 4, 107)
        || !cvt(x, 5, 258)
        || !cvt(y, 6, 259)
        || !mask(lmask, 7, 4, 31)
        || !mask(xmask, 5, 5, 63)
        || !mask(ymask, 6, 6, 63)
    {
        return Err(reject("coordinate mask"));
    }
    for (first, second, dst, attr, channel) in
        [(u, u2, 2, 1, 0), (v, v2, 3, 1, 1), (a, a2, 0, 0, 3)]
    {
        for (i, op, src) in [
            (first, "V_INTERP_P1_F32", 0),
            (second, "V_INTERP_P2_F32", 1),
        ] {
            if i.name() != op
                || i.field("VDST") != Some(dst)
                || i.field("VSRC") != Some(src)
                || i.field("ATTR") != Some(attr)
                || i.field("ATTRCHAN") != Some(channel)
            {
                return Err(reject("interpolation"));
            }
        }
    }
    if load.name() != "IMAGE_LOAD"
        || load.words() != 2
        || load.raw[0] != 0xf000_0128
        || load.raw[1] != 0x605
        || lgkm.raw[0] != 0xbf8c_c07f
    {
        return Err(reject("2D array fetch"));
    }
    if sample.name() != "IMAGE_SAMPLE"
        || sample.words() != 2
        || sample.raw[0] & !1 != 0xf080_0f08
        || sample.raw[1] != 0x0046_0202
        || vm.raw[0] != 0xbf8c_3f71
    {
        return Err(reject("2D sample"));
    }
    Ok(())
}

fn blend(p: &[Inst]) -> Res<()> {
    let [mad, wait, mul, add, bfi, sqrt, mac, rgba @ .., rg, ba] = p else {
        return Err(reject("blend"));
    };
    if mad.name() != "V_MAD_F32"
        || mad.raw[0] != 0xd541_0001
        || mad.raw[1] != 244 | 262 << 9 | 243 << 18
        || wait.raw[0] != 0xbf8c_3f70
        || mul.raw[0] != 0x1000_0105
    {
        return Err(reject("sample readiness"));
    }
    if add.name() != "V_ADD_F32"
        || add.raw[0] != 0x060a_02f9
        || add.raw[1] != 0x3686_06f2
        || bfi.name() != "V_BFI_B32"
        || bfi.raw[0] != 0xd54a_0001
        || bfi.raw[1] != 255 | 242 << 9 | 257 << 18
        || bfi.words() != 3
    {
        return Err(reject("absolute subtraction or sign selection"));
    }
    if sqrt.name() != "V_SQRT_F32"
        || sqrt.encoding().name != "ENC_VOP1"
        || sqrt.field("SRC0") != Some(261)
        || sqrt.field("VDST") != Some(5)
        || mac.name() != "V_MAC_F32"
        || mac.raw[0] != 0xd51f_0001
        || mac.raw[1] != 257 | 261 << 9 | 2 << 29
    {
        return Err(reject("square root or correction"));
    }
    if rgba.len() != 4
        || rgba.iter().zip([2, 3, 4, 0]).any(|(i, d)| {
            i.name() != "V_MADMK_F32"
                || i.words() != 2
                || i.raw[0] != 0x4000_0101 | d << 17 | d << 9
        })
        || rg.raw[0] != 0x5e02_0702
        || ba.raw[0] != 0x5e00_0104
    {
        return Err(reject("packed color"));
    }
    Ok(())
}

pub fn lower_layered_sample(p: &[Inst], o: &Options) -> Res<Vec<u32>> {
    if o.stage != Stage::Pixel
        || o.known_answer
        || o.user_sgprs != 5
        || !o.wave64
        || o.ps_input_addr != 0x302
        || o.color_format != 4
        || o.ieee
        || o.float_mode != 0xc0
        || o.dx10_clamp != Some(true)
        || !o.combined_sampler
        || o.native_f32_flush
        || p.iter().any(|i| i.isa != crate::Isa::Ps5)
    {
        return Err(reject("launch"));
    }
    let split = p
        .iter()
        .position(|i| i.name() == "S_MOV_B64")
        .ok_or_else(|| reject("save EXEC"))?;
    descriptors(&p[..split])?;
    let [save, wqm, ops @ .., restore, export, end] = &p[split..] else {
        return Err(reject("body"));
    };
    if save.raw[0] != 0xbe94_047e
        || wqm.raw[0] != 0xbefe_0a7e
        || restore.raw[0] != 0xbefe_0414
        || export.raw[0] != 0xf800_1c0f
        || export.raw[1] & 65535 != 1
        || end.raw[0] != 0xbf81_0000
    {
        return Err(reject("EXEC or MRT0"));
    }
    let (coords, math) = ops
        .split_at_checked(16)
        .ok_or_else(|| reject("missing coordinates"))?;
    coordinates(coords)?;
    blend(math)?;
    let mut body = ops.to_vec();
    body.extend([*export, *end]);
    translate(&body, o, Variant::LayeredSample)
}
