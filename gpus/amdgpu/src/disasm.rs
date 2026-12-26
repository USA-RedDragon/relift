//! Instructions as text, in the spelling of LLVM's AMDGPU disassembler
//! (`llvm-mc --disassemble`), which the known-answer tests compare with.
//!
//! The operand order, register widths and value names come from the
//! generated table; the modifier syntax (`|x|`, `op_sel:[..]`, `dpp8:[..]`,
//! `offset:`, `glc`) and the few places where LLVM's operand list differs
//! from AMD's are written here. Spellings that change between generations
//! (buffer formats, image dimensions) come from the generation's module.

use std::collections::HashMap;
use std::sync::OnceLock;

use crate::table::{Kind, Operand, Run, Table, extract};
use crate::{Inst, Isa};

/// What the text depends on besides the instruction.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Options {
    /// 64 lanes: lane masks are register pairs (`vcc`, `s[4:5]`).
    pub wave64: bool,
}

/// The instruction as LLVM's disassembler prints it.
pub fn disassemble(inst: &Inst, options: &Options) -> String {
    let d = Dis {
        inst,
        table: inst.isa.table(),
        wave64: options.wave64,
    };
    let (mnemonic, operands, modifiers) = d.parts();
    let mut out = mnemonic;
    if !operands.is_empty() {
        out.push(' ');
        out.push_str(&operands.join(", "));
    }
    for m in modifiers {
        out.push(' ');
        out.push_str(&m);
    }
    out
}

/// The families of encodings, which share a text layout.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Family {
    Scalar,
    Smem,
    Vop,
    Vop3,
    Vop3p,
    Sdwa,
    Dpp8,
    Dpp16,
    Vintrp,
    Ds,
    Mubuf,
    Mtbuf,
    Mimg,
    Exp,
    Flat,
    Global,
    Scratch,
}

fn family(name: &str) -> Family {
    let n = name.trim_start_matches("ENC_");
    if n.contains("SDWA") {
        Family::Sdwa
    } else if n.contains("DPP8") {
        Family::Dpp8
    } else if n.contains("DPP16") {
        Family::Dpp16
    } else if n.starts_with("SOP") {
        Family::Scalar
    } else if n.starts_with("SMEM") {
        Family::Smem
    } else if n.starts_with("VOP3P") {
        Family::Vop3p
    } else if n.starts_with("VOP3") {
        Family::Vop3
    } else if n.starts_with("VOP") {
        Family::Vop
    } else if n.starts_with("VINTRP") {
        Family::Vintrp
    } else if n.starts_with("DS") {
        Family::Ds
    } else if n.starts_with("MUBUF") {
        Family::Mubuf
    } else if n.starts_with("MTBUF") {
        Family::Mtbuf
    } else if n.starts_with("MIMG") {
        Family::Mimg
    } else if n.starts_with("EXP") {
        Family::Exp
    } else if n.starts_with("FLAT_GLBL") {
        Family::Global
    } else if n.starts_with("FLAT_SCRATCH") {
        Family::Scratch
    } else {
        Family::Flat
    }
}

/// Which encoding families an instruction name has in a table: bit 0 for a
/// 32-bit VOP1, VOP2, VOPC or VINTRP form, bit 1 for a VOP3 form.
fn forms(table: &'static Table) -> &'static HashMap<&'static str, u8> {
    static CACHE: OnceLock<Vec<(usize, HashMap<&'static str, u8>)>> = OnceLock::new();
    let all = CACHE.get_or_init(|| {
        [Isa::Gfx10_3, Isa::Ps5]
            .iter()
            .map(|isa| {
                let t = isa.table();
                let mut m: HashMap<&'static str, u8> = HashMap::new();
                for op in t.ops {
                    let e = t.encodings[usize::from(op.encoding)].name;
                    let bit = match e {
                        "ENC_VOP1" | "ENC_VOP2" | "ENC_VOPC" | "ENC_VINTRP" => 1,
                        "ENC_VOP3" | "VOP3_SDST_ENC" => 2,
                        _ => 0,
                    };
                    *m.entry(op.name).or_default() |= bit;
                }
                (t as *const Table as usize, m)
            })
            .collect()
    });
    let key = table as *const Table as usize;
    &all.iter().find(|(k, _)| *k == key).expect("known table").1
}

struct Dis<'a> {
    inst: &'a Inst,
    table: &'static Table,
    wave64: bool,
}

/// `v10` or `v[10:11]`.
fn regs(prefix: &str, base: u32, dwords: u32) -> String {
    if dwords <= 1 {
        format!("{prefix}{base}")
    } else {
        format!("{prefix}[{base}:{}]", base + dwords - 1)
    }
}

fn dwords(bits: u16) -> u32 {
    u32::from(bits).div_ceil(32).max(1)
}

fn is_float(format: &str) -> bool {
    matches!(
        format,
        "NUM_F16" | "NUM_F32" | "NUM_F64" | "NUM_BF16" | "NUM_PK2_F16"
    )
}

