//! The guest clock, I/O accesses and sync points (docs/abi.md section 13).
//!
//! The clock's budget lives in the C local `budget` of the function; the
//! function stores it to the context before every runtime call and reloads
//! it after (see `state.rs`).

use relift_guest::Frontend;
use relift_ir::{Block, Endian, IoKind, IoMap, Op, Value, Width};

use crate::value::Emitted;

pub(crate) use relift_guest::BUDGET;

/// The statement that reloads the budget from the clock `clk` after a
/// runtime call, with the resets of the frontend's clock locals.
pub(crate) fn reload_budget(fe: &dyn Frontend, clk: &str) -> String {
    match fe.clock_locals() {
        Some((_, reset)) => format!("{BUDGET} = {clk}.{BUDGET}; {reset}"),
        None => format!("{BUDGET} = {clk}.{BUDGET};"),
    }
}

/// Whether `b` uses the clock, an I/O access or a sync point.
pub(crate) fn uses_clock(b: &Block) -> bool {
    b.insts.iter().any(|i| {
        matches!(
            i.op,
            Op::Tick(_) | Op::TickIf(..) | Op::IoLoad { .. } | Op::IoStore { .. } | Op::Sync
        )
    })
}

/// The runtime calls an access of `n` bytes makes, as `(offset, size)` in
/// address order, each of a supported size (1, 2, 4 or 8) that does not
/// cross an 8-byte boundary of the value.
fn pieces(n: u32) -> Vec<(u32, u32)> {
    let mut out = Vec::new();
    let mut off = 0;
    while off < n {
        let left = n - off;
        let room = 8 - off % 8;
        let size = [8, 4, 2, 1]
            .into_iter()
            .find(|s| *s <= left && *s <= room)
            .unwrap_or(1);
        out.push((off, size));
        off += size;
    }
    out
}

fn bytes(w: Width) -> Result<u32, String> {
    match w.bytes() {
        Some(n) if (1..=16).contains(&n) => Ok(n),
        _ => Err(format!("a {}-bit I/O access", w.bits())),
    }
}

/// The C type of an access of `n` bytes.
pub(crate) fn ty_of(n: u32) -> &'static str {
    ty(n)
}

fn ty(n: u32) -> &'static str {
    if n <= 8 { "uint64_t" } else { "rl_u128" }
}

fn mask(size: u32) -> String {
    format!("UINT64_C({:#x})", u64::MAX >> (64 - 8 * size.min(8)))
}

/// `e` with its `n` low bytes in the opposite order.
fn bswap(e: &str, n: u32) -> String {
    match n {
        1 => e.to_string(),
        2 => format!("__builtin_bswap16((uint16_t)({e}))"),
        4 => format!("__builtin_bswap32((uint32_t)({e}))"),
        8 => format!("__builtin_bswap64((uint64_t)({e}))"),
        16 => format!("rl_e_bswap128((rl_u128)({e}))"),
        _ if n < 8 => format!("(__builtin_bswap64((uint64_t)({e})) >> {})", 64 - 8 * n),
        _ => format!("(rl_e_bswap128((rl_u128)({e})) >> {})", 128 - 8 * n),
    }
}

/// The C condition that an access of `n` bytes at `a` (a `uint64_t`) goes to
/// the device hook; `None` when it never does.
fn device_cond(
    io: &IoMap,
    bits: u32,
    n: u32,
    kind: IoKind,
    write: bool,
    a: &str,
) -> Option<String> {
    if kind == IoKind::Device {
        return Some("1".into());
    }
    let intervals = io.device_intervals(bits, write);
    let top = u64::MAX >> (64 - bits.clamp(1, 64));
    if intervals
        .iter()
        .any(|&(first, last)| first == 0 && last >= top)
    {
        return Some("1".into());
    }
    let parts: Vec<String> = intervals
        .iter()
        .map(|(first, last)| {
            let lo = first.saturating_sub(u64::from(n) - 1);
            if lo > 0 {
                format!("({a} <= UINT64_C({last:#x}) && {a} >= UINT64_C({lo:#x}))")
            } else {
                format!("{a} <= UINT64_C({last:#x})")
            }
        })
        .collect();
    (!parts.is_empty()).then(|| parts.join(" || "))
}

