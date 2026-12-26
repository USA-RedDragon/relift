//! Routine-by-routine differential against an image the user supplies:
//! with `RELIFT_CHANNELF_ORACLE_BIOS` naming a 2 KiB BIOS image (or two
//! 1 KiB PSU images as `psu1:psu2`), every entry point a cartridge calls
//! runs in both images through the same lifted-path machine on a generated,
//! deterministic set of synthetic inputs (no ROM data), and everything a
//! caller can observe is compared: CPU registers, the scratchpad, the port
//! latches, every port access and data read with its clock, every pixel
//! written with its clock, the final video RAM and the clocks run.
//!
//! One run gives both implementations our own bitmap data on BLIT's data bus
//! and compares every event. A second runs both ROMs unchanged. It allows
//! different art and intra-glyph timing, and counts cases where BLIT actually
//! read program instructions as pixels separately from ordinary font draws.
//! A damaged return is checked through the transfer itself, including the
//! destination and elapsed clocks, not subsequent unrelated execution.
//! The differential is skipped with a note when the variable is unset.

mod machine;

use std::collections::BTreeMap;
use std::ops::Range;

use machine::{Cpu, Machine, PortAccess, RETURN};
use relift_channelf_bios as bios;

const ORACLE: &str = "RELIFT_CHANNELF_ORACLE_BIOS";

fn oracle() -> Option<Vec<u8>> {
    let spec = std::env::var_os(ORACLE)?;
    let spec = spec.to_string_lossy().into_owned();
    let image = match spec.split_once(':') {
        Some((a, b)) => {
            let mut v = std::fs::read(a).unwrap_or_else(|e| panic!("{ORACLE} {a}: {e}"));
            let w = std::fs::read(b).unwrap_or_else(|e| panic!("{ORACLE} {b}: {e}"));
            assert!(
                v.len() == 1024 && w.len() == 1024,
                "{ORACLE}: each PSU is 1024 bytes"
            );
            v.extend_from_slice(&w);
            v
        }
        None => std::fs::read(&spec).unwrap_or_else(|e| panic!("{ORACLE} {spec}: {e}")),
    };
    assert_eq!(image.len(), 2048, "{ORACLE}: the image is 2048 bytes");
    Some(image)
}

fn font_range() -> Range<usize> {
    usize::from(bios::FONT)..usize::from(bios::FONT) + 5 * bios::GLYPHS
}

