//! PS5 control flow, RDNA 2 SOPP and EXP.

use super::Inst;
pub(super) use relift_gpu_amdgpu::lower::PixelLaunch as Launch;

pub(super) mod buffered;
pub(super) mod depth;
pub(super) mod loops;
mod mix;
pub(super) mod mixed;
pub(super) mod multiplier;
pub(super) mod planes;
mod vector;

#[cfg(test)]
mod mix_tests;

pub(super) use relift_gpu_amdgpu::lower::mrt_exports;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Undefined,
    First(u8),
    FirstHalf(u16),
    Center(u8),
    Bounded(u8),
    Pending,
    Ready,
    PartialHalf(u8),
    Packed,
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct State {
    values: [Value; 256],
    primitive: bool,
    uniform_scc: bool,
    scalars: u128,
    exported: bool,
}

impl State {
    fn scalar(&self, source: u32, pair: bool) -> bool {
        match source {
            0..=106 if !pair || source.is_multiple_of(2) => {
                let mask = if pair { 3 } else { 1 };
                (self.scalars >> source) & mask == mask
            }
            128..=208 | 255 => true,
            _ => false,
        }
    }

    fn scalar_op(&mut self, i: &Inst, users: u32) -> Result<(), String> {
        let w = i.raw[0];
        let d = w >> 16 & 127;
        let wide = i.name().ends_with("_B64");
        if d < users {
            return Err("pixel user SGPR overwritten".into());
        }
        if d == users {
            return Err("pixel primitive mask overwritten".into());
        }
        let vcc_low = d == 106 && i.name() == "S_LSHL_B32";
        if (d > 105 && !vcc_low) || wide && d & 1 != 0 {
            return Err("pixel scalar pair destination".into());
        }
        let select = i.name() == "S_CSELECT_B64";
        let mov = matches!(i.name(), "S_MOV_B32" | "S_MOV_B64");
        if select && !self.uniform_scc {
            return Err("pixel undefined SCC on incoming edge".into());
        }
        if !self.scalar(w & 255, wide) || (!mov && !self.scalar(w >> 8 & 255, wide)) {
            return Err("pixel undefined scalar source".into());
        }
        self.scalars |= (if wide { 3 } else { 1 }) << d;
        if !select && !mov {
            self.uniform_scc = true;
        }
        Ok(())
    }

    fn require(&self, reg: u32) -> Result<Value, String> {
        match self.values[reg as usize] {
            Value::Undefined => Err("pixel undefined VGPR on incoming edge".into()),
            Value::Pending => Err("pixel sample not ready".into()),
            Value::First(_) | Value::FirstHalf(_) => Err("pixel incomplete interpolation".into()),
            Value::PartialHalf(_) => Err("pixel partial VGPR".into()),
            value => Ok(value),
        }
    }

    fn interpolate(&mut self, i: &Inst) -> Result<u32, String> {
        self.interpolate_center(i, false)
    }

    fn interpolate_center(&mut self, i: &Inst, reuse_i: bool) -> Result<u32, String> {
        self.interpolate_params(i, reuse_i, 4)
    }

    fn interpolate_params(&mut self, i: &Inst, reuse_i: bool, channels: u8) -> Result<u32, String> {
        if !self.primitive {
            return Err("pixel interpolation without primitive mask".into());
        }
        let first = i.name() == "V_INTERP_P1_F32";
        let dst = (i.raw[0] >> 18 & 255) as usize;
        if self.values[dst] == Value::Pending {
            return Err("pixel interpolation overwrites pending sample".into());
        }
        if first && self.values[0] != Value::Undefined {
            return Err("pixel interpolation reads overwritten I".into());
        }
        if !first && self.values[1] != Value::Undefined {
            return Err("pixel interpolation reads overwritten J".into());
        }
        if dst == 1 || dst == 0 && !reuse_i {
            return Err("pixel interpolation overwrites center I/J".into());
        }
        if i.encoding().name != "ENC_VINTRP" || i.field("VSRC") != Some(u32::from(!first)) {
            return Err("pixel interpolation requires center I/J".into());
        }
        let attr = (i.raw[0] >> 8) as u8;
        if first {
            if attr >= channels {
                return Err("pixel interpolation requires ATTR0".into());
            }
            self.values[dst] = Value::First(attr);
        } else {
            match self.values[dst] {
                Value::First(a) if a == attr => self.values[dst] = Value::Center(a),
                Value::First(_) => return Err("pixel P2 attribute mismatch".into()),
                _ => return Err("pixel P2 without matching P1".into()),
            }
        }
        Ok(if attr >= 4 {
            1 << 17
        } else if attr >= 2 {
            128
        } else {
            0
        })
    }