fn is_16(format: &str) -> bool {
    matches!(
        format,
        "NUM_F16" | "NUM_I16" | "NUM_U16" | "NUM_B16" | "NUM_BF16"
    )
}

fn list(bits: &[u32]) -> String {
    let v: Vec<String> = bits.iter().map(u32::to_string).collect();
    format!("[{}]", v.join(","))
}

impl Dis<'_> {
    fn field(&self, name: &str) -> Option<u32> {
        self.inst.field(name)
    }

    fn f(&self, name: &str) -> u32 {
        self.field(name).unwrap_or(0)
    }

    fn literal(&self) -> u32 {
        self.field("LITERAL").unwrap_or(0)
    }

    fn lane_mask(&self, o: &Operand) -> bool {
        o.format == "NUM_B1" || o.format == "NUM_M64"
    }

    /// The dwords an operand occupies.
    fn width(&self, o: &Operand) -> u32 {
        if self.lane_mask(o) {
            if self.wave64 { 2 } else { 1 }
        } else {
            dwords(o.bits)
        }
    }

    /// A scalar register or special value of the 0..255 source space.
    fn scalar(&self, v: u32, n: u32, format: &str) -> String {
        match v {
            0..=105 => regs("s", if n > 1 { v & !1 } else { v }, n),
            106 => {
                if n == 2 {
                    "vcc".into()
                } else {
                    "vcc_lo".into()
                }
            }
            107 => "vcc_hi".into(),
            108..=123 => regs("ttmp", if n > 1 { (v - 108) & !1 } else { v - 108 }, n),
            124 => "m0".into(),
            125 => "null".into(),
            126 => {
                if n == 2 {
                    "exec".into()
                } else {
                    "exec_lo".into()
                }
            }
            127 => "exec_hi".into(),
            128..=192 => (v - 128).to_string(),
            193..=208 => format!("-{}", v - 192),
            230 => "src_flat_scratch_base_lo".into(),
            231 => "src_flat_scratch_base_hi".into(),
            235 => "src_shared_base".into(),
            236 => "src_shared_limit".into(),
            237 => "src_private_base".into(),
            238 => "src_private_limit".into(),
            239 => "src_pops_exiting_wave_id".into(),
            240..=248 => inline_float(v, if n == 2 { "NUM_F64" } else { format }),
            251 => "src_vccz".into(),
            252 => "src_execz".into(),
            253 => "src_scc".into(),
            254 => "src_lds_direct".into(),
            255 => {
                let lit = self.literal();
                if is_16(format) && !self.scalar_encoding() {
                    format!("{:#x}", lit & 0xffff)
                } else {
                    format!("{lit:#x}")
                }
            }
            256..=511 => regs("v", v - 256, n),
            _ => format!("{v:#x}"),
        }
    }

    fn scalar_encoding(&self) -> bool {
        matches!(
            family(self.inst.encoding().name),
            Family::Scalar | Family::Smem
        )
    }

    /// One table operand, unmodified.
    fn operand(&self, o: &Operand) -> String {
        let n = self.width(o);
        let Some(name) = o.field else {
            return match o.kind {
                Kind::Vcc => self.scalar(106, n, o.format),
                Kind::Exec => self.scalar(126, n, o.format),
                _ => String::new(),
            };
        };
        let v = self.f(name);
        match o.kind {
            Kind::Vgpr => regs("v", v, n),
            Kind::Simm32 => format!("{:#x}", self.literal()),
            Kind::Simm16 if name == "LITERAL" => format!("{:#x}", self.literal() & 0xffff),
            Kind::Simm16 => format!("{v:#x}"),
            Kind::Label => (v as u16 as i16).to_string(),
            Kind::Hwreg => self.hwreg(v),
            Kind::Sendmsg => self.sendmsg(v),
            Kind::Waitcnt => self.waitcnt(v),
            Kind::Version => self
                .named(Kind::Version, v, "VERSION")
                .unwrap_or_else(|| format!("{v:#x}")),
            Kind::Clause | Kind::WaitcntDepctr => format!("{v:#x}"),
            Kind::Tgt => self
                .value_name(Kind::Tgt, v)
                .unwrap_or_else(|| format!("invalid_target_{v}")),
            Kind::Param => self
                .value_name(Kind::Param, v)
                .unwrap_or_else(|| v.to_string()),
            Kind::Attr => format!("attr{v}"),
            Kind::SrcVgpr if !self.nine(name) => regs("v", v, n),
            _ => self.scalar(v, n, o.format),
        }
    }

    /// Whether a field is a 9-bit source (VGPRs at 256..511).
    fn nine(&self, name: &str) -> bool {
        self.inst
            .encoding()
            .fields
            .iter()
            .find(|f| f.name == name)
            .is_some_and(|f| f.spans.iter().map(|&(_, w)| u32::from(w)).sum::<u32>() == 9)
    }

    fn value_name(&self, kind: Kind, v: u32) -> Option<String> {
        self.table.kind(kind)?.values.iter().find_map(|r| r.name(v))
    }

    fn named(&self, kind: Kind, v: u32, sub: &str) -> Option<String> {
        let s = self
            .table
            .kind(kind)?
            .subfields
            .iter()
            .find(|s| s.name == sub)?;
        let x = extract(&[v], s.spans);
        s.values.iter().find_map(|r: &Run| r.name(x))
    }

    fn hwreg(&self, v: u32) -> String {
        let id = v & 0x3f;
        let offset = (v >> 6) & 0x1f;
        let size = ((v >> 11) & 0x1f) + 1;
        let name = hwreg_name(self.inst.isa, id).map_or_else(|| id.to_string(), str::to_string);
        if offset == 0 && size == 32 {
            format!("hwreg({name})")
        } else {
            format!("hwreg({name}, {offset}, {size})")
        }
    }

    fn sendmsg(&self, v: u32) -> String {
        let msg = v & 0xf;
        let op = (v >> 4) & 7;
        let stream = (v >> 8) & 3;
        let numeric = format!("sendmsg({msg}, {op}, {stream})");
        let Some(name) = sendmsg_name(self.inst.isa, msg) else {
            return numeric;
        };
        let gs = ["GS_OP_NOP", "GS_OP_CUT", "GS_OP_EMIT", "GS_OP_EMIT_CUT"];
        let sys = [
            "",
            "SYSMSG_OP_ECC_ERR_INTERRUPT",
            "SYSMSG_OP_REG_RD",
            "SYSMSG_OP_HOST_TRAP_ACK",
            "SYSMSG_OP_TTRACE_PC",
        ];
        match msg {
            3 if op == 0 && stream == 0 => format!("sendmsg({name}, {})", gs[0]),
            2 | 3 if (1..=3).contains(&op) => {
                format!("sendmsg({name}, {}, {stream})", gs[op as usize])
            }
            2 | 3 => numeric,
            15 if (1..=4).contains(&op) && stream == 0 => {
                format!("sendmsg({name}, {})", sys[op as usize])
            }
            15 => numeric,
            _ if op == 0 && stream == 0 => format!("sendmsg({name})"),
            _ => numeric,
        }
    }

    fn waitcnt(&self, v: u32) -> String {
        let vm = (v & 0xf) | ((v >> 14) & 3) << 4;
        let exp = (v >> 4) & 7;
        let lgkm = (v >> 8) & 0x3f;
        let mut parts = Vec::new();
        if vm != 0x3f {
            parts.push(format!("vmcnt({vm})"));
        }
        if exp != 7 {
            parts.push(format!("expcnt({exp})"));
        }
        if lgkm != 0x3f {
            parts.push(format!("lgkmcnt({lgkm})"));
        }
        if parts.is_empty() {
            format!("vmcnt({vm}) expcnt({exp}) lgkmcnt({lgkm})")
        } else {
            parts.join(" ")
        }
    }

    fn name(&self) -> String {
        self.inst.name().to_ascii_lowercase()
    }

    fn parts(&self) -> (String, Vec<String>, Vec<String>) {
        let e = self.inst.encoding();
        match family(e.name) {
            Family::Scalar => (self.name(), self.plain(), Vec::new()),
            Family::Smem => self.smem(),
            Family::Vop => self.vop(),
            Family::Vop3 => self.vop3(),
            Family::Vop3p => self.vop3p(),
            Family::Sdwa => self.sdwa(),
            Family::Dpp8 | Family::Dpp16 => self.dpp(),
            Family::Vintrp => self.vintrp(),
            Family::Ds => self.ds(),
            Family::Mubuf | Family::Mtbuf => self.buffer(),
            Family::Mimg => self.mimg(),
            Family::Exp => self.exp(),
            Family::Flat | Family::Global | Family::Scratch => self.flat(),
        }
    }

    /// The table operands, in order, skipping the implicit exec of `v_cmpx`.
    fn plain(&self) -> Vec<String> {
        self.inst
            .op()
            .operands
            .iter()
            .filter(|o| !(o.kind == Kind::Exec))
            .map(|o| self.operand(o))
            .collect()
    }

    fn suffix(&self, short: bool) -> &'static str {
        let op = self.inst.op();
        if op.operands.is_empty() {
            return "";
        }
        let f = forms(self.table).get(op.name).copied().unwrap_or(0);
        if f != 3 || NO_SUFFIX.contains(&op.name) {
            return "";
        }
        if short { "_e32" } else { "_e64" }
    }

    fn smem(&self) -> (String, Vec<String>, Vec<String>) {
        let mut ops = Vec::new();
        let soffset = self.f("SOFFSET");
        for o in self.inst.op().operands {
            match o.field {
                Some("SBASE") => ops.push(regs("s", self.f("SBASE") * 2, self.width(o))),
                Some("SOFFSET") => {
                    if soffset == 125 && self.f("OFFSET") == 0 {
                        ops.push("null".to_string());
                    } else if soffset == 125 {
                        ops.push(smem_offset(self.f("OFFSET")));
                    } else {
                        ops.push(self.scalar(soffset, 1, o.format));
                    }
                }
                _ => ops.push(self.operand(o)),
            }
        }
        let mut m = Vec::new();
        let loads = self
            .inst
            .op()
            .operands
            .iter()
            .any(|o| o.field == Some("SBASE"));
        if soffset != 125
            && self
                .inst
                .op()
                .operands
                .iter()
                .any(|o| o.field == Some("SOFFSET"))
        {
            let off = self.f("OFFSET");
            if off != 0 {
                m.push(format!("offset:{}", smem_offset(off)));
            }
        }
        if loads {
            self.flags(&mut m, &["GLC", "DLC"]);
        }
        (self.name(), ops, m)
    }

    fn flags(&self, m: &mut Vec<String>, names: &[&str]) {
        for n in names {
            if self.f(n) != 0 {
                m.push(n.to_ascii_lowercase());
            }
        }
    }

    fn vop(&self) -> (String, Vec<String>, Vec<String>) {
        (
            format!("{}{}", self.name(), self.suffix(true)),
            self.plain(),
            Vec::new(),
        )
    }

    /// A source with its VOP3 `abs` and `neg` bits.
    fn modified(&self, o: &Operand, i: usize, abs: u32, neg: u32) -> String {
        let mut s = self.operand(o);
        let plain = i == 1 && INT_SRC1.contains(&self.inst.name());
        if !plain && (is_float(o.format) || FLOAT_MODS.contains(&self.inst.name())) {
            if abs >> i & 1 != 0 {
                s = format!("|{s}|");
            }
            if neg >> i & 1 != 0 {
                s = format!("-{s}");
            }
        }
        s
    }

    fn source_index(o: &Operand) -> Option<usize> {
        match o.field? {
            "SRC0" | "VSRC0" => Some(0),
            "SRC1" | "VSRC1" => Some(1),
            "SRC2" => Some(2),
            _ => None,
        }
    }

    fn vop3(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let abs = self.f("ABS");
        let neg = self.f("NEG");
        let mut ops = Vec::new();
        let mut srcs = 0;
        let interp = op.operands.iter().any(|o| o.kind == Kind::Attr);
        for o in op.operands {
            if o.kind == Kind::Exec {
                continue;
            }
            if interp && o.kind == Kind::Attr {
                let v = self.f("SRC0");
                let chan = (v >> 6) & 3;
                ops.push(format!(
                    "attr{}.{}",
                    v & 0x3f,
                    ["x", "y", "z", "w"][chan as usize]
                ));
                continue;
            }
            if interp && o.kind == Kind::Param {
                ops.push(
                    self.value_name(Kind::Param, self.f(o.field.unwrap_or("SRC1")))
                        .unwrap_or_default(),
                );
                continue;
            }
            match Self::source_index(o) {
                Some(i) => {
                    srcs = srcs.max(i + 1);
                    ops.push(self.modified(o, i, abs, neg));
                }
                None => ops.push(self.operand(o)),
            }
        }
        let mut m = Vec::new();
        let op_sel = self.f("OP_SEL");
        let f = forms(self.table).get(op.name).copied().unwrap_or(0);
        let opsel_capable = f & 1 == 0 && op.operands.iter().any(|o| is_16(o.format));
        if op_sel != 0 && opsel_capable {
            let n = srcs + 1;
            let mut bits: Vec<u32> = (0..srcs).map(|i| op_sel >> i & 1).collect();
            bits.push(op_sel >> 3 & 1);
            bits.truncate(n);
            m.push(format!("op_sel:{}", list(&bits)));
        }
        if self.f("CLAMP") != 0 {
            m.push("clamp".into());
        }
        match self.f("OMOD") {
            1 => m.push("mul:2".into()),
            2 => m.push("mul:4".into()),
            3 => m.push("div:2".into()),
            _ => {}
        }
        (format!("{}{}", self.name(), self.suffix(false)), ops, m)
    }

    fn vop3p(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let neg = self.f("NEG");
        let neg_hi = self.f("NEG_HI");
        let mix = op.name.starts_with("V_FMA_MIX");
        let mut ops = Vec::new();
        let mut srcs = 0;
        for o in op.operands {
            let Some(i) = Self::source_index(o) else {
                ops.push(self.operand(o));
                continue;
            };
            srcs = srcs.max(i + 1);
            let mut text = self.operand(o);
            if mix {
                if o.field.is_some_and(|f| self.f(f) == 255) {
                    text = format!("{:#x}", self.literal() & 0xffff);
                }
                if neg_hi >> i & 1 != 0 {
                    text = format!("|{text}|");
                }
                if neg >> i & 1 != 0 {
                    text = format!("-{text}");
                }
            }
            ops.push(text);
        }
        let op_sel = self.f("OP_SEL");
        let hi = self.f("OP_SEL_HI") | self.f("OP_SEL_HI_2") << 2;
        let bits = |v: u32| -> Vec<u32> { (0..srcs).map(|i| v >> i & 1).collect() };
        let all = (1u32 << srcs) - 1;
        let mut m = Vec::new();
        let packed = mix
            || op.operands.iter().any(|o| {
                Self::source_index(o).is_some()
                    && (o.format.starts_with("NUM_PK2") || is_16(o.format))
            });
        if packed && op_sel & all != 0 {
            m.push(format!("op_sel:{}", list(&bits(op_sel))));
        }
        let hi_default = if mix { 0 } else { all };
        if packed && hi & all != hi_default {
            m.push(format!("op_sel_hi:{}", list(&bits(hi))));
        }
        if !mix && neg & all != 0 {
            m.push(format!("neg_lo:{}", list(&bits(neg))));
        }
        if !mix && neg_hi & all != 0 {
            m.push(format!("neg_hi:{}", list(&bits(neg_hi))));
        }
        if self.f("CLAMP") != 0 {
            m.push("clamp".into());
        }
        (self.name(), ops, m)
    }

    /// An SDWA or DPP source: `VSRC0` (with `S0` selecting a scalar) or
    /// `VSRC1` (with `S1`), and its modifiers.
    fn sdwa_src(&self, o: &Operand, i: usize, sdwa: bool) -> String {
        let (reg, s) = if i == 0 {
            ("VSRC0", "S0")
        } else {
            ("VSRC1", "S1")
        };
        let v = self.f(reg);
        let n = self.width(o);
        let mut text = if sdwa && self.f(s) != 0 {
            self.scalar(v, n, o.format)
        } else {
            regs("v", v, n)
        };
        let p = if i == 0 { "SRC0_" } else { "SRC1_" };
        let float = !(i == 1 && INT_SRC1.contains(&self.inst.name()))
            && (is_float(o.format) || FLOAT_MODS.contains(&self.inst.name()));
        if sdwa && self.f(&format!("{p}SEXT")) != 0 {
            text = format!("sext({text})");
        }
        if float {
            if self.f(&format!("{p}ABS")) != 0 {
                text = format!("|{text}|");
            }
            if self.f(&format!("{p}NEG")) != 0 {
                text = format!("-{text}");
            }
        }
        text
    }

    fn sdwa(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let e = self.inst.encoding();
        let vopc = e.name.starts_with("VOPC");
        let mut ops = Vec::new();
        let mut srcs = 0;
        for o in op.operands {
            if o.kind == Kind::Exec {
                continue;
            }
            match Self::source_index(o) {
                Some(i) => {
                    srcs = srcs.max(i + 1);
                    ops.push(self.sdwa_src(o, i, true));
                }
                None if o.field == Some("SDST") => {
                    if vopc && self.f("SD") != 0 {
                        ops.push(self.scalar(self.f("SDST"), self.width(o), o.format));
                    } else {
                        ops.push(self.scalar(106, self.width(o), o.format));
                    }
                }
                None => ops.push(self.operand(o)),
            }
        }
        let sel = [
            "BYTE_0", "BYTE_1", "BYTE_2", "BYTE_3", "WORD_0", "WORD_1", "DWORD", "7",
        ];
        let unused = ["UNUSED_PAD", "UNUSED_SEXT", "UNUSED_PRESERVE", "3"];
        let mut m = Vec::new();
        if !vopc {
            if self.f("CLAMP") != 0 {
                m.push("clamp".into());
            }
            match self.f("OMOD") {
                1 => m.push("mul:2".into()),
                2 => m.push("mul:4".into()),
                3 => m.push("div:2".into()),
                _ => {}
            }
            let dst = extract(&self.inst.raw, &[(40, 3)]);
            let un = extract(&self.inst.raw, &[(43, 2)]);
            m.push(format!("dst_sel:{}", sel[dst as usize]));
            m.push(format!("dst_unused:{}", unused[un as usize]));
        }
        m.push(format!("src0_sel:{}", sel[self.f("SRC0_SEL") as usize & 7]));
        if srcs > 1 {
            m.push(format!("src1_sel:{}", sel[self.f("SRC1_SEL") as usize & 7]));
        }
        (format!("{}_sdwa", self.name()), ops, m)
    }

    fn dpp(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let dpp8 = self.inst.encoding().name.contains("DPP8");
        let mut ops = Vec::new();
        for o in op.operands {
            if o.kind == Kind::Exec {
                continue;
            }
            match Self::source_index(o) {
                Some(i) if dpp8 => ops.push(regs(
                    "v",
                    self.f(if i == 0 { "VSRC0" } else { "VSRC1" }),
                    self.width(o),
                )),
                Some(i) => ops.push(self.sdwa_src(o, i, false)),
                None => ops.push(self.operand(o)),
            }
        }
        let mut m = Vec::new();
        if dpp8 {
            let lanes: Vec<u32> = (0..8).map(|i| self.f(&format!("LANE_SEL_{i}"))).collect();
            m.push(format!("dpp8:{}", list(&lanes)));
            if self.f("SRC0") == 234 {
                m.push("fi:1".into());
            }
        } else {
            m.push(dpp_ctrl(self.f("DPP_CTRL")));
            m.push(format!("row_mask:{:#x}", self.f("ROW_MASK")));
            m.push(format!("bank_mask:{:#x}", self.f("BANK_MASK")));
            if self.f("BOUND_CTRL") != 0 {
                m.push("bound_ctrl:1".into());
            }
            if self.f("FI") != 0 {
                m.push("fi:1".into());
            }
        }
        (format!("{}_dpp", self.name()), ops, m)
    }

    fn vintrp(&self) -> (String, Vec<String>, Vec<String>) {
        let mut ops = Vec::new();
        for o in self.inst.op().operands {
            if o.kind == Kind::Attr {
                let chan = ["x", "y", "z", "w"][self.f("ATTRCHAN") as usize & 3];
                ops.push(format!("attr{}.{chan}", self.f("ATTR")));
            } else {
                ops.push(self.operand(o));
            }
        }
        (
            format!("{}{}", self.name(), self.suffix(true)),
            ops,
            Vec::new(),
        )
    }

    fn ds(&self) -> (String, Vec<String>, Vec<String>) {
        let ops = self.plain();
        let mut m = Vec::new();
        let o0 = self.f("OFFSET0");
        let o1 = self.f("OFFSET1");
        let name = self.inst.name();
        if name.contains("READ2") || name.contains("WRITE2") || name.contains("WRXCHG2") {
            if o0 != 0 {
                m.push(format!("offset0:{o0}"));
            }
            if o1 != 0 {
                m.push(format!("offset1:{o1}"));
            }
        } else if name == "DS_SWIZZLE_B32" {
            m.push(format!("offset:{}", swizzle(o0 | o1 << 8)));
        } else if o0 | o1 != 0 {
            m.push(format!("offset:{}", o0 | o1 << 8));
        }
        self.flags(&mut m, &["GDS"]);
        (self.name(), ops, m)
    }

    fn buffer(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        if op.operands.is_empty() {
            return (self.name(), Vec::new(), Vec::new());
        }
        let offen = self.f("OFFEN");
        let idxen = self.f("IDXEN");
        let tfe = self.f("TFE");
        let mut ops = Vec::new();
        for o in op.operands {
            match o.field {
                Some("VDATA") => ops.push(regs("v", self.f("VDATA"), self.width(o) + tfe)),
                Some("VADDR") => {
                    let n = offen + idxen;
                    ops.push(if n == 0 {
                        "off".into()
                    } else {
                        regs("v", self.f("VADDR"), n)
                    });
                }
                Some("SRSRC") => ops.push(regs("s", self.f("SRSRC") * 4, 4)),
                _ => ops.push(self.operand(o)),
            }
        }
        let mut m = Vec::new();
        if let Some(fmt) = self.field("FORMAT")
            && fmt != 1
        {
            m.push(match buffer_format(self.inst.isa, fmt) {
                Some(name) => format!("format:[{name}]"),
                None => format!("format:{fmt}"),
            });
        }
        self.flags(&mut m, &["IDXEN", "OFFEN"]);
        let off = self.f("OFFSET");
        if off != 0 {
            m.push(format!("offset:{off}"));
        }
        self.flags(&mut m, &["GLC", "SLC", "DLC", "LDS", "TFE"]);
        (self.name(), ops, m)
    }

    fn mimg(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let name = self.inst.name();
        let dmask = self.f("DMASK");
        let dim = self.f("DIM");
        let tfe = self.f("TFE");
        let d16 = self.f("D16");
        let a16 = self.f("A16");
        let gather = name.contains("GATHER4");
        let mut data = if gather { 4 } else { dmask.count_ones().max(1) };
        if name.contains("ATOMIC") {
            let allowed: [u32; 2] = if name.contains("CMPSWAP") {
                [2, 4]
            } else {
                [1, 2]
            };
            if !allowed.contains(&data) {
                data = allowed[0];
            }
        }
        if d16 != 0 {
            data = data.div_ceil(2);
        }
        let data = data + tfe;
        let addrs = image_addresses(name, dim, a16 != 0);
        let nsa = self.f("NSA");
        let mut ops = Vec::new();
        for o in op.operands {
            match o.field {
                Some("VDATA") => ops.push(regs("v", self.f("VDATA"), data)),
                Some("VADDR") => {
                    if nsa == 0 {
                        ops.push(regs("v", self.f("VADDR"), vaddr_tuple(addrs)));
                    } else {
                        let mut list = vec![format!("v{}", self.f("VADDR"))];
                        for (i, c) in "ABCDEFGHIJKL".chars().enumerate() {
                            if i + 1 >= addrs as usize {
                                break;
                            }
                            match self.field(&format!("VADDR{c}")) {
                                Some(v) => list.push(format!("v{v}")),
                                None => break,
                            }
                        }
                        ops.push(format!("[{}]", list.join(", ")));
                    }
                }
                Some("SRSRC") => ops.push(regs(
                    "s",
                    self.f("SRSRC") * 4,
                    if self.f("R128") != 0 { 4 } else { 8 },
                )),
                Some("SSAMP") => ops.push(regs("s", self.f("SSAMP") * 4, 4)),
                _ => ops.push(self.operand(o)),
            }
        }
        let mut m = vec![
            format!("dmask:{dmask:#x}"),
            format!("dim:{}", image_dim(self.inst.isa, dim)),
        ];
        self.flags(
            &mut m,
            &[
                "UNORM", "GLC", "SLC", "DLC", "R128", "A16", "TFE", "LWE", "D16",
            ],
        );
        (self.name(), ops, m)
    }

    fn exp(&self) -> (String, Vec<String>, Vec<String>) {
        let en = self.f("EN");
        let compr = self.f("COMPR") != 0;
        let tgt = self.f("TGT");
        let mut ops = vec![
            self.value_name(Kind::Tgt, tgt)
                .unwrap_or_else(|| format!("invalid_target_{tgt}")),
        ];
        for i in 0..4 {
            let on = if compr {
                en >> (i / 2 * 2) & 1 != 0
            } else {
                en >> i & 1 != 0
            };
            let reg = if compr {
                ["VSRC0", "VSRC0", "VSRC1", "VSRC1"][i]
            } else {
                ["VSRC0", "VSRC1", "VSRC2", "VSRC3"][i]
            };
            ops.push(if on {
                format!("v{}", self.f(reg))
            } else {
                "off".into()
            });
        }
        let mut m = Vec::new();
        self.flags(&mut m, &["DONE", "COMPR", "VM"]);
        ("exp".into(), ops, m)
    }

    fn flat(&self) -> (String, Vec<String>, Vec<String>) {
        let op = self.inst.op();
        let fam = family(self.inst.encoding().name);
        let saddr = self.f("SADDR");
        let off_s = saddr == 0x7d;
        let atomic = self.inst.name().contains("ATOMIC");
        let glc = self.f("GLC") != 0;
        let mut ops = Vec::new();
        for o in op.operands {
            match o.field {
                Some("VDST") if atomic && !glc => {}
                Some("ADDR") => {
                    let text = match fam {
                        Family::Flat => regs("v", self.f("ADDR"), 2),
                        Family::Global if off_s => regs("v", self.f("ADDR"), 2),
                        Family::Scratch if !off_s => "off".into(),
                        _ => regs("v", self.f("ADDR"), 1),
                    };
                    ops.push(text);
                }
                Some("SADDR") => {
                    if off_s {
                        ops.push("off".into());
                    } else {
                        ops.push(self.scalar(saddr, self.width(o), o.format));
                    }
                }
                _ => ops.push(self.operand(o)),
            }
        }
        if fam != Family::Flat && !op.operands.iter().any(|o| o.field == Some("ADDR")) && off_s {
            ops.insert(ops.len().saturating_sub(1), "off".into());
        }
        let mut m = Vec::new();
        let raw = self.f("OFFSET");
        let off = if fam == Family::Flat {
            raw as i32
        } else {
            ((raw << 20) as i32) >> 20
        };
        if off != 0 {
            m.push(format!("offset:{off}"));
        }
        self.flags(&mut m, &["GLC", "SLC", "DLC", "LDS"]);
        (self.name(), ops, m)
    }
}

