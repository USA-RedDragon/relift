//! The CPUs a bundled mod's hooks may be written for: per CPU, the mod
//! header the build compiles a source with (`relift/<cpu>/mod.h`), the
//! register names a binding may give, and how many arguments its calling
//! convention passes in registers.

/// One CPU's part of the hook model.
#[derive(Clone, Copy)]
pub struct HookCpu {
    /// The CPU's name in messages.
    pub label: &'static str,
    /// The mod header of the CPU, which includes `relift/mod.h`.
    pub header: &'static str,
    /// Whether a binding may name the register.
    pub is_reg: fn(&str) -> bool,
    /// Integer arguments passed in registers (`RL_ARG`), 0 for a CPU with no
    /// calling convention.
    pub args: u32,
    /// Floating-point arguments passed in registers (`RL_FARG`).
    pub fargs: u32,
    /// Whether the CPU's calling convention has a result register
    /// (`RL_RET`).
    pub ret: bool,
}

impl std::fmt::Debug for HookCpu {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.label)
    }
}

fn num(s: &str, max: u32) -> bool {
    !s.is_empty()
        && (s == "0" || !s.starts_with('0'))
        && s.bytes().all(|b| b.is_ascii_digit())
        && s.parse::<u32>().is_ok_and(|n| n <= max)
}

fn numbered(name: &str, prefix: &str, max: u32) -> bool {
    name.strip_prefix(prefix).is_some_and(|n| num(n, max))
}

/// A64 (Switch, Switch 2, Linux arm64): AAPCS64.
pub const A64: HookCpu = HookCpu {
    label: "A64",
    header: "relift/arm64/mod.h",
    is_reg: super::hooks::a64_register,
    args: 8,
    fargs: 8,
    ret: true,
};

/// ARM32 registers: r0 to r14 and the names sp, lr, ip and fp.
pub fn arm32_register(name: &str) -> bool {
    matches!(name, "sp" | "lr" | "ip" | "fp") || numbered(name, "r", 14)
}

/// ARM32 and Thumb (Game Boy Advance, Nintendo DS): AAPCS, r0 to r3.
pub const ARM32: HookCpu = HookCpu {
    label: "ARM32",
    header: "relift/arm32/mod.h",
    is_reg: arm32_register,
    args: 4,
    fargs: 0,
    ret: true,
};

/// SM83 registers: the 8-bit a, b, c, d, e, f, h, l and the pairs af, bc,
/// de, hl and sp.
pub fn sm83_register(name: &str) -> bool {
    matches!(
        name,
        "a" | "b" | "c" | "d" | "e" | "f" | "h" | "l" | "af" | "bc" | "de" | "hl" | "sp"
    )
}

/// SM83 (Game Boy, Game Boy Color): no calling convention; a is the result
/// `rl_return_u64` sets.
pub const SM83: HookCpu = HookCpu {
    label: "SM83",
    header: "relift/sm83/mod.h",
    is_reg: sm83_register,
    args: 0,
    fargs: 0,
    ret: false,
};

/// Z80 registers: the SM83's set plus ix, iy, their halves, i, r and the
/// shadow pairs af_, bc_, de_ and hl_.
pub fn z80_register(name: &str) -> bool {
    sm83_register(name)
        || matches!(
            name,
            "ix" | "iy" | "ixh" | "ixl" | "iyh" | "iyl" | "i" | "r" | "af_" | "bc_" | "de_" | "hl_"
        )
}

/// Z80 (Master System, Game Gear): no calling convention; a is the result
/// `rl_return_u64` sets.
pub const Z80: HookCpu = HookCpu {
    label: "Z80",
    header: "relift/z80/mod.h",
    is_reg: z80_register,
    args: 0,
    fargs: 0,
    ret: false,
};

/// The MIPS o32 names of r0 to r31.
const MIPS_NAMES: [&str; 32] = [
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6",
    "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp",
    "ra",
];

/// MIPS registers: r0 to r31 by number or o32 name (s8 for fp too), hi,
/// lo and f0 to f31.
pub fn mips_register(name: &str) -> bool {
    MIPS_NAMES.contains(&name)
        || matches!(name, "s8" | "hi" | "lo")
        || numbered(name, "r", 31)
        || numbered(name, "f", 31)
}

/// MIPS III (VR4300, Nintendo 64): o32, a0 to a3 and f12, f14; the result in
/// v0 or f0.
pub const MIPS: HookCpu = HookCpu {
    label: "MIPS",
    header: "relift/mips/mod.h",
    is_reg: mips_register,
    args: 4,
    fargs: 2,
    ret: true,
};

/// RSP registers: the scalar r0 to r31 (by number) and the vector vr0 to
/// vr31.
pub fn rsp_register(name: &str) -> bool {
    numbered(name, "r", 31) || numbered(name, "vr", 31)
}

/// The Nintendo 64's RSP: microcode has no calling convention.
pub const RSP: HookCpu = HookCpu {
    label: "RSP",
    header: "relift/rsp/mod.h",
    is_reg: rsp_register,
    args: 0,
    fargs: 0,
    ret: false,
};

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn each_cpu_names_its_own_registers() {
        let cases: [(&HookCpu, &[&str], &[&str]); 6] = [
            (&A64, &["x0", "w30", "sp", "d31"], &["r0", "a", "x31"]),
            (
                &ARM32,
                &["r0", "r14", "sp", "lr"],
                &["r15", "pc", "x0", "r01"],
            ),
            (&SM83, &["a", "hl", "sp", "f"], &["ix", "x0", "pc"]),
            (&Z80, &["a", "ix", "iyl", "hl_"], &["x0", "pc", "af'"]),
            (
                &MIPS,
                &["a0", "ra", "r31", "f12", "hi", "s8"],
                &["r32", "x0", "f32"],
            ),
            (&RSP, &["r0", "r31", "vr0", "vr31"], &["v0", "a0", "vr32"]),
        ];
        for (cpu, good, bad) in cases {
            for r in good {
                assert!((cpu.is_reg)(r), "{cpu:?} {r}");
            }
            for r in bad {
                assert!(!(cpu.is_reg)(r), "{cpu:?} {r}");
            }
        }
    }
}