    fn join(&mut self, other: Self) -> Result<(), String> {
        if self.exported != other.exported {
            return Err("pixel export missing on one path".into());
        }
        self.uniform_scc &= other.uniform_scc;
        self.scalars &= other.scalars;
        self.primitive &= other.primitive;
        for (live, incoming) in self.values.iter_mut().zip(other.values) {
            if matches!(incoming, Value::Pending) || *live == Value::Pending {
                return Err("pixel sample not ready at join".into());
            }
            if *live != incoming {
                *live = match (*live, incoming) {
                    (
                        Value::Ready | Value::Center(_) | Value::Packed,
                        Value::Ready | Value::Center(_) | Value::Packed,
                    ) => Value::Ready,
                    _ => Value::Undefined,
                };
            }
        }
        Ok(())
    }
}

/// An exact covered fragment starts live. Nothing below changes EXEC,
/// reads another lane or has side effects. Helpers cannot influence active
/// lanes; only the terminal MRT0 VM publishes a result. The runtime checks
/// single-sample late-Z state with depth, stencil and kill disabled.
fn projected(program: &[Inst], users: u32, colour: u32) -> Result<u32, String> {
    let [first, body @ .., exp, end] = program else {
        return Err("PS unknown helper/entry mask".into());
    };
    if users > 32
        || first.raw[0] != 0xbefc0300 | users
        || exp.raw[0] != if colour == 4 { 0xf8001c0f } else { 0xf800180f }
        || end.name() != "S_ENDPGM"
    {
        return Err("PS projected entry or terminal MRT0 VM".into());
    }
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: true,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    let mut flags = 32768 | 256;
    let mut flow = Vec::new();
    let mut body = body.iter();
    while let Some(i) = body.next() {
        if i.name() == "IMAGE_SAMPLE" {
            let a = i.raw[1] & 255;
            let d = (i.raw[1] >> 8 & 255) as usize;
            if colour != 4
                || users != 12
                || flags & 2 != 0
                || i.raw[0] != 0xf0800108
                || i.raw[1] >> 16 != 0x40
                || a == 255
                || d < 2
                || state.require(a)? != Value::Center(0)
                || state.require(a + 1)? != Value::Center(1)
                || body.next().is_none_or(|w| w.raw[0] != 0xbf8c3f70)
            {
                return Err(
                    "PS projected sample needs direct center XY, single texture and VM wait".into(),
                );
            }
            flags |= 2 | 16;
            state.values[d] = Value::Ready;
            continue;
        }
        if colour == 4
            && i.name() == "V_CVT_PKRTZ_F16_F32"
            && i.encoding().name == "ENC_VOP2"
            && i.raw[0] & 256 != 0
        {
            state.require(i.raw[0] & 255)?;
            state.require(i.raw[0] >> 9 & 255)?;
            let dst = (i.raw[0] >> 17 & 255) as usize;
            if dst < 2 {
                return Err("PS pack overwrites center I/J".into());
            }
            state.values[dst] = Value::Packed;
            continue;
        }
        if matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32") {
            flags |= state.interpolate(i)?;
            continue;
        }
        let src = i.raw[0] & 511;
        if src >= 256 {
            state.require(src - 256)?;
        } else if !state.scalar(src, false) && !matches!(src, 240..=248) {
            return Err("PS observable wave packing".into());
        }
        let compare = i.encoding().name == "ENC_VOPC"
            && i.name().starts_with("V_CMP_")
            && (i.name().ends_with("_U32") || i.name().ends_with("_I32"));
        if i.words() != 1 || !(compare || matches!(i.name(), "V_MOV_B32" | "V_CNDMASK_B32")) {
            return Err("PS unknown helper/entry mask".into());
        }
        if compare || i.name() == "V_CNDMASK_B32" {
            state.require(i.raw[0] >> 9 & 255)?;
        }
        if !compare {
            let dst = (i.raw[0] >> 17 & 255) as usize;
            if dst < 2 {
                return Err("PS overwrites center I/J".into());
            }
            state.values[dst] = Value::Ready;
        }
        flow.push(*i);
    }
    flow.push(*end);
    let count = if colour == 4 { 2 } else { 4 };
    for &reg in &exp.raw[1].to_le_bytes()[..count] {
        if state.require(u32::from(reg))? != Value::Packed && colour == 4 {
            return Err("PS projected FP16 requires packed pairs".into());
        }
    }
    if ![false, true]
        .iter()
        .all(|&wide| relift_gpu_amdgpu::lower::vertex_lane_local(&flow, wide))
    {
        return Err("PS observable wave packing".into());
    }
    Ok(flags)
}

/// Straight-line products of perspective-center parameters. P1 and P2 may be
/// scheduled apart, and a destination may replace I or J after its last use.
/// Every operation is lane-local and EXEC stays the covered fragment.
pub(super) fn arithmetic(body: &[Inst], export: &Inst, end: &Inst) -> Result<u32, String> {
    packed_center(body, export, end, false).map(|flags| flags | (1 << 30))
}

pub(super) fn center_rg(mut program: &[Inst], users: u32) -> Option<u32> {
    while let [hint, rest @ ..] = program
        && matches!(hint.name(), "S_INST_PREFETCH" | "S_NOP")
    {
        program = rest;
    }
    let [first, body @ .., export, end] = program else {
        return None;
    };
    if first.raw[0] != 0xbefc0300 | users
        || !body.iter().all(|i| {
            matches!(
                i.name(),
                "V_INTERP_P1_F32" | "V_INTERP_P2_F32" | "V_CVT_PKRTZ_F16_F32"
            )
        })
    {
        return None;
    }
    packed_center(body, export, end, true).ok()
}