/// Instructions LLVM prints without `_e32`/`_e64` although AMD lists both a
/// VOP1/VOP2/VOPC and a VOP3 form.
const NO_SUFFIX: &[&str] = &["V_READFIRSTLANE_B32"];

/// Instructions AMD types as all-float whose second source LLVM treats as
/// an integer (an exponent or a class mask), printed without modifiers.
const INT_SRC1: &[&str] = &["V_LDEXP_F16", "V_CMP_CLASS_F16", "V_CMPX_CLASS_F16"];

/// Instructions whose integer-typed sources still take `abs` and `neg`.
const FLOAT_MODS: &[&str] = &["V_CNDMASK_B32", "V_MOV_B32"];

fn inline_float(v: u32, format: &str) -> String {
    let base = ["0.5", "-0.5", "1.0", "-1.0", "2.0", "-2.0", "4.0", "-4.0"];
    match v {
        240..=247 => base[(v - 240) as usize].into(),
        _ => {
            if format == "NUM_F64" {
                "0.15915494309189532".into()
            } else {
                "0.15915494".into()
            }
        }
    }
}

fn dpp_ctrl(c: u32) -> String {
    match c {
        0x000..=0x0ff => format!(
            "quad_perm:[{},{},{},{}]",
            c & 3,
            c >> 2 & 3,
            c >> 4 & 3,
            c >> 6 & 3
        ),
        0x101..=0x10f => format!("row_shl:{}", c & 0xf),
        0x111..=0x11f => format!("row_shr:{}", c & 0xf),
        0x121..=0x12f => format!("row_ror:{}", c & 0xf),
        0x140 => "row_mirror".into(),
        0x141 => "row_half_mirror".into(),
        0x150..=0x15f => format!("row_share:{}", c & 0xf),
        0x160..=0x16f => format!("row_xmask:{}", c & 0xf),
        _ => format!("dpp_ctrl:{c:#x}"),
    }
}

