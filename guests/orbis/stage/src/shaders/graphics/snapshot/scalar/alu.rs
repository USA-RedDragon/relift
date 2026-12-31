//! Scalar values are unsigned C temporaries, including signed bit patterns.
//! Shifts are masked and signed operations avoid host overflow and signed shifts.

use super::Graph;

impl Graph {
    fn extract(&mut self, value: u32, control: u32, width: u32, signed: bool) -> u32 {
        let offset = self.expr(&[control], &format!("$a & {}", width - 1));
        let size = self.expr(&[control], &format!("($a >> 16) & {}", 2 * width - 1));
        let count = self.expr(
            &[size, offset],
            &format!("$a < {width} - $b ? $a : {width} - $b"),
        );
        let mask = self.expr(&[count], "$a ? UINT64_MAX >> ((64 - $a) & 63) : 0");
        let bits = self.expr(&[value, offset, mask], "($a >> $b) & $c");
        if signed {
            let sign = self.expr(&[mask], "$a ^ ($a >> 1)");
            self.expr(&[bits, sign], "($a ^ $b) - $b")
        } else {
            bits
        }
    }

    fn reverse(&mut self, mut value: u32, bits: u32) -> u32 {
        let mut shift = 1;
        while shift < bits {
            let mask = u64::MAX / ((1u64 << shift) + 1);
            value = self.expr(
                &[value],
                &format!("(($a & {mask}ULL) << {shift}) | (($a >> {shift}) & {mask}ULL)"),
            );
            shift *= 2;
        }
        value
    }

    fn count(&mut self, name: &str, mut value: u32) -> u32 {
        let wide = name.ends_with("64");
        let bits = if wide { 64 } else { 32 };
        let mask = if wide { "UINT64_MAX" } else { "UINT32_MAX" };
        if name.starts_with("S_FF0_") || name.starts_with("S_BCNT0_") {
            value = self.expr(&[value], &format!("$a ^ {mask}"));
        }
        if matches!(name, "S_FLBIT_I32" | "S_FLBIT_I32_I64") {
            value = self.expr(
                &[value],
                &format!("($a >> {}) ? ($a ^ {mask}) : $a", bits - 1),
            );
        }
        if name.starts_with("S_FLBIT_") {
            value = self.reverse(value, bits);
        }
        let first = !name.starts_with("S_BCNT");
        let original = value;
        if first {
            value = self.expr(&[value], "($a & (0ULL - $a)) - 1");
        }
        value = self.expr(&[value], "$a - (($a >> 1) & 0x5555555555555555ULL)");
        value = self.expr(
            &[value],
            "($a & 0x3333333333333333ULL) + (($a >> 2) & 0x3333333333333333ULL)",
        );
        value = self.expr(
            &[value],
            "(($a + ($a >> 4)) & 0x0f0f0f0f0f0f0f0fULL) * 0x0101010101010101ULL >> 56",
        );
        if first {
            self.expr(&[original, value], "$a ? $b : UINT32_MAX")
        } else {
            value
        }
    }

    fn compare(&mut self, name: &str, a: u32, b: u32) -> Option<u32> {
        if name.starts_with("S_BITCMP") {
            let mask = if name.ends_with("64") { 63 } else { 31 };
            let bit = u32::from(name.starts_with("S_BITCMP1"));
            return Some(self.expr(&[a, b], &format!("(($a >> ($b & {mask})) & 1) == {bit}")));
        }
        let op = match name.split('_').nth(2)? {
            "EQ" => "==",
            "LG" => "!=",
            "GT" => ">",
            "GE" => ">=",
            "LT" => "<",
            "LE" => "<=",
            _ => return None,
        };
        let signed = name.ends_with("_I32");
        let key = if signed { " ^ 0x80000000u" } else { "" };
        Some(self.expr(&[a, b], &format!("($a{key}) {op} ($b{key})")))
    }