fn packed_center(body: &[Inst], export: &Inst, end: &Inst, rg: bool) -> Result<u32, String> {
    #[derive(Clone, Copy, PartialEq, Eq)]
    enum Lane {
        Undefined,
        First(u32),
        Ready,
        Packed,
    }
    let done = if rg { 0xf8001c03 } else { 0xf8001c0f };
    if end.name() != "S_ENDPGM" || export.name() != "EXP" || export.raw[0] != done {
        return Err("arithmetic pixel requires packed MRT0 FP16 DONE VM".into());
    }
    let mut lanes = [Lane::Undefined; 256];
    let mut center = [true; 2];
    let mut flags = 256;
    let ready = |lanes: &[Lane; 256], reg: u32| lanes[reg as usize & 255] == Lane::Ready;
    for i in body {
        let w = i.raw[0];
        let (dst, value) = match (i.name(), i.encoding().name) {
            (name @ ("V_INTERP_P1_F32" | "V_INTERP_P2_F32"), "ENC_VINTRP") => {
                let second = name == "V_INTERP_P2_F32";
                let (dst, attr) = (w >> 18 & 255, w >> 8 & 255);
                if w & 255 != u32::from(second) || !center[usize::from(second)] {
                    return Err("arithmetic pixel interpolation needs center I/J".into());
                }
                if second && lanes[dst as usize] != Lane::First(attr) {
                    return Err("arithmetic pixel P2 without matching P1".into());
                }
                if !second && dst == 1 {
                    return Err("arithmetic pixel P1 overwrites J".into());
                }
                match attr >> 2 {
                    0 if attr >= 2 => flags |= 128,
                    0 => {}
                    1 => flags |= 0x20000,
                    n @ 2..=30 => flags = flags.max((n << 24) | (flags & 0xffffff)),
                    _ => return Err("arithmetic pixel parameter".into()),
                }
                (
                    dst,
                    if second {
                        Lane::Ready
                    } else {
                        Lane::First(attr)
                    },
                )
            }
            (name @ ("V_MUL_F32" | "V_MAC_F32" | "V_CVT_PKRTZ_F16_F32"), "ENC_VOP2") => {
                let dst = w >> 17 & 255;
                if w & 256 == 0
                    || !ready(&lanes, w)
                    || !ready(&lanes, w >> 9)
                    || name == "V_MAC_F32" && !ready(&lanes, dst)
                {
                    return Err("arithmetic pixel undefined VGPR".into());
                }
                let packed = name == "V_CVT_PKRTZ_F16_F32";
                (dst, if packed { Lane::Packed } else { Lane::Ready })
            }
            ("V_CVT_PKRTZ_F16_F32", "ENC_VOP3") if rg => {
                let v = i.raw[1];
                if w & 0xff00 != 0
                    || !matches!(v >> 18, 0 | 128 | 2048 | 2176)
                    || v & 256 == 0
                    || v >> 17 & 1 == 0
                    || !ready(&lanes, v)
                    || !ready(&lanes, v >> 9)
                {
                    return Err("center RG pack sources or modifiers".into());
                }
                (w & 255, Lane::Packed)
            }
            ("V_MAC_F32", "ENC_VOP3") => {
                let v = i.raw[1];
                let dst = w & 255;
                if w >> 8 & 0x7f != 0 || v & 256 == 0 || v >> 17 & 1 == 0 || v >> 18 != 0 {
                    return Err("arithmetic pixel MAC modifiers or scalar source".into());
                }
                if !ready(&lanes, v) || !ready(&lanes, v >> 9) || !ready(&lanes, dst) {
                    return Err("arithmetic pixel undefined VGPR".into());
                }
                if w & 1 << 15 != 0 {
                    flags |= 8192;
                }
                (dst, Lane::Ready)
            }
            (name, _) => return Err(format!("arithmetic pixel unsupported {name}")),
        };
        if matches!(lanes[dst as usize], Lane::First(_)) && i.name() != "V_INTERP_P2_F32" {
            return Err("arithmetic pixel overwrites pending P1".into());
        }
        if dst < 2 {
            center[dst as usize] = false;
        }
        lanes[dst as usize] = value;
    }
    if lanes.iter().any(|lane| matches!(lane, Lane::First(_))) {
        return Err("arithmetic pixel incomplete interpolation".into());
    }
    let pairs = if rg { 1 } else { 2 };
    for reg in &export.raw[1].to_le_bytes()[..pairs] {
        if lanes[usize::from(*reg)] != Lane::Packed {
            return Err("arithmetic pixel export requires PKRTZ pairs".into());
        }
    }
    Ok(flags)
}