/// A big-endian load of `n` bytes at `a` (a `uint64_t`) from RAM in the
/// word layout of [`Frontend::ram_words`], as a value of type `ty(n)`.
pub(crate) fn words_load(n: u32, a: &str) -> String {
    match n {
        1 => format!("(uint64_t)rl_ld8(mem, {a} ^ 3)"),
        2 => format!("(uint64_t)rl_ld16(mem, {a} ^ 2)"),
        4 => format!("(uint64_t)rl_ld32(mem, {a})"),
        8 => format!("rl_e_rot32(rl_ld64(mem, {a}))"),
        _ => {
            let t = ty(n);
            let mut e = format!("({t})0");
            for k in 0..n {
                e = format!("(({e}) << 8 | ({t})rl_ld8(mem, ({a} + {k}) ^ 3))");
            }
            e
        }
    }
}

/// The statement of a big-endian store of the `n` low bytes of `v` at `a`
/// to RAM in the word layout of [`Frontend::ram_words`].
pub(crate) fn words_store(n: u32, a: &str, v: &str) -> String {
    match n {
        1 => format!("rl_st8(mem, {a} ^ 3, (uint8_t)({v}));"),
        2 => format!("rl_st16(mem, {a} ^ 2, (uint16_t)({v}));"),
        4 => format!("rl_st32(mem, {a}, (uint32_t)({v}));"),
        8 => format!("rl_st64(mem, {a}, rl_e_rot32((uint64_t)({v})));"),
        _ => (0..n)
            .map(|k| {
                format!(
                    "rl_st8(mem, ({a} + {k}) ^ 3, (uint8_t)(({v}) >> {}));",
                    8 * (n - 1 - k)
                )
            })
            .collect::<Vec<_>>()
            .join(" "),
    }
}

/// The C for a tick, I/O access or sync point `b.insts[i]`.
pub(crate) fn emit(
    fe: &dyn Frontend,
    b: &Block,
    i: usize,
    val: &dyn Fn(Value) -> String,
    io: &IoMap,
) -> Result<Emitted, String> {
    let inst = &b.insts[i];
    let what = match inst.op {
        Op::Tick(_) | Op::TickIf(..) => "a guest clock tick",
        Op::Sync => "a sync point",
        _ => "an I/O access",
    };
    let clk = fe.clock().ok_or_else(|| what.to_string())?;
    let (read_call, write_call) = fe.io_calls();
    let bits = b.addr_width.bits().min(64);
    let wv = |v: Value| b.insts[v.index()].width.unwrap_or(Width::W1);
    Ok(match &inst.op {
        Op::Tick(c) => Emitted::Stmt(format!("{BUDGET} -= INT64_C({c})")),
        Op::TickIf(c, k) => {
            Emitted::Stmt(format!("{BUDGET} -= (int64_t){} * INT64_C({k})", val(*c)))
        }
        Op::Sync => Emitted::Stmt("(void)0".into()),
        Op::IoLoad { addr, endian, kind } => {
            let n = bytes(inst.width.unwrap_or(Width::W8))?;
            let t = ty(n);
            let words = fe.ram_words();
            if words && *endian != Endian::Big {
                return Err("a little-endian access to word-layout RAM".into());
            }
            let plain = match n {
                _ if words => format!("r_ = ({t})({});", words_load(n, "a_")),
                1 | 2 | 4 | 8 | 16 => format!("r_ = rl_ld{}(mem, a_);", 8 * n),
                _ => format!(
                    "r_ = 0; for (unsigned i_ = 0; i_ < {n}; ++i_) r_ |= ({t})rl_ld8(mem, a_ + i_) << (8 * i_);"
                ),
            };
            let mut s = format!("({{ uint64_t a_ = (uint64_t){}; {t} r_;", val(*addr));
            match device_cond(io, bits, n, *kind, false, "a_") {
                None => s.push_str(&format!(" {plain}")),
                Some(cond) if cond == "1" => {
                    s.push_str(&format!(" {clk}.{BUDGET} = {BUDGET}; r_ = 0;"));
                    for (off, size) in pieces(n) {
                        let call =
                            format!("{read_call}(c, mem, a_ + {off}, {size}) & {}", mask(size));
                        s.push_str(&format!(" r_ |= (({t})({call})) << {};", 8 * off));
                    }
                    s.push_str(&format!(" {}", reload_budget(fe, clk)));
                    if words {
                        s.push_str(&format!(" r_ = ({t})({});", bswap("r_", n)));
                    }
                }
                Some(cond) => {
                    s.push_str(&format!(
                        " if ({cond}) {{ {clk}.{BUDGET} = {BUDGET}; r_ = 0;"
                    ));
                    for (off, size) in pieces(n) {
                        let call =
                            format!("{read_call}(c, mem, a_ + {off}, {size}) & {}", mask(size));
                        s.push_str(&format!(" r_ |= (({t})({call})) << {};", 8 * off));
                    }
                    s.push_str(&format!(" {}", reload_budget(fe, clk)));
                    if words {
                        s.push_str(&format!(" r_ = ({t})({});", bswap("r_", n)));
                    }
                    s.push_str(&format!(" }} else {{ {plain} }}"));
                }
            }
            let r = if *endian == Endian::Big && !words {
                bswap("r_", n)
            } else {
                "r_".into()
            };
            s.push_str(&format!(" {r}; }})"));
            Emitted::Value(s)
        }
        Op::IoStore {
            addr,
            value,
            endian,
            kind,
        } => {
            let n = bytes(wv(*value))?;
            let t = ty(n);
            let words = fe.ram_words();
            if words && *endian != Endian::Big {
                return Err("a little-endian access to word-layout RAM".into());
            }
            let v = format!("({t}){}", val(*value));
            let d = if *endian == Endian::Big {
                bswap("v_", n)
            } else {
                "v_".into()
            };
            let plain = match n {
                _ if words => words_store(n, "a_", "v_"),
                1 | 2 | 4 | 8 | 16 => format!("rl_st{}(mem, a_, d_);", 8 * n),
                _ => format!(
                    "for (unsigned i_ = 0; i_ < {n}; ++i_) rl_st8(mem, a_ + i_, (uint8_t)(d_ >> (8 * i_)));"
                ),
            };
            let plain = format!("RL_E_WATCH(a_, {n}); {plain}");
            let mut s = format!(
                "({{ uint64_t a_ = (uint64_t){}; {t} v_ = {v}; {t} d_ = ({t})({d}); (void)v_; (void)d_;",
                val(*addr)
            );
            match device_cond(io, bits, n, *kind, true, "a_") {
                None => s.push_str(&format!(" {plain}")),
                Some(cond) if cond == "1" => {
                    s.push_str(&format!(" {clk}.{BUDGET} = {BUDGET};"));
                    for (off, size) in pieces(n) {
                        s.push_str(&format!(
                            " {write_call}(c, mem, a_ + {off}, {size}, (uint64_t)((d_ >> {}) & {}));",
                            8 * off,
                            mask(size)
                        ));
                    }
                    s.push_str(&format!(" {}", reload_budget(fe, clk)));
                }
                Some(cond) => {
                    s.push_str(&format!(" if ({cond}) {{ {clk}.{BUDGET} = {BUDGET};"));
                    for (off, size) in pieces(n) {
                        s.push_str(&format!(
                            " {write_call}(c, mem, a_ + {off}, {size}, (uint64_t)((d_ >> {}) & {}));",
                            8 * off,
                            mask(size)
                        ));
                    }
                    s.push_str(&format!(
                        " {} }} else {{ {plain} }}",
                        reload_budget(fe, clk)
                    ));
                }
            }
            s.push_str(" (void)0; })");
            Emitted::Stmt(s)
        }
        _ => return Err(what.to_string()),
    })
}