fn in_font(addr: u16) -> bool {
    font_range().contains(&usize::from(addr))
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn byte(&mut self) -> u8 {
        (self.next() >> 24) as u8
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    fn pick<T: Copy>(&mut self, v: &[T]) -> T {
        v[self.below(v.len() as u64) as usize]
    }

    fn pick_or(&mut self, v: &[u8]) -> u8 {
        let r = self.byte();
        let i = self.below(v.len() as u64 + 1) as usize;
        v.get(i).copied().unwrap_or(r)
    }
}

#[derive(Clone)]
struct Case {
    routine: &'static str,
    name: String,
    entry: u16,
    stop: Option<u16>,
    limit: u64,
    scratch: [u8; 64],
    cpu: Cpu,
    cart: Vec<(u16, u8)>,
    latch: [u8; 4],
    vram: u64,
    script: Vec<(u64, u64, u8, u8)>,
}

const PORTS: [usize; 4] = [0, 1, 4, 5];

const STACKS: [u8; 9] = [0x28, 0x28, 0x3C, 0x3D, 0x3E, 0x3F, 0x00, 0x01, 0x30];

impl Case {
    fn new(rng: &mut Rng, routine: &'static str, name: String, entry: u16, limit: u64) -> Case {
        let mut scratch = [0u8; 64];
        for r in scratch.iter_mut() {
            *r = rng.byte();
        }
        scratch[59] = rng.pick(&STACKS);
        let cpu = Cpu {
            a: rng.byte(),
            w: rng.byte() & 0x1F,
            is: rng.byte() & 0x3F,
            dc0: rng.next() as u16,
            dc1: rng.next() as u16,
            pc1: 0,
        };
        let latch = [rng.byte() & 0xF0, rng.byte(), rng.byte(), rng.byte()];
        Case {
            routine,
            name,
            entry,
            stop: None,
            limit,
            scratch,
            cpu,
            cart: Vec::new(),
            latch,
            vram: rng.next(),
            script: Vec::new(),
        }
    }

    fn table(&mut self, rng: &mut Rng, at: u16, len: u16) {
        for i in 0..len {
            self.cart.push((at.wrapping_add(i), rng.byte()));
        }
    }
}

struct Out {
    result: Result<u64, String>,
    code_reads: usize,
    cpu: Cpu,
    scratch: [u8; 64],
    latch: [u8; 4],
    ports: Vec<PortAccess>,
    reads: Vec<(u64, u16)>,
    writes: Vec<(u64, u8, u8, u8)>,
    vram: Vec<[u8; 128]>,
}

struct Runner {
    m: Machine,
    common: bool,
}

impl Runner {
    fn new(image: &[u8]) -> Runner {
        Runner {
            m: Machine::new(image),
            common: false,
        }
    }

    fn run(&mut self, c: &Case) -> Out {
        let mut m = self.m.fresh();
        {
            let mut b = m.bus.borrow_mut();
            b.bitmap_source = self.common.then_some(bios::IMAGE);
            for (i, &p) in PORTS.iter().enumerate() {
                b.latch[p] = c.latch[i];
            }
            for &(a, v) in &c.cart {
                b.cart.insert(a, v);
            }
            b.script = c.script.clone();
            let mut s = c.vram;
            for row in b.vram.iter_mut() {
                for px in row.iter_mut() {
                    s = s
                        .wrapping_mul(6364136223846793005)
                        .wrapping_add(1442695040888963407);
                    *px = (s >> 62) as u8;
                }
            }
        }
        for (r, &v) in c.scratch.iter().enumerate() {
            m.set_r(r, v);
        }
        m.set_cpu(c.cpu);
        let limit = if matches!(
            (c.entry, c.scratch[59] & 63),
            (bios::DRAW_CHAR | bios::DRAW_CHAR_DC, 1) | (bios::PROMPT | bios::CLEAR_SCREEN, 63)
        ) {
            32_000_000
        } else {
            c.limit
        };
        let result = match c.stop {
            Some(stop) => m.run(c.entry, stop, limit),
            None => m.call(c.entry, limit),
        };
        let cpu = m.cpu();
        let out = {
            let b = m.bus.borrow();
            Out {
                result,
                code_reads: b.code_reads,
                cpu,
                scratch: std::array::from_fn(|r| m.r(r)),
                latch: PORTS.map(|p| b.latch[p]),
                ports: b.ports.clone(),
                reads: b.reads.clone(),
                writes: b.writes.clone(),
                vram: b.vram.clone(),
            }
        };
        self.m = m;
        out
    }
}

fn first<T: PartialEq + std::fmt::Debug>(what: &str, a: &[T], b: &[T]) -> Option<String> {
    if a.len() != b.len() {
        return Some(format!("{what}: {} vs {} entries", a.len(), b.len()));
    }
    a.iter()
        .zip(b)
        .position(|(x, y)| x != y)
        .map(|i| format!("{what}[{i}]: {:?} vs {:?}", a[i], b[i]))
}

fn ports_diff(a: &[PortAccess], b: &[PortAccess]) -> Option<String> {
    let i = a.iter().zip(b).position(|(x, y)| x != y);
    let i = i.or_else(|| (a.len() != b.len()).then(|| a.len().min(b.len())))?;
    let at = |p: &[PortAccess]| machine::port_text(p.get(i..(i + 1).min(p.len())).unwrap_or(&[]));
    Some(format!("ports[{i}]: {} vs {}", at(a), at(b)))
}

fn head(a: &Out, b: &Out) -> Option<String> {
    if a.result != b.result {
        return Some(format!("result {:?} vs {:?}", a.result, b.result));
    }
    if a.cpu != b.cpu {
        return Some(format!("cpu {:?} vs {:?}", a.cpu, b.cpu));
    }
    if let Some(r) = (0..64).find(|&r| a.scratch[r] != b.scratch[r]) {
        return Some(format!("r{r} {:02X} vs {:02X}", a.scratch[r], b.scratch[r]));
    }
    if a.latch != b.latch {
        return Some(format!("latches {:02X?} vs {:02X?}", a.latch, b.latch));
    }
    None
}

fn exact(a: &Out, b: &Out) -> Option<String> {
    head(a, b)
        .or_else(|| ports_diff(&a.ports, &b.ports))
        .or_else(|| first("reads", &a.reads, &b.reads))
        .or_else(|| first("writes", &a.writes, &b.writes))
        .or_else(|| vram_diff(a, b, &|_, _| false))
}

fn vram_diff(a: &Out, b: &Out, masked: &dyn Fn(u8, u8) -> bool) -> Option<String> {
    for y in 0..64u8 {
        for x in 0..128u8 {
            let (p, q) = (
                a.vram[usize::from(y)][usize::from(x)],
                b.vram[usize::from(y)][usize::from(x)],
            );
            if p != q && !masked(x, y) {
                return Some(format!("vram ({x},{y}) {p} vs {q}"));
            }
        }
    }
    None
}

struct Draw {
    glyph: usize,
    rows: usize,
    full: bool,
    writes: Vec<Vec<usize>>,
    window: (u64, u64),
}

fn draws(o: &Out) -> Vec<Draw> {
    let mut groups: Vec<Vec<usize>> = Vec::new();
    let mut prev: Option<u16> = None;
    for (i, &(_, addr)) in o.reads.iter().enumerate() {
        if !in_font(addr) {
            prev = None;
            continue;
        }
        let off = usize::from(addr - bios::FONT);
        let cont = prev.is_some_and(|p| p.wrapping_add(1) == addr) && off % 5 != 0;
        match groups.last_mut() {
            Some(g) if cont => g.push(i),
            _ => groups.push(vec![i]),
        }
        prev = Some(addr);
    }
    let mut out = Vec::new();
    for g in groups {
        let off = usize::from(o.reads[g[0]].1 - bios::FONT);
        let mut rows: Vec<Vec<usize>> = Vec::new();
        for (k, &ri) in g.iter().enumerate() {
            let t = o.reads[ri].0;
            let tn = o.reads.get(ri + 1).map_or(u64::MAX, |r| r.0);
            let cap = if k + 1 == g.len() && k > 0 {
                rows[0].len()
            } else {
                8
            };
            let w: Vec<usize> = o
                .writes
                .iter()
                .enumerate()
                .filter(|(_, w)| w.0 >= t && w.0 < tn)
                .map(|(i, _)| i)
                .take(cap)
                .collect();
            rows.push(w);
        }
        let t0 = o.reads[g[0]].0;
        let last = rows.iter().flatten().max().map_or(t0, |&i| o.writes[i].0);
        let t1 = o
            .ports
            .iter()
            .map(|p| p.0)
            .find(|&t| t > last)
            .unwrap_or(last);
        out.push(Draw {
            glyph: off / 5,
            rows: g.len(),
            full: off % 5 == 0 && g.len() == 5 && rows.iter().all(|r| r.len() == 5),
            writes: rows,
            window: (t0, t1),
        });
    }
    out
}

#[derive(Default)]
struct Glyphs {
    draws: u64,
    pixels: u64,
    differing: u64,
    lit_unequal: u64,
    palette_unequal: u64,
}

fn palette_glyph(g: usize) -> bool {
    (0x10..=0x1D).contains(&g) && g != 0x15
}

fn shifted<T: std::fmt::Debug>(
    what: &str,
    a: &[T],
    b: &[T],
    time: impl Fn(&T) -> u64,
    same: impl Fn(&T, &T, bool) -> bool,
    relaxed: impl Fn(u64, u64) -> bool,
) -> Result<Option<(u64, i64)>, String> {
    if a.len() != b.len() {
        return Err(format!("{what}: {} vs {} entries", a.len(), b.len()));
    }
    let mut delta = 0i64;
    let mut end = None;
    for (i, (p, q)) in a.iter().zip(b).enumerate() {
        let (tp, tq) = (time(p), time(q));
        let r = relaxed(tp, tq);
        let d = tq as i64 - tp as i64;
        if !same(p, q, r) || (!r && d != delta) || d % 2 != 0 {
            return Err(format!("{what}[{i}]: {p:?} vs {q:?}"));
        }
        delta = d;
        end = Some((tp, d));
    }
    Ok(end)
}

fn masked(a: &Out, b: &Out, st: &mut Glyphs) -> Option<String> {
    if a.cpu != b.cpu || a.scratch != b.scratch || a.latch != b.latch {
        return head(a, b);
    }
    let (da, db) = (draws(a), draws(b));
    if da.len() != db.len() {
        return Some(format!("glyph draws {} vs {}", da.len(), db.len()));
    }
    let inside = |ds: &[Draw], t: u64| ds.iter().any(|d| d.window.0 <= t && t <= d.window.1);
    let relaxed = |tp: u64, tq: u64| inside(&da, tp) || inside(&db, tq);
    let mut glyph_write = vec![false; a.writes.len().max(b.writes.len())];
    for d in da.iter().chain(&db) {
        for &i in d.writes.iter().flatten() {
            if let Some(g) = glyph_write.get_mut(i) {
                *g = true;
            }
        }
    }
    let streams = [
        shifted(
            "ports",
            &a.ports,
            &b.ports,
            |p| p.0,
            |p, q, r| p.1 == q.1 && p.2 == q.2 && (p.3 == q.3 || (r && p.2 == 1)),
            relaxed,
        ),
        shifted(
            "reads",
            &a.reads,
            &b.reads,
            |p| p.0,
            |p, q, _| p.1 == q.1,
            relaxed,
        ),
        shifted(
            "writes",
            &a.writes,
            &b.writes,
            |p| p.0,
            |p, q, _| p.1 == q.1 && p.2 == q.2,
            relaxed,
        ),
    ];
    let mut last_delta = (0u64, 0i64);
    for s in streams {
        match s {
            Err(e) => return Some(e),
            Ok(Some(e)) if e.0 >= last_delta.0 => last_delta = e,
            Ok(_) => {}
        }
    }
    let total = match (&a.result, &b.result) {
        (Ok(x), Ok(y)) => *y as i64 - *x as i64,
        (x, y) if x == y => last_delta.1,
        _ => return Some(format!("result {:?} vs {:?}", a.result, b.result)),
    };
    if total != last_delta.1 {
        return Some(format!(
            "result {:?} vs {:?} (font-caused shift {})",
            a.result, b.result, last_delta.1
        ));
    }
    for (i, (p, q)) in a.writes.iter().zip(&b.writes).enumerate() {
        if !glyph_write[i] && p.3 != q.3 {
            return Some(format!("writes[{i}]: {p:?} vs {q:?}"));
        }
    }
    let mut last: BTreeMap<(u8, u8), bool> = BTreeMap::new();
    for (i, (p, q)) in a.writes.iter().zip(&b.writes).enumerate() {
        last.insert((p.1, p.2), glyph_write[i]);
        st.pixels += u64::from(glyph_write[i]);
        st.differing += u64::from(glyph_write[i] && p.3 != q.3);
    }
    for (x, y) in &da.iter().zip(&db).collect::<Vec<_>>() {
        if x.glyph != y.glyph || x.rows != y.rows {
            return Some(format!(
                "glyph draw {:#04x}x{} vs {:#04x}x{}",
                x.glyph, x.rows, y.glyph, y.rows
            ));
        }
        st.draws += 1;
        let colours = |d: &Draw, o: &Out| {
            let mut h = [0u32; 4];
            for &i in d.writes.iter().flatten() {
                h[usize::from(o.writes[i].3 & 3)] += 1;
            }
            h
        };
        if colours(x, a) != colours(y, b) {
            st.lit_unequal += 1;
            if x.full {
                return Some(format!(
                    "glyph {:#04x}: colour counts {:?} vs {:?}",
                    x.glyph,
                    colours(x, a),
                    colours(y, b)
                ));
            }
        }
        let cols = |d: &Draw, o: &Out| {
            d.writes
                .iter()
                .map(|r| {
                    (
                        r.get(3).map(|&i| o.writes[i].3),
                        r.get(4).map(|&i| o.writes[i].3),
                    )
                })
                .collect::<Vec<_>>()
        };
        if cols(x, a) != cols(y, b) {
            st.palette_unequal += 1;
            if x.full && palette_glyph(x.glyph) {
                return Some(format!(
                    "palette glyph {:#04x}: columns 3-4 differ",
                    x.glyph
                ));
            }
        }
    }
    vram_diff(a, b, &|x, y| last.get(&(x, y)).copied().unwrap_or(false))
}

fn calls(rng: &mut Rng) -> Vec<Case> {
    let mut v = Vec::new();
    for sp in 0..=255u8 {
        let mut c = Case::new(rng, "push_k", format!("sp {sp:#04x}"), bios::PUSH_K, 10_000);
        c.scratch[59] = sp;
        v.push(c);
        let mut c = Case::new(rng, "pop_k", format!("sp {sp:#04x}"), bios::POP_K, 10_000);
        c.scratch[59] = sp;
        v.push(c);
    }
    let mut counts: Vec<u8> = (0..=16).collect();
    counts.extend([0x7F, 0x80, 0xFE, 0xFF]);
    counts.extend((0..8).map(|_| rng.byte()));
    for n in counts {
        let mut c = Case::new(rng, "delay", format!("r5 {n:#04x}"), bios::DELAY, 2_000_000);
        c.scratch[5] = n;
        v.push(c);
    }
    for n in 0..=9u8 {
        for k in 0..if n == 0 { 2 } else { 12 } {
            let limit = if n == 0 { 20_000_000 } else { 400_000 };
            let mut c = Case::new(rng, "blit", format!("n {n} #{k}"), bios::BLIT, limit);
            c.scratch[4] = n;
            c.scratch[3] = rng.byte();
            c.scratch[1] = rng.pick_or(&[0x04, 0x20, 0x7E, 0x7F, 0x80, 0x83]);
            c.scratch[2] = rng.pick_or(&[0x00, 0x10, 0x3B, 0x3F, 0x40]);
            if k % 2 == 0 {
                c.scratch[0] = rng.below(bios::GLYPHS as u64) as u8;
                c.cpu.dc0 = bios::FONT + 5 * u16::from(c.scratch[0]);
            } else {
                c.scratch[0] = rng.byte() & 0x3F;
                c.cpu.dc0 = 0x0800 + rng.below(0x700) as u16;
                let at = c.cpu.dc0;
                c.table(rng, at, 16);
            }
            v.push(c);
        }
    }
    for code in 0..=255u8 {
        for k in 0..2 {
            let mut c = Case::new(
                rng,
                "draw_char",
                format!("r0 {code:#04x} #{k}"),
                bios::DRAW_CHAR,
                400_000,
            );
            c.scratch[0] = code;
            c.scratch[1] = rng.pick_or(&[0x04, 0x20, 0x50, 0x7E]);
            c.scratch[2] = rng.pick_or(&[0x00, 0x10, 0x3B]);
            c.scratch[4] = rng.pick_or(&[5, 1, 0]);
            c.table(rng, 0x0800, 0x60);
            v.push(c);
        }
        let mut c = Case::new(
            rng,
            "draw_char_dc",
            format!("r0 {code:#04x}"),
            bios::DRAW_CHAR_DC,
            400_000,
        );
        c.scratch[0] = code;
        c.scratch[1] = rng.byte();
        c.scratch[2] = rng.byte();
        c.cpu.dc0 = 0x0800 + rng.below(0x600) as u16;
        let at = c.cpu.dc0;
        c.table(rng, at, 5 * 64 + 8);
        v.push(c);
    }
    let objects: [(u8, usize); 5] = [(0x15, 32), (0x30, 17), (0x31, 20), (0x32, 24), (0x33, 26)];
    for (g, slot) in objects {
        for colour in 0..4u8 {
            for (dx, dy) in [(0u8, 0u8), (1, 0), (0, 1), (3, 2), (0xFF, 0)] {
                for entry in [bios::DRAW_CHAR, bios::DRAW_CHAR_DC] {
                    let mut c = Case::new(
                        rng,
                        "draw_char_object",
                        format!(
                            "{entry:#06x} code {:#04x} move {dx},{dy}",
                            (colour << 6) | g
                        ),
                        entry,
                        400_000,
                    );
                    c.scratch[0] = (colour << 6) | g;
                    for r in &mut c.scratch[16..34] {
                        *r = rng.byte() & 0x3F;
                    }
                    c.scratch[16] = rng.below(bios::GLYPHS as u64) as u8;
                    c.scratch[19] = rng.below(bios::GLYPHS as u64) as u8;
                    c.scratch[1] = c.scratch[slot].wrapping_add(dx);
                    c.scratch[2] = c.scratch[slot + 1].wrapping_add(dy);
                    c.scratch[4] = rng.pick(&[5, 3, 1]);
                    if entry == bios::DRAW_CHAR_DC {
                        c.cpu.dc0 = bios::FONT;
                    }
                    v.push(c);
                }
            }
        }
    }
    for n in 0..=8u8 {
        for (dx, dy) in [(0u8, 0u8), (1, 0), (0, 1), (2, 3), (0x80, 0)] {
            for k in 0..3 {
                let mut c = Case::new(
                    rng,
                    "move_object",
                    format!("n {n} move {dx},{dy} #{k}"),
                    bios::MOVE_OBJECT,
                    400_000,
                );
                let slot = rng.pick(&[16u8, 17, 20, 24, 26, 32, 40]);
                c.cpu.is = slot;
                c.scratch[usize::from(slot)] = rng.byte() & 0x7F;
                c.scratch[usize::from(slot) + 1] = rng.byte() & 0x3F;
                c.scratch[1] = c.scratch[usize::from(slot)].wrapping_add(dx);
                c.scratch[2] = c.scratch[usize::from(slot) + 1].wrapping_add(dy);
                c.scratch[4] = n;
                v.push(c);
            }
        }
    }
    for r3 in 0..=255u8 {
        for r31 in [0u8, 1] {
            let mut c = Case::new(
                rng,
                "clear_screen",
                format!("r3 {r3:#04x} r31 {r31}"),
                bios::CLEAR_SCREEN,
                4_000_000,
            );
            c.scratch[3] = r3;
            c.scratch[31] = r31;
            v.push(c);
        }
    }
    for k in 0..48 {
        let mut c = Case::new(
            rng,
            "clear_screen",
            format!("random #{k}"),
            bios::CLEAR_SCREEN,
            4_000_000,
        );
        c.scratch[3] = rng.byte();
        c.scratch[31] = rng.pick_or(&[2, 3, 0x80, 0xFC, 0x7F]);
        v.push(c);
    }
    for code in 0..64u8 {
        for k in 0..2 {
            let mut c = Case::new(
                rng,
                "prompt",
                format!("r0 {code:#04x} #{k}"),
                bios::PROMPT,
                9_000_000,
            );
            c.scratch[0] = code | (rng.byte() & 0xC0);
            c.latch[0] &= 0xC0;
            c.script = press_script(rng, code as u64 * 2 + k);
            v.push(c);
        }
    }
    for k in 0..48u64 {
        let mut c = Case::new(
            rng,
            "select_menu",
            format!("script #{k}"),
            bios::SELECT_MENU,
            40_000_000,
        );
        c.latch[0] &= 0xC0;
        let mut t = 0;
        for _ in 0..rng.below(4) {
            let b = rng.pick(&[0x01u8, 0x02, 0x04, 0x03, 0x06]);
            t += 200_000 + rng.below(1_800_000);
            let d = rng.pick(&[1_000, 60_000, 400_000, 1_500_000]);
            c.script.push((t, t + d, 0, b));
            t += d;
        }
        t += 200_000 + rng.below(1_800_000);
        c.script
            .push((t, t + rng.pick(&[1_000, 400_000, 2_000_000]), 0, 0x08));
        if k % 4 == 0 {
            c.script.push((0, 40_000_000, 1, rng.byte()));
            c.script.push((0, 40_000_000, 4, rng.byte()));
        }
        c.scratch[37] = rng.pick_or(&[0, 0x20]);
        c.scratch[28] = rng.byte();
        c.scratch[57] = rng.byte();
        v.push(c);
    }
    for value in 0..=255u8 {
        for (entry, reg, routine) in [
            (bios::SCORE_LEFT, 22, "score_left"),
            (bios::SCORE_RIGHT, 23, "score_right"),
        ] {
            let mut c = Case::new(rng, routine, format!("r{reg} {value:#04x}"), entry, 400_000);
            c.scratch[reg] = value;
            v.push(c);
        }
    }
    for k in 0..64 {
        let mut c = Case::new(rng, "draw_timer", format!("#{k}"), 0x0271, 400_000);
        c.scratch[57] = if k < 32 {
            rng.byte() % 0x10
        } else {
            rng.byte()
        };
        c.scratch[58] = if k < 32 {
            ((rng.byte() % 6) << 4) | (rng.byte() % 10)
        } else {
            rng.byte()
        };
        v.push(c);
    }
    v.extend(stack_sweep(rng));
    for k in 0..32 {
        let mut c = Case::new(rng, "reset_handoff", format!("#{k}"), bios::RESET, 100_000);
        c.stop = Some(bios::CART_START);
        c.cart.push((0x0800, 0x55));
        c.cart.push((0x0801, rng.byte()));
        v.push(c);
    }
    for glyph in 0..=255u8 {
        for (size, base, colour) in [
            (5, bios::FONT, 0x40),
            (2, bios::FONT, 0x80),
            (7, bios::FONT + 8, 0xC0),
            (4, 0x0A00, 0xC0),
        ] {
            let mut c = Case::new(
                rng,
                "blit_selectors",
                format!("{glyph:#04x} {size} {base:#06x}"),
                bios::BLIT,
                100_000,
            );
            c.scratch[0] = glyph;
            c.scratch[3] = colour;
            c.scratch[4] = size;
            c.cpu.dc0 = base;
            if base >= 0x800 {
                c.table(rng, base - 256, 512);
            }
            v.push(c);
        }
    }
    for slot in [16, 19] {
        for glyph in (0..bios::GLYPHS as u8).chain([0x2b, 0x33, 0x8c, 0x8d, 0x96, 0xff]) {
            let mut c = Case::new(
                rng,
                "clear_objects",
                format!("r{slot} {glyph:#04x}"),
                bios::CLEAR_SCREEN,
                4_000_000,
            );
            c.scratch[59] = 0x28;
            c.scratch[3] = if slot == 16 { 0x70 } else { 0xb1 };
            c.scratch[slot] = glyph;
            c.scratch[31] = glyph & 1;
            v.push(c);
        }
    }
    v
}

fn stack_sweep(rng: &mut Rng) -> Vec<Case> {
    let mut v = Vec::new();
    let mut sps: Vec<u8> = (0..64).collect();
    sps.extend([0x40, 0x7E, 0x80, 0xBF, 0xC0, 0xFF]);
    for sp in sps {
        let mut add = |routine: &'static str, entry: u16, limit: u64, set: &dyn Fn(&mut Case)| {
            let mut c = Case::new(rng, routine, format!("sweep sp {sp:#04x}"), entry, limit);
            c.scratch = [0xEE; 64];
            c.cpu = Cpu {
                is: 0o12,
                dc0: bios::FONT,
                ..Cpu::default()
            };
            c.latch = [0; 4];
            c.scratch[59] = sp;
            set(&mut c);
            v.push(c);
        };
        add("push_k", bios::PUSH_K, 10_000, &|c| {
            c.scratch[12] = 0x12;
            c.scratch[13] = 0x34;
        });
        add("pop_k", bios::POP_K, 10_000, &|_| {});
        add("delay", bios::DELAY, 100_000, &|c| c.scratch[5] = 3);
        add("blit", bios::BLIT, 100_000, &|c| {
            c.scratch[0] = 0x08;
            c.scratch[1] = 0x30;
            c.scratch[2] = 0x10;
            c.scratch[3] = 0x80;
            c.scratch[4] = 5;
        });
        for code in [0x48u8, 0x95, 0xB0, 0x31, 0x32, 0x33] {
            add("draw_char", bios::DRAW_CHAR, 400_000, &|c| {
                c.scratch[0] = code;
                c.scratch[1] = 0x30;
                c.scratch[2] = 0x10;
                c.scratch[4] = 5;
                for (r, v) in c.scratch.iter_mut().enumerate().take(34).skip(16) {
                    *v = 0x08 + r as u8;
                }
            });
        }
        add("draw_char_dc", bios::DRAW_CHAR_DC, 400_000, &|c| {
            c.scratch[0] = 0x45;
            c.scratch[1] = 0x30;
            c.scratch[2] = 0x10;
        });
        add("move_object", bios::MOVE_OBJECT, 400_000, &|c| {
            c.cpu.is = 0o21;
            c.scratch[17] = 0x20;
            c.scratch[18] = 0x10;
            c.scratch[1] = 0x22;
            c.scratch[2] = 0x10;
            c.scratch[4] = 4;
        });
        add("clear_screen", bios::CLEAR_SCREEN, 4_000_000, &|c| {
            c.scratch[3] = 0xD6;
            c.scratch[31] = 0;
        });
        add("score_left", bios::SCORE_LEFT, 400_000, &|c| {
            c.scratch[22] = 0x19
        });
        add("draw_timer", 0x0271, 400_000, &|c| {
            c.scratch[57] = 0x02;
            c.scratch[58] = 0x45;
        });
        add("prompt", bios::PROMPT, 3_000_000, &|c| {
            c.scratch[0] = 0x8E;
            c.script = vec![(100_000, 1_000_000, 0, 0x02)];
        });
        add("select_menu", bios::SELECT_MENU, 20_000_000, &|c| {
            c.script = vec![(100_000, 2_000_000, 0, 0x08)];
            c.scratch[37] = 0;
        });
    }
    v
}