pub(super) fn packed_z(program: &[Inst]) -> bool {
    let [body @ .., export, end] = program else {
        return false;
    };
    if end.name() != "S_ENDPGM" || export.name() != "EXP" || export.raw[0] != 0xf8001c0f {
        return false;
    }
    let mut z = true;
    let mut packed = [false; 256];
    let mut moved = [false; 256];
    for i in body {
        let [w, v, ..] = i.raw;
        let (dst, from_z) = match (i.name(), i.encoding().name) {
            ("S_INST_PREFETCH" | "S_NOP", _) => continue,
            ("V_MOV_B32", "ENC_VOP1" | "VOP1_INST_LITERAL") if matches!(w & 511, 128..=208 | 240..=248 | 255) => {
                (w >> 17 & 255, false)
            }
            ("V_CVT_PKRTZ_F16_F32", "ENC_VOP3")
                if z && w & 0xff00 == 0
                    && matches!(v >> 18, 0 | 128)
                    && v & 511 == 258
                    && matches!(v >> 9 & 511, 128..=208 | 240..=248) =>
            {
                (w & 255, true)
            }
            _ => return false,
        };
        z &= dst != 2;
        packed[dst as usize] = from_z;
        moved[dst as usize] = !from_z;
    }
    let [a, b, ..] = export.raw[1].to_le_bytes().map(usize::from);
    packed[a] && moved[b] || moved[a] && packed[b]
}

pub(super) fn fallback(
    program: &[Inst],
    users: u32,
    colour: u32,
    inputs: u32,
    mode: u32,
    reason: String,
) -> Result<u32, String> {
    if program
        .iter()
        .any(|i| i.name() == "S_WQM_B64" || i.encoding().name.ends_with("DPP16"))
    {
        if (users, colour, inputs, mode) == (4, 4, 0x302, 0xc0000) {
            let clamp = relift_gpu_amdgpu::lower::prove_position_quad(program)?;
            return Ok(1 | 2048 | if clamp { 8192 } else { 0 });
        }
        if (users, colour, inputs, mode) != (4, 9, 2, 0xc0000) {
            return Err("pixel quad launch".into());
        }
        let clamp = relift_gpu_amdgpu::lower::prove_quad(program)?;
        if program
            .iter()
            .any(relift_gpu_amdgpu::lower::quad_permutation)
        {
            return Ok(256 | 65536);
        }
        return Ok(256 | 2048 | if clamp { 8192 } else { 0 });
    }
    if !program.iter().any(|i| i.name().starts_with("S_CBRANCH_")) {
        if matches!((colour, inputs, mode), (4 | 9, 2, 0xc0000))
            && program.iter().any(|i| i.name() == "V_CNDMASK_B32")
            && program.iter().any(|i| i.name() == "V_INTERP_P2_F32")
        {
            return projected(program, users, colour);
        }
        return Err(reason);
    }
    if users > 32 || inputs & !0xf02 != 0 || mode != 0xc0000 {
        return Err(
            "pixel branch requires at most 32 users, center or position inputs and mode c0".into(),
        );
    }
    let flags = match prove(program, users, colour, false) {
        Err(reason)
            if reason == "pixel undefined VGPR on incoming edge"
                && inputs & 0x302 == 0x302
                && !program.iter().any(|i| i.name().starts_with("V_INTERP_")) =>
        {
            return prove_edges(program, users, colour, false, 0x302, false);
        }
        result => result?,
    };
    if inputs != 2 && flags & 4 == 0 {
        return Err("pixel branch requires dead launch inputs outside center".into());
    }
    Ok(flags)
}

/// Straight-line center sampling: both coordinate channels originate in
/// PARAM1, and no lane reads a result before its VM completion.
pub(super) fn prove_inline_sampler(body: &[Inst], users: u32) -> Result<(), String> {
    prove_sampler_inputs(body, users, 2, 1)
}