/// The statements of a preemption point: when another host thread ended
/// the budget of the preemption clock `clk`, call `rl_preempt`. The
/// registers stay in their locals: the scheduler only waits, so storing
/// them would keep values alive (flags above all) that the code drops.
pub(crate) fn preempt(clk: &str) -> String {
    format!("    if (RL_UNLIKELY(rl_time_spent(&{clk})))\n        rl_preempt(c);\n")
}

/// The statements of a sync point: when the budget is spent, run `store`
/// (the context stores), call `rl_sync` (or the frontend's
/// [`Frontend::sync_call`]) with the exit target `next` and run `reload`;
/// with [`Frontend::sync_always`], with no test of the budget.
pub(crate) fn sync(fe: &dyn Frontend, b: &Block, next: &str, store: &str, reload: &str) -> String {
    let call = fe
        .sync_call(b, next)
        .unwrap_or_else(|| format!("rl_sync(c, mem, {next})"));
    let bp = format!("    RL_E_BP({next}, {store}, {reload});\n");
    if fe.sync_always() {
        return format!(
            "{bp}    {store}\n    if (RL_UNLIKELY({call}))\n        return RL_PENDING;\n    {reload}\n"
        );
    }
    format!("{bp}    RL_E_SYNC({store}, {call}, {reload});\n")
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_ir::AddrClass;

    #[test]
    fn an_address_space_of_devices_needs_no_range_check() {
        let all = IoMap {
            ranges: Vec::new(),
            default: AddrClass::Device,
        };
        assert_eq!(
            device_cond(&all, 16, 1, IoKind::Any, true, "a_").as_deref(),
            Some("1")
        );
        assert_eq!(
            device_cond(&IoMap::memory(), 16, 1, IoKind::Any, true, "a_"),
            None
        );
    }
}