fn press_script(rng: &mut Rng, k: u64) -> Vec<(u64, u64, u8, u8)> {
    let b = rng.pick(&[0x01u8, 0x02, 0x04, 0x08, 0x05, 0x0F]);
    let mut v = match k % 4 {
        0 => vec![(0, 3_000_000, 0, b)],
        1 => {
            let t = 10_000 + rng.below(40_000);
            vec![(t, t + 2_000_000, 0, b)]
        }
        2 => {
            let t = 14_000 + rng.below(4_000);
            vec![
                (t, t + rng.pick(&[36, 72, 500, 5_000]), 0, b),
                (t + 60_000, t + 3_000_000, 0, b),
            ]
        }
        _ => {
            let t = rng.below(1_000_000);
            vec![
                (t, t + 1_500_000, 0, b),
                (t + 300_000, t + 1_000_000, 0, rng.pick(&[1, 2, 4, 8])),
            ]
        }
    };
    let t = 4_000_000 + rng.below(500_000);
    v.push((t, t + 1_000_000, 0, rng.pick(&[1, 2, 4, 8])));
    v
}

fn domain(c: &Case, reference: &Out) -> &'static str {
    if reference.code_reads != 0 {
        return "code-as-pixels";
    }
    if c.name.starts_with("sweep") {
        return "sp-sweep";
    }
    if !(0x10..0x3B).contains(&c.scratch[59]) {
        return "sp-over-work-regs";
    }
    "cart"
}