pub(super) fn prove_sampler_inputs(
    body: &[Inst],
    users: u32,
    declared: u32,
    samples: u32,
) -> Result<(), String> {
    let wide = users == 5 && (3..=8).contains(&declared);
    let paired = samples == 2;
    let center = declared == 1;
    let attribute_channels = if center {
        2
    } else if paired {
        8
    } else if wide {
        (4 * declared) as u8
    } else {
        6
    };
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    };
    let mut sampled = 0;
    let mut channels = 0u32;
    let curve = body.iter().any(|i| i.name() == "V_CMPX_NLE_F32");
    let mut saved = None;
    let mut literals = 0u128;
    for (index, i) in body.iter().enumerate() {
        let w = i.raw[0];
        let source = w & 511;
        let second = w >> 9 & 255;
        let dst = (w >> 17 & 255) as usize;
        match i.name() {
            "S_ENDPGM"
                if state.exported
                    && index == body.len() - 1
                    && sampled == samples
                    && (wide
                        || channels
                            == if center {
                                3
                            } else if paired {
                                0xff
                            } else {
                                0x3f
                            }
                        || (!paired && users == 5 && channels == 0x38))
                    && !state.values.contains(&Value::Pending) =>
            {
                return Ok(());
            }
            _ if state.exported => return Err("pixel inline sampler operation after export".into()),
            "S_MOV_B32" if w == (0xbefc0300 | users) => state.primitive = true,
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => {
                state.interpolate_params(i, true, attribute_channels)?;
                channels |= 1 << ((w >> 8) & 255);
            }
            "IMAGE_SAMPLE" if sampled < samples => {
                let xy = i.raw[1] & 255;
                let rgba = (i.raw[1] >> 8 & 255) as usize;
                let n = (i.raw[0] >> 8 & 15).count_ones() as usize;
                if xy == 255
                    || rgba + n > state.values.len()
                    || (!paired && rgba > 252)
                    || (!center && !curve && users != 5 && rgba < 2)
                    || !matches!((state.require(xy)?, state.require(xy + 1)?),
                        (Value::Center(a), Value::Center(b))
                            if b == a + 1 && (if center { a == 0 } else if paired { a % 2 == 0 } else { (wide || a == 4) && a % 4 == 0 }))
                {
                    return Err("pixel inline sampler PARAM1.xy coordinates or result".into());
                }
                if state.values[rgba..rgba + n].contains(&Value::Pending) {
                    return Err("pixel inline sampler pending sample overwritten".into());
                }
                state.values[rgba..rgba + n].fill(Value::Pending);
                sampled += 1;
            }
            "S_WAITCNT" if w == 0xbf8c3f70 && sampled != 0 => {
                for value in &mut state.values {
                    if *value == Value::Pending {
                        *value = Value::Ready;
                    }
                }
            }
            "S_MOV_B32" if curve && w & 255 == 255 && (w >> 16 & 127) < 106 => {
                literals |= 1 << (w >> 16 & 127)
            }
            "S_MOV_B64"
                if curve
                    && w == 0xbeea047e
                    && sampled == 1
                    && channels == 0x3f
                    && !state.values.contains(&Value::Pending) => {}
            "S_MOV_B64" if curve && w == 0xbefe046a => {
                let old: State = saved.take().ok_or("pixel curve without compare")?;
                for (v, prior) in state.values.iter_mut().zip(old.values) {
                    if *v != prior && !matches!(prior, Value::Ready | Value::Center(_)) {
                        *v = Value::Undefined;
                    }
                }
                literals = old.scalars;
            }
            "V_CMPX_NLE_F32" if curve => {
                for (select, reg) in [("S0", "VSRC0"), ("S1", "VSRC1")] {
                    let r = i.field(reg).ok_or("pixel curve compare source")?;
                    if i.field(select) == Some(0) {
                        state.require(r)?;
                    } else if r >= 106 || literals & (1 << r) == 0 {
                        return Err("pixel curve missing scalar".into());
                    }
                }
                state.scalars = literals;
                saved = Some(state);
            }
            "S_CBRANCH_EXECZ" if saved.is_some() => (),
            "V_LOG_F32" | "V_EXP_F32" if saved.is_some() && source >= 256 => {
                state.require(source - 256)?;
                state.values[dst] = Value::Ready;
            }
            "V_MADAK_F32" if saved.is_some() && source < 106 && literals & (1 << source) != 0 => {
                state.require(second)?;
                state.values[dst] = Value::Ready;
            }
            "V_MUL_F32"
                if curve
                    && source == 255
                    && i.words() == 2
                    && i.encoding().name == "VOP2_INST_LITERAL" =>
            {
                state.require(second)?;
                if state.values[dst] == Value::Pending {
                    return Err("pixel curve pending write".into());
                }
                state.values[dst] = Value::Ready;
            }
            "V_SUB_F32" if users == 5 && !curve => {
                let (a, b, dst) = match i.encoding().name {
                    "ENC_VOP2" => (source, 256 + second, dst),
                    "ENC_VOP3" if w & 0xff00 == 0 && i.raw[1] >> 18 == 0 => {
                        (i.raw[1] & 511, i.raw[1] >> 9 & 511, (w & 255) as usize)
                    }
                    _ => return Err("indexed sampler subtract encoding or modifiers".into()),
                };
                if a < 256 || b < 256 {
                    return Err("indexed sampler subtract requires VGPR sources".into());
                }
                for r in [a, b] {
                    if !matches!(state.require(r - 256)?, Value::Ready | Value::Center(_)) {
                        return Err("indexed sampler subtract requires FP32 sources".into());
                    }
                }
                if state.values[dst] == Value::Pending {
                    return Err("pixel inline sampler pending sample overwritten".into());
                }
                state.values[dst] = Value::Ready;
            }
            "V_MAD_F32" if users == 5 && !paired && !curve => {
                let v = i.raw[1];
                if i.encoding().name != "ENC_VOP3" || w & 0x7f00 != 0 || v >> 27 != 0 {
                    return Err("indexed sampler MAD encoding or modifiers".into());
                }
                for r in [v & 511, v >> 9 & 511, v >> 18 & 511] {
                    if r < 256 {
                        return Err("indexed sampler MAD requires VGPR sources".into());
                    }
                    if !matches!(state.require(r - 256)?, Value::Ready | Value::Center(_)) {
                        return Err("indexed sampler MAD requires FP32 sources".into());
                    }
                }
                let dest = (w & 255) as usize;
                if state.values[dest] == Value::Pending {
                    return Err("pixel inline sampler pending sample overwritten".into());
                }
                state.values[dest] = Value::Ready;
            }
            "V_MAC_F32" if !paired && users == 5 && sampled == 1 => {
                let (a, b, accum) = match i.encoding().name {
                    "ENC_VOP2" => (source, 256 + second, dst),
                    "ENC_VOP3" => {
                        let v = i.raw[1];
                        if w >> 8 & 0x7f != 0 || v >> 18 != 0 {
                            return Err("pixel inline sampler MAC modifiers".into());
                        }
                        (v & 511, v >> 9 & 511, (w & 255) as usize)
                    }
                    _ => return Err("pixel inline sampler MAC encoding".into()),
                };
                if a < 256 || b < 256 {
                    return Err("pixel inline sampler MAC requires VGPR sources".into());
                }
                state.require(a - 256)?;
                state.require(b - 256)?;
                state.require(accum as u32)?;
                state.values[accum] = Value::Ready;
            }
            "V_MUL_F32" | "V_CVT_PKRTZ_F16_F32"
                if source >= 256 && i.words() == 1 && i.encoding().name == "ENC_VOP2" =>
            {
                state.require(source - 256)?;
                state.require(second)?;
                if state.values[dst] == Value::Pending {
                    return Err("pixel inline sampler pending sample overwritten".into());
                }
                state.values[dst] = if i.name() == "V_MUL_F32" {
                    Value::Ready
                } else {
                    Value::Packed
                };
            }
            "EXP" if w == 0xf8001c0f => {
                for reg in &i.raw[1].to_le_bytes()[..2] {
                    if state.require(u32::from(*reg))? != Value::Packed {
                        return Err("pixel inline sampler requires packed RGBA export".into());
                    }
                }
                state.exported = true;
            }
            _ => return Err(format!("pixel inline sampler operation {}", i.name())),
        }
    }
    Err("pixel inline sampler missing export".into())
}