fn swizzle(v: u32) -> String {
    if v & 0xe000 == 0xe000 {
        return format!("swizzle(FFT,{})", v & 0x1f);
    }
    if v & 0xe000 == 0xc000 {
        return format!("swizzle(ROTATE,{},{})", v >> 10 & 1, v >> 5 & 0x1f);
    }
    if v & 0xff00 == 0x8000 {
        return format!(
            "swizzle(QUAD_PERM,{},{},{},{})",
            v & 3,
            v >> 2 & 3,
            v >> 4 & 3,
            v >> 6 & 3
        );
    }
    if v & 0x8000 != 0 {
        return v.to_string();
    }
    let and = v & 0x1f;
    let or = v >> 5 & 0x1f;
    let xor = v >> 10 & 0x1f;
    if and == 0x1f && or == 0 && xor.count_ones() == 1 {
        return format!("swizzle(SWAP,{xor})");
    }
    if and == 0x1f && or == 0 && xor > 0 && (xor + 1).is_power_of_two() {
        return format!("swizzle(REVERSE,{})", xor + 1);
    }
    let group = 32 - and;
    if xor == 0 && group.is_power_of_two() && or < group && and == 32 - group {
        return format!("swizzle(BROADCAST,{group},{or})");
    }
    let mut s = String::new();
    for bit in (0..5).rev() {
        let a = and >> bit & 1;
        let o = or >> bit & 1;
        let x = xor >> bit & 1;
        s.push(match (a, o, x) {
            (1, 0, 0) => 'p',
            (1, 0, 1) => 'i',
            (_, 1, 0) | (0, 0, 1) => '1',
            (1, 1, 1) => '0',
            _ => '0',
        });
    }
    format!("swizzle(BITMASK_PERM,\"{s}\")")
}