#[derive(Default)]
struct Tally {
    vectors: u64,
    timing: u64,
    state: u64,
    limits: u64,
    corrupt: u64,
    exact: u64,
    masked: u64,
    glyphs: Glyphs,
    shown: Vec<String>,
    stacks: Vec<u8>,
}

fn check_art(ours: &[u8], theirs: &[u8]) {
    for g in 0..bios::GLYPHS {
        let at = usize::from(bios::FONT) + 5 * g;
        let (a, b) = (&ours[at..at + 5], &theirs[at..at + 5]);
        let lit = |r: &[u8]| r.iter().map(|x| (x & 0xf8).count_ones()).sum::<u32>();
        assert!(lit(a) == lit(b), "glyph {g} timing");
        if palette_glyph(g) {
            assert!(
                a.iter().zip(b).all(|(x, y)| (x ^ y) & 0x18 == 0),
                "palette {g}"
            );
        }
    }
}

/// The F8 clocks in bios.s: 96 setup and return, 150 per row, 246 per
/// pixel including the blank path. A taken BM skips CLR and saves two.
fn check_blit(c: &Case, o: &Out, image: &[u8]) {
    let [g, x, y, colour, size, ..] = c.scratch;
    let n = usize::from(size);
    let offset = |k| i16::from(g.wrapping_mul(k) as i8);
    let base = c.cpu.dc0.wrapping_add_signed(offset(2) + offset(3));
    assert_eq!(o.reads.len(), n);
    assert_eq!(o.writes.len(), n * n);
    let mut clocks = 96 + 150 * n + 246 * n * n;
    let mut tail = 0;
    for row in 0..n {
        let addr = base.wrapping_add(row as u16);
        assert_eq!(o.reads[row].1, addr);
        tail = image
            .get(usize::from(addr))
            .copied()
            .or_else(|| c.cart.iter().find(|p| p.0 == addr).map(|p| p.1))
            .unwrap_or(0xff);
        for col in 0..n {
            let bit = tail >> 7;
            clocks -= 2 * usize::from(bit);
            let (_, px, py, ink) = o.writes[row * n + col];
            assert_eq!(px, x.wrapping_sub(4).wrapping_add(col as u8) & 127);
            assert_eq!(py, y.wrapping_add(row as u8) & 63);
            assert!(ink == bit * (colour >> 6), "pixel output for {}", c.name);
            tail <<= 1;
        }
    }
    assert!(o.result == Ok(clocks as u64), "BLIT timing for {}", c.name);
    assert!(o.scratch[7] == tail, "BLIT row residue for {}", c.name);
    assert_eq!(o.cpu.dc0, base.wrapping_add(u16::from(size)));
}