pub(super) fn joined_format(mut colour: u32) -> bool {
    while colour > 15 && matches!(colour & 15, 1 | 4) {
        colour >>= 4;
    }
    matches!(colour, 1 | 4)
}

pub(super) fn prove(
    program: &[Inst],
    users: u32,
    colour: u32,
    guarded: bool,
) -> Result<u32, String> {
    prove_edges(program, users, colour, guarded, 0, false)
}

pub(super) const POSITION_DISCARD_MRT: u32 = 1 | 512 | 8192 | 16384;

pub(super) fn branch_snapshot(
    program: &[Inst],
    users: u32,
    colour: u32,
) -> Result<(u32, super::snapshot::Plan), String> {
    let first_edge = program
        .iter()
        .position(|i| {
            matches!(i.name(), "S_BRANCH" | "S_ENDPGM") || i.name().starts_with("S_CBRANCH_")
        })
        .ok_or("pixel snapshot missing edge")?;
    let plan = if program[first_edge..]
        .iter()
        .any(|i| i.encoding().name == "ENC_SMEM")
    {
        super::snapshot::prove(program, users).map_err(|_| "pixel branch-dependent scalar load")?
    } else {
        let prefix = &program[..first_edge];
        let last_load = prefix
            .iter()
            .rposition(|i| i.encoding().name == "ENC_SMEM")
            .ok_or("pixel snapshot missing load")?;
        let prefix: Vec<_> = prefix
            .iter()
            .enumerate()
            .filter(|(k, i)| {
                !i.name().starts_with("S_CMP_") && (*k <= last_load || i.name() != "S_ANDN2_B64")
            })
            .map(|(_, i)| *i)
            .collect();
        super::snapshot::prove(&prefix, users)?
    };
    if colour > 15
        && program[first_edge].name() == "S_CBRANCH_SCC0"
        && program[..first_edge]
            .last()
            .is_some_and(|i| i.name() == "S_ANDN2_B64" && i.field("SDST") == Some(106))
    {
        return Ok((POSITION_DISCARD_MRT, plan));
    }
    let flags = prove_edges(program, users, colour, false, 0x302, true)?;
    Ok((flags, plan))
}