/// The address dwords an image instruction reads.
fn image_addresses(name: &str, dim: u32, a16: bool) -> u32 {
    let coords: u32 = [1, 2, 3, 3, 2, 3, 3, 4][dim as usize & 7];
    let grads: u32 = [2, 4, 6, 4, 2, 4, 4, 4][dim as usize & 7];
    let rest = name.trim_start_matches("IMAGE_");
    let mut extra = 0u32;
    let mut grad = 0u32;
    let mut g16 = false;
    let mut coord = coords;
    for part in rest.split('_') {
        match part {
            "C" => extra += 1,
            "O" => extra += 1,
            "B" => extra += 1,
            "L" | "MIP" | "CL" => coord += 1,
            "D" | "CD" => grad = grads,
            "G16" => g16 = true,
            _ => {}
        }
    }
    if rest.starts_with("GET_RESINFO") {
        return 1;
    }
    if rest.starts_with("GET_LOD") {
        coord = coords.min(3);
    }
    if rest.starts_with("MSAA_LOAD")
        || rest.starts_with("LOAD")
        || rest.starts_with("STORE")
        || rest.starts_with("ATOMIC")
    {
        coord = coord.min(coords + if rest.contains("MIP") { 1 } else { 0 });
    }
    if g16 {
        grad = 2 * (grad / 2).div_ceil(2);
    }
    let total = extra + grad + coord;
    if a16 {
        extra + (grad + coord).div_ceil(2)
    } else {
        total
    }
}