    pub(super) fn calculate(
        &mut self,
        name: &str,
        a: u32,
        b: u32,
        scc: u32,
        wide: bool,
    ) -> Option<(u32, Option<u32>)> {
        if name.starts_with("S_CMP") || name.starts_with("S_BITCMP") {
            return Some((0, Some(self.compare(name, a, b)?)));
        }
        let bits = if wide { 64 } else { 32 };
        let mask = bits - 1;
        let args = &[a, b];
        let mut preserve = false;
        let mut flag = None;
        let result = match name {
            "S_MOV_B32" | "S_MOV_B64" | "S_MOVK_I32" => return Some((a, None)),
            "S_CMOV_B32" | "S_CMOV_B64" | "S_CMOVK_I32" | "S_CSELECT_B32" | "S_CSELECT_B64" => {
                return Some((self.expr(&[scc, a, b], "$a ? $b : $c"), None));
            }
            "S_LSHL1_ADD_U32" | "S_LSHL2_ADD_U32" | "S_LSHL3_ADD_U32" | "S_LSHL4_ADD_U32" => {
                let n = name.as_bytes()[6] - b'0';
                let sum = self.expr(args, &format!("(uint32_t)($a << {n}) + $b"));
                flag = Some(self.expr(args, &format!("($a << {n}) + $b > UINT32_MAX")));
                sum
            }
            "S_ADD_U32" | "S_ADDC_U32" => {
                let sum = if name == "S_ADDC_U32" {
                    self.expr(&[a, b, scc], "$a + $b + $c")
                } else {
                    self.expr(args, "$a + $b")
                };
                flag = Some(self.expr(&[sum], "$a >> 32"));
                sum
            }
            "S_SUB_U32" | "S_SUBB_U32" => {
                let right = if name == "S_SUBB_U32" {
                    self.expr(&[b, scc], "$a + $b")
                } else {
                    b
                };
                flag = Some(self.expr(&[a, right], "$a < $b"));
                self.expr(&[a, right], "$a - $b")
            }
            "S_ADD_I32" | "S_ADDK_I32" | "S_SUB_I32" => {
                let sub = name == "S_SUB_I32";
                let v = self.expr(args, if sub { "$a - $b" } else { "$a + $b" });
                let invert = if sub { "" } else { "~" };
                flag = Some(self.expr(
                    &[a, b, v],
                    &format!("(({invert}($a ^ $b) & ($a ^ $c)) >> 31) & 1"),
                ));
                v
            }
            "S_MIN_I32" | "S_MIN_U32" | "S_MAX_I32" | "S_MAX_U32" => {
                let key = if name.ends_with("I32") {
                    " ^ 0x80000000u"
                } else {
                    ""
                };
                let op = if name.starts_with("S_MIN") { "<" } else { ">" };
                let choose = self.expr(args, &format!("($a{key}) {op} ($b{key})"));
                flag = Some(choose);
                self.expr(&[choose, a, b], "$a ? $b : $c")
            }
            "S_AND_B32" | "S_AND_B64" => self.expr(args, "$a & $b"),
            "S_OR_B32" | "S_OR_B64" => self.expr(args, "$a | $b"),
            "S_XOR_B32" | "S_XOR_B64" => self.expr(args, "$a ^ $b"),
            "S_ANDN2_B32" | "S_ANDN2_B64" => self.expr(args, "$a & ~$b"),
            "S_ORN2_B32" | "S_ORN2_B64" => self.expr(args, "$a | ~$b"),
            "S_NAND_B32" | "S_NAND_B64" => self.expr(args, "~($a & $b)"),
            "S_NOR_B32" | "S_NOR_B64" => self.expr(args, "~($a | $b)"),
            "S_XNOR_B32" | "S_XNOR_B64" => self.expr(args, "~($a ^ $b)"),
            "S_NOT_B32" | "S_NOT_B64" => self.expr(&[a], "~$a"),
            "S_LSHL_B32" | "S_LSHL_B64" => self.expr(args, &format!("$a << ($b & {mask})")),
            "S_LSHR_B32" | "S_LSHR_B64" => self.expr(args, &format!("$a >> ($b & {mask})")),
            "S_ASHR_I32" | "S_ASHR_I64" => {
                let fill = self.expr(&[a], &format!("0ULL - ($a >> {mask})"));
                let high = if wide { "UINT64_MAX" } else { "UINT32_MAX" };
                self.expr(
                    &[a, b, fill],
                    &format!("((($a ^ $c) & {high}) >> ($b & {mask})) ^ $c"),
                )
            }
            "S_BFE_U32" | "S_BFE_I32" | "S_BFE_U64" | "S_BFE_I64" => {
                self.extract(a, b, bits, name.starts_with("S_BFE_I"))
            }
            "S_ABS_I32" | "S_ABSDIFF_I32" => {
                let diff = if name == "S_ABS_I32" {
                    a
                } else {
                    self.expr(args, "(uint32_t)($a - $b)")
                };
                self.expr(&[diff], "($a >> 31) ? 0ULL - $a : $a")
            }
            "S_BCNT0_I32_B32" | "S_BCNT1_I32_B32" | "S_BCNT0_I32_B64" | "S_BCNT1_I32_B64" => {
                self.count(name, a)
            }
            "S_FF0_I32_B32" | "S_FF0_I32_B64" | "S_FF1_I32_B32" | "S_FF1_I32_B64"
            | "S_FLBIT_I32_B32" | "S_FLBIT_I32_B64" | "S_FLBIT_I32" | "S_FLBIT_I32_I64" => {
                return Some((self.count(name, a), None));
            }
            "S_BREV_B32" | "S_BREV_B64" => return Some((self.reverse(a, bits), None)),
            _ => {
                preserve = true;
                match name {
                    "S_MUL_I32" | "S_MULK_I32" => self.expr(args, "$a * $b"),
                    "S_MUL_HI_U32" => self.expr(args, "($a * $b) >> 32"),
                    "S_MUL_HI_I32" => self.expr(args, "((($a ^ 0x80000000u) - 0x80000000u) * (($b ^ 0x80000000u) - 0x80000000u)) >> 32"),
                    "S_PACK_LL_B32_B16" => self.expr(args, "($a & 65535) | ($b << 16)"),
                    "S_PACK_LH_B32_B16" => self.expr(args, "($a & 65535) | ($b & 0xffff0000u)"),
                    "S_PACK_HH_B32_B16" => self.expr(args, "($a >> 16) | ($b & 0xffff0000u)"),
                    "S_BFM_B32" | "S_BFM_B64" => self.expr(args, &format!("((1ULL << ($a & {mask})) - 1) << ($b & {mask})")),
                    "S_SEXT_I32_I8" => self.expr(&[a], "(($a & 255) ^ 128) - 128"),
                    "S_SEXT_I32_I16" => self.expr(&[a], "(($a & 65535) ^ 32768) - 32768"),
                    "S_BITSET0_B32" | "S_BITSET0_B64" => self.expr(args, &format!("$b & ~(1ULL << ($a & {mask}))")),
                    "S_BITSET1_B32" | "S_BITSET1_B64" => self.expr(args, &format!("$b | (1ULL << ($a & {mask}))")),
                    "S_BITREPLICATE_B64_B32" => {
                        let mut v = a;
                        for n in [16,8,4,2,1] {
                            let m = u64::MAX / ((1u64 << n) + 1);
                            v = self.expr(&[v], &format!("($a | ($a << {n})) & {m}ULL"));
                        }
                        self.expr(&[v], "$a | ($a << 1)")
                    }
                    _ => return None,
                }
            }
        };
        let value = if wide {
            result
        } else {
            self.expr(&[result], "(uint32_t)$a")
        };
        if !preserve && flag.is_none() {
            flag = Some(self.expr(&[value], "$a != 0"));
        }
        Some((value, flag))
    }
}