pub(super) fn prove_edges(
    program: &[Inst],
    users: u32,
    colour: u32,
    guarded: bool,
    inputs: u32,
    snapshot: bool,
) -> Result<u32, String> {
    let mut pending = 0u128;
    let looping = program.iter().any(super::backward);
    let mrt = guarded && colour > 15;
    if mrt {
        let (end, body) = program.split_last().ok_or("pixel missing end")?;
        if end.name() != "S_ENDPGM" {
            return Err("pixel missing end".into());
        }
        let first = body
            .iter()
            .position(|i| i.name() == "EXP")
            .unwrap_or(body.len());
        mrt_exports(&body[first..], colour)?;
    }
    let size = guarded && relift_gpu_amdgpu::lower::prove_size(program)?;
    let mut dimensions = 0;
    let mut offset = 0;
    let starts: Vec<_> = program
        .iter()
        .map(|i| {
            let start = offset;
            offset += i.words();
            start
        })
        .collect();
    let mut incoming = vec![None; program.len()];
    let perspective = program
        .iter()
        .any(|i| matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32"));
    const PROVEN_NO_LIVE_INPUT: u32 = 4;
    const PERSP_PARAM0: u32 = 256;
    let mut values = [Value::Undefined; 256];
    const POSITION_XY: u32 = 1;
    let mut flags = if perspective {
        if guarded {
            match inputs {
                0x302 => values[2..4].fill(Value::Ready),
                0x402 => values[2] = Value::Ready,
                _ => {}
            }
        }
        PERSP_PARAM0
    } else if inputs == 0x302 {
        values[2..4].fill(Value::Ready);
        POSITION_XY
    } else {
        PROVEN_NO_LIVE_INPUT
    };
    incoming[0] = Some(State {
        values,
        primitive: false,
        uniform_scc: false,
        scalars: (1u128 << users) - 1,
        exported: false,
    });
    let mut work = std::collections::BTreeSet::from([0]);
    while let Some(k) = work.pop_first() {
        let i = &program[k];
        let mut state = incoming[k].unwrap();
        let mut edge = |to: usize, state: State| -> Result<(), String> {
            let slot = incoming.get_mut(to).ok_or("pixel fallthrough past end")?;
            if let Some(old) = slot {
                let before = *old;
                old.join(state)?;
                if *old == before {
                    return Ok(());
                }
            } else {
                *slot = Some(state);
            }
            work.insert(to);
            Ok(())
        };
        match i.name() {
            "S_ENDPGM" if state.exported => continue,
            "S_ENDPGM" => return Err("pixel export missing on one path".into()),
            _ if state.exported => return Err("pixel instruction after DONE".into()),
            "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX4" if snapshot => {
                let dst = i.raw[0] >> 6 & 127;
                let count = if i.name() == "S_LOAD_DWORDX8" { 8 } else { 4 };
                if dst + count > 106 {
                    return Err("pixel branch load destination".into());
                }
                let mask = ((1u128 << count) - 1) << dst;
                state.scalars &= !mask;
                pending |= mask;
            }
            "S_ANDN2_B64" if snapshot => {
                let dst = i.raw[0] >> 16 & 127;
                if pending & (3 << dst) != 0 {
                    return Err("pixel branch pending mask destination".into());
                }
                state.scalar_op(i, users)?;
            }
            "S_WAITCNT" if snapshot => {
                if i.raw[0] & 0x3f00 == 0 {
                    state.scalars |= pending;
                    pending = 0;
                }
            }
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                if pending != 0 {
                    return Err("pixel branch before scalar wait".into());
                }
                if i.name() != "S_BRANCH" && !state.uniform_scc {
                    return Err("pixel undefined SCC on incoming edge".into());
                }
                let delta = i.field("SIMM16").ok_or("pixel branch displacement")?;
                if delta as i16 == -1 {
                    return Err("pixel backward branch".into());
                }
                let target = (starts[k] + i.words())
                    .checked_add_signed(delta as i16 as isize)
                    .ok_or("pixel branch target")?;
                edge(
                    starts
                        .binary_search(&target)
                        .map_err(|_| "pixel branch target")?,
                    state,
                )?;
                if i.name() == "S_BRANCH" {
                    continue;
                }
            }
            n if n.starts_with("S_CBRANCH_") => {
                return Err("pixel branch observes EXEC or VCC".into());
            }
            "S_MOV_B32" if i.raw[0] >> 16 & 127 == 124 => {
                if !relift_gpu_amdgpu::lower::pixel_primitive_mask_move(i, users) {
                    return Err("pixel M0 primitive source".into());
                }
                state.primitive = true;
            }
            "S_SUB_U32" if looping => state.scalar_op(i, users)?,
            "S_MOV_B32" | "S_MOV_B64" | "S_BFE_U32" | "S_LSHR_B32" | "S_LSHL_B32" | "S_AND_B32"
            | "S_CSELECT_B64" => {
                if guarded {
                    return Err("pixel guarded scalar overwrite".into());
                }
                state.scalar_op(i, users)?;
            }
            "V_INTERP_P1_F32" | "V_INTERP_P2_F32" => flags |= state.interpolate(i)?,
            "V_CVT_PKRTZ_F16_F32" if i.encoding().name == "ENC_VOP2" && i.raw[0] & 256 != 0 => {
                state.require(i.raw[0] & 255)?;
                state.require(i.raw[0] >> 9 & 255)?;
                let dst = (i.raw[0] >> 17 & 255) as usize;
                if perspective && dst < 2 {
                    return Err("pixel pack overwrites center I/J".into());
                }
                state.values[dst] = Value::Packed;
            }
            "IMAGE_GET_RESINFO" if size => {
                let d = (i.raw[1] >> 8 & 255) as usize;
                dimensions = d;
                state.values[d..=d + 1].fill(Value::Pending);
            }
            "S_WAITCNT" if size && i.raw[0] == 0xbf8cc07f => (),
            "S_WAITCNT" if size && i.raw[0] == 0xbf8c3f71 => {
                state.values[dimensions..=dimensions + 1].fill(Value::Ready);
            }
            "V_CVT_F32_I32" if size => {
                state.require(i.raw[0] & 255)?;
                state.values[(i.raw[0] >> 17 & 255) as usize] = Value::Ready;
            }
            "IMAGE_SAMPLE" if guarded || looping => {
                if i.words() != 2 || i.raw[0] & !1 != 0xf0800108 || i.raw[1] >> 16 != 0x40 {
                    return Err("pixel guarded sample modifiers".into());
                }
                let a = i.raw[1] & 255;
                let d = (i.raw[1] >> 8 & 255) as usize;
                if a == 255
                    || d < 2
                    || state.require(a)? != Value::Center(0)
                    || state.require(a + 1)? != Value::Center(1)
                {
                    return Err("pixel guarded center coordinates".into());
                }
                state.values[d] = Value::Pending;
            }
            "S_WAITCNT" if (guarded || looping) && i.raw[0] == 0xbf8c3f70 => {
                for v in &mut state.values {
                    if *v == Value::Pending {
                        *v = Value::Ready;
                    }
                }
            }
            "EXP" if !guarded && !matches!(colour, 4 | 9) => {
                let Some((end, exports)) = program[k..].split_last() else {
                    return Err("missing export".into());
                };
                if end.name() != "S_ENDPGM" {
                    return Err("missing S_ENDPGM".into());
                }
                let extra = super::export_tail(exports, colour, || {
                    Ok((
                        0,
                        state
                            .values
                            .map(|v| matches!(v, Value::Ready | Value::Center(_) | Value::Packed)),
                    ))
                })?;
                if perspective && extra != 0 {
                    return Err("pixel branch MRT or AR remap requires no live inputs".into());
                }
                flags |= extra;
                state.exported = true;
                edge(program.len() - 1, state)?;
                continue;
            }
            "EXP" if guarded && colour == 1 => {
                if i.raw[0] != 0xf8001801 {
                    return Err("pixel requires MRT0 R32 DONE VM".into());
                }
                state.require(i.raw[1] & 255)?;
                state.exported = true;
            }
            "EXP" if mrt && i.field("COMPR") == Some(0) => {
                state.require(i.raw[1] & 255)?;
                state.exported = i.field("DONE") == Some(1);
            }
            "EXP" if mrt || colour == 4 && i.raw[0] == 0xf8001c0f => {
                let pairs = if i.raw[0] & 15 == 3 { 1 } else { 2 };
                for reg in &i.raw[1].to_le_bytes()[..pairs] {
                    if state.require(u32::from(*reg))? != Value::Packed {
                        return Err("pixel export requires PKRTZ pairs".into());
                    }
                }
                state.exported = i.field("DONE") == Some(1);
            }
            "EXP" if colour == 4 => return Err("pixel requires packed MRT0 FP16 DONE VM".into()),
            "EXP" if i.raw[0] == 0xf800180f => {
                for reg in i.raw[1].to_le_bytes() {
                    state.require(u32::from(reg))?;
                }
                state.exported = true;
            }
            "EXP" => return Err("pixel requires MRT0 ABGR32 DONE VM".into()),
            "S_CMP_LG_U32" | "S_CMP_EQ_U32" | "S_CMP_LE_U32" => {
                for operand in [i.raw[0] & 255, i.raw[0] >> 8 & 255] {
                    if !state.scalar(operand, false) {
                        return Err("pixel varying SCC condition".into());
                    }
                }
                state.uniform_scc = true;
            }
            "V_MOV_B32" | "V_CVT_U32_F32" | "V_CVT_I32_F32" | "V_CVT_F32_I32"
                if (i.name() == "V_MOV_B32" && i.raw[0] & 0xfe01_fe00 == 0x7e00_0200)
                    || (!guarded
                        && matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL")) =>
            {
                let src = i.raw[0] & 511;
                if src == 124 {
                    return Err("pixel raw M0 read".into());
                }
                if src >= 256 {
                    state.require(src - 256)?;
                } else if !state.scalar(src, false) && !matches!(src, 240..=248) {
                    return Err("pixel move reads unknown scalar".into());
                }
                let dst = (i.raw[0] >> 17) & 255;
                if perspective && dst < 2 {
                    return Err("pixel move overwrites center I/J".into());
                }
                state.values[dst as usize] = Value::Ready;
            }
            "V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32" => {
                return Err("pixel observes lane numbering".into());
            }
            n if n.starts_with("V_CMP") => return Err("pixel varying SCC condition".into()),
            "S_NOP" | "S_INST_PREFETCH" => {}
            name => return Err(format!("pixel branch unsupported {name}")),
        }
        edge(k + 1, state)?;
    }
    Ok(flags)
}