#[test]
fn blit_formula_on_synthetic_bitmaps() {
    let mut rng = Rng(0x25a2_391f_bbb1_ef90);
    let mut machine = Runner::new(bios::IMAGE);
    for size in 1..=9 {
        for _ in 0..16 {
            let mut c = Case::new(
                &mut rng,
                "random",
                format!("size {size}"),
                bios::BLIT,
                100_000,
            );
            c.scratch[4] = size;
            c.cpu.dc0 = 0x2000;
            c.table(&mut rng, 0x1f00, 512);
            check_blit(&c, &machine.run(&c), bios::IMAGE);
        }
    }
}

#[test]
fn every_routine_matches_the_supplied_bios() {
    let Some(theirs) = oracle() else {
        eprintln!("{ORACLE} unset: the differential needs a BIOS image to compare with; skipped");
        return;
    };
    let ours = bios::IMAGE.to_vec();

    check_art(&ours, &theirs);
    let mut rng = Rng(0x5EED_C4A7_F00D_0001);
    let cases = calls(&mut rng);
    let only = std::env::var("RELIFT_CHANNELF_DIFF_ONLY").unwrap_or_default();
    let show: usize = std::env::var("RELIFT_CHANNELF_DIFF_SHOW")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(2);
    let (mut o, mut s, mut w) = (
        Runner::new(&theirs),
        Runner::new(&theirs),
        Runner::new(&ours),
    );
    s.common = true;
    let mut tally: BTreeMap<(&str, &str), Tally> = BTreeMap::new();
    let mut selectors = [0usize; 5];
    for c in cases
        .iter()
        .filter(|c| only.is_empty() || only.split(',').any(|o| o == c.routine))
    {
        let (a, b, d) = (o.run(c), s.run(c), w.run(c));
        let t = tally.entry((c.routine, domain(c, &a))).or_default();
        t.vectors += 1;
        let tag = format!(
            "{} (r59 {:02X} p0 {:02X})",
            c.name, c.scratch[59], c.latch[0]
        );
        for output in [&a, &b, &d] {
            if let Err(reason) = &output.result {
                assert!(
                    reason.starts_with("clock limit") || reason.starts_with("corrupt return"),
                    "{tag}: {reason}"
                );
            }
        }
        assert_eq!(b.code_reads, d.code_reads);
        if a.code_reads != 0 {
            assert_eq!(a.code_reads, d.code_reads);
            assert!(a.cpu == d.cpu, "{tag}: register mismatch");
            assert!(
                a.scratch
                    .iter()
                    .zip(&d.scratch)
                    .enumerate()
                    .all(|(i, (x, y))| x == y || (i == 7 && c.entry == bios::BLIT)),
                "{tag}: scratchpad mismatch"
            );
            assert!(
                a.reads.iter().map(|p| p.1).eq(d.reads.iter().map(|p| p.1)),
                "{tag}: data address mismatch"
            );
        }
        let e = exact(&b, &d);
        t.timing += u64::from(a.result != d.result);
        t.state += u64::from(a.cpu != d.cpu || a.scratch != d.scratch);
        t.limits += u64::from(
            a.result
                .as_ref()
                .is_err_and(|s| s.starts_with("clock limit")),
        );
        t.corrupt += u64::from(
            a.result
                .as_ref()
                .is_err_and(|s| s.starts_with("corrupt return")),
        );
        let selector = c.routine == "blit_selectors";
        if selector {
            check_blit(c, &a, &theirs);
            check_blit(c, &d, &ours);
            if c.scratch[4] == 5 {
                selectors[0] += 1;
                if a.code_reads > 0 {
                    selectors[1] += 1;
                    selectors[2] += usize::from(a.ports != d.ports);
                    selectors[3] += usize::from(a.result != d.result);
                    selectors[4] += usize::from(exact(&a, &d).is_some());
                }
            }
        }
        let m = if selector && a.code_reads == 0 && a.reads.iter().any(|r| in_font(r.1)) {
            let mut scratch = a.scratch;
            scratch[7] = d.scratch[7];
            assert!(a.cpu == d.cpu && scratch == d.scratch);
            if c.scratch[4] == 5
                && a.reads[0].1 >= bios::FONT
                && (a.reads[0].1 - bios::FONT).is_multiple_of(5)
            {
                assert!(a.result == d.result && a.scratch == d.scratch);
            }
            None
        } else {
            masked(&a, &d, &mut t.glyphs)
        };
        if (e.is_some() || m.is_some()) && !t.stacks.contains(&c.scratch[59]) {
            t.stacks.push(c.scratch[59]);
        }
        t.exact += u64::from(e.is_some());
        t.masked += u64::from(m.is_some());
        for (k, x) in [("exact", e), ("masked", m)] {
            if let Some(x) = x
                && a.code_reads == 0
                && t.shown.len() < show
            {
                t.shown.push(format!("{k} {tag}: {x}"));
            }
        }
    }
    if selectors[0] != 0 {
        println!(
            "5x5 selectors / code reads / port differences / timing differences / any differences: {selectors:?}"
        );
        assert_eq!(selectors, [256, 129, 32, 24, 36]);
    }
    assert!(!tally.is_empty(), "no routines selected");
    for (routine, _) in tally.keys() {
        let expected = match *routine {
            "blit_selectors" => (379, 102),
            "clear_objects" => (12, 6),
            "clear_screen" => (9, 6),
            "draw_char" => (63, 15),
            "draw_char_dc" => (20, 4),
            "prompt" => (15, 10),
            "select_menu" => (8, 0),
            _ => (0, 0),
        };
        let observed = tally
            .get(&(routine, "code-as-pixels"))
            .map_or((0, 0), |t| (t.vectors, t.masked));
        assert_eq!(
            observed, expected,
            "{routine} code-as-pixel cases and differences"
        );
    }
    if only.is_empty() {
        let mut counts = (0, 0);
        for ((_, domain), t) in &tally {
            if *domain == "code-as-pixels" {
                counts.0 += t.vectors;
                counts.1 += t.masked;
            }
        }
        assert_eq!(counts, (506, 143));
    }
    let mut failed = false;
    println!(
        "routine vectors exact-diffs masked-diffs glyph-draws glyph-pixels pixels-differing lit-unequal palette-unequal"
    );
    for ((r, dom), t) in &tally {
        println!(
            "{r} {dom} {} {} {} {} {} {} {} {}",
            t.vectors,
            t.exact,
            t.masked,
            t.glyphs.draws,
            t.glyphs.pixels,
            t.glyphs.differing,
            t.glyphs.lit_unequal,
            t.glyphs.palette_unequal
        );
        if !t.stacks.is_empty() {
            let mut st = t.stacks.clone();
            st.sort_unstable();
            println!("  r59 at entry of differing vectors: {st:02X?}");
        }
        for e in &t.shown {
            println!("  {e}");
        }
        println!(
            "summary {r} {dom} timing={} state={} limits={} corrupt={}",
            t.timing, t.state, t.limits, t.corrupt
        );
        failed |= t.exact > 0 || (*dom != "code-as-pixels" && t.masked > 0);
    }
    println!("pending: the no-cartridge path (built-in games) is not compared");
    let _ = RETURN;
    assert!(!failed, "differences above");
}