/// LLVM's register tuple for a contiguous address of `n` dwords.
fn vaddr_tuple(n: u32) -> u32 {
    match n {
        0..=12 => n.max(1),
        _ => 16,
    }
}

fn buffer_format(isa: Isa, n: u32) -> Option<&'static str> {
    match isa {
        Isa::Gfx10_3 | Isa::Ps5 => crate::gfx10_3::BUFFER_FORMATS.get(n as usize).copied(),
    }
}

fn hwreg_name(isa: Isa, id: u32) -> Option<&'static str> {
    match isa {
        Isa::Gfx10_3 | Isa::Ps5 => crate::gfx10_3::HWREGS
            .iter()
            .find(|(i, _)| *i == id)
            .map(|(_, n)| *n),
    }
}

fn sendmsg_name(isa: Isa, msg: u32) -> Option<&'static str> {
    match isa {
        Isa::Gfx10_3 | Isa::Ps5 => crate::gfx10_3::MESSAGES
            .iter()
            .find(|(i, _)| *i == msg)
            .map(|(_, n)| *n),
    }
}

fn image_dim(isa: Isa, n: u32) -> &'static str {
    match isa {
        Isa::Gfx10_3 | Isa::Ps5 => crate::gfx10_3::IMAGE_DIMS[n as usize & 7],
    }
}

/// An SMEM byte offset, the signed 21-bit OFFSET field, in hex.
fn smem_offset(off: u32) -> String {
    let v = ((off << 11) as i32) >> 11;
    if v < 0 {
        format!("-{:#x}", v.unsigned_abs())
    } else {
        format!("{v:#x}")
    }
}
