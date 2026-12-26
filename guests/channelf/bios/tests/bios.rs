//! The image is what `bios.s` assembles to, and every routine a cartridge
//! calls gives the results, port timing and clock counts of relift's
//! behavioural specification of the console BIOS. The vectors here are our
//! own, computed from the specification's formulas (no measured data and no
//! ROM), and each one runs our image through relift's F8 lifter and the IR
//! interpreter.

mod machine;

use machine::{Cpu, Machine, RETURN};
use relift_channelf_bios as bios;

fn machine() -> Machine {
    let m = Machine::new(bios::IMAGE);
    m.set_r(59, 0x28);
    m
}

fn lit(g: usize) -> u64 {
    u64::from(bios::lit(g, 5).unwrap())
}

#[test]
fn image_is_bios_s_reassembled() {
    let src = include_str!("../bios.s");
    let image = relift_cpu_f8_asm::assemble(src).unwrap();
    let flat = image.flat(bios::BASE, 2048, 0xFF).unwrap();
    assert_eq!(flat.as_slice(), bios::IMAGE.as_slice());
}

#[test]
fn glyphs_fit_their_cells() {
    assert_eq!(bios::lit(0x15, 2), bios::lit(0x15, 5));
    for g in 0..bios::GLYPHS {
        let rows = bios::glyph(g).unwrap();
        let low = if g == 0x10 { 7 } else { 0 };
        assert!(rows.iter().all(|r| r & 7 == low), "glyph {g:#04x}");
    }
    assert_eq!(bios::glyph(bios::GLYPHS), None);
}

#[test]
fn palette_glyphs_give_the_specified_rows() {
    let table: [(usize, [u8; 5]); 13] = [
        (0x10, [3, 3, 3, 3, 3]),
        (0x11, [0, 0, 0, 0, 0]),
        (0x12, [0, 0, 3, 0, 0]),
        (0x13, [2, 2, 2, 2, 2]),
        (0x14, [0, 0, 0, 0, 0]),
        (0x16, [1, 1, 1, 1, 1]),
        (0x17, [0, 0, 0, 0, 0]),
        (0x18, [2, 2, 0, 0, 0]),
        (0x19, [1, 2, 0, 0, 0]),
        (0x1A, [0, 3, 0, 0, 0]),
        (0x1B, [0, 0, 0, 3, 0]),
        (0x1C, [0, 0, 0, 2, 1]),
        (0x1D, [0, 0, 0, 2, 2]),
    ];
    for (g, want) in table {
        let rows = bios::glyph(g).unwrap();
        let got = rows.map(|r| ((r >> 3) & 2) | ((r >> 3) & 1));
        assert_eq!(got, want, "glyph {g:#04x}");
    }
}

#[test]
fn reset_hands_over_to_a_cartridge() {
    let mut m = machine();
    for r in 0..64 {
        m.set_r(r, 0xA5);
    }
    m.bus.borrow_mut().cart.insert(0x0800, 0x55);
    let t = m.run(bios::RESET, bios::CART_START, 10_000).unwrap();
    assert_eq!(t, 2918);
    let c = m.cpu();
    assert_eq!((c.a, c.w, c.is, c.dc0), (0x08, 0x07, 0o73, 0x0801));
    for r in 0..64 {
        assert_eq!(m.r(r), if r == 59 { 0x28 } else { 0 }, "r{r}");
    }
    let b = m.bus.borrow();
    assert_eq!(b.reads, [(2864, 0x0800)]);
    assert!(b.ports.is_empty());
}

#[test]
fn push_k_and_pop_k() {
    for sp in [0x28u8, 0x3E, 0x3F, 0x00, 0x7F, 0xFE] {
        let mut m = machine();
        m.set_r(59, sp);
        m.set_r(12, 0x12);
        m.set_r(13, 0x34);
        m.set_cpu(Cpu {
            is: 0o15,
            ..Cpu::default()
        });
        assert_eq!(m.call(bios::PUSH_K, 1000).unwrap(), 96);
        let s = usize::from(sp & 0x3F);
        assert_eq!(m.r(s), 0x12, "sp {sp:#x}");
        assert_eq!(m.r((s + 1) & 0x3F), 0x34);
        assert_eq!(m.r(59), ((sp & 0x3F) + 2) & 0x3F);
        let c = m.cpu();
        assert_eq!((c.a, c.is, c.w, m.r(7)), (0o15, 0o15, 0x01, 0o15));
        m.set_r(12, 0);
        m.set_r(13, 0);
        assert_eq!(m.call(bios::POP_K, 1000).unwrap(), 100);
        assert_eq!((m.r(12), m.r(13), m.r(59)), (0x12, 0x34, sp & 0x3F));
    }
}

#[test]
fn delay_counts_5132_clocks_per_step() {
    for n in [1u8, 2, 100, 255, 0] {
        let mut m = machine();
        m.set_r(5, n);
        let steps = if n == 0 { 256 } else { u64::from(n) };
        assert_eq!(
            m.call(bios::DELAY, 2_000_000).unwrap(),
            5132 * steps + 6,
            "n {n}"
        );
        let c = m.cpu();
        assert_eq!((m.r(5), m.r(6), c.a, c.w), (0, 0, 0xFF, 0x07));
        assert!(m.bus.borrow().ports.is_empty());
    }
}

#[test]
fn blit_timing_follows_the_formula() {
    for (g, n) in [
        (0x10usize, 1u64),
        (0x0B, 3),
        (0x0D, 5),
        (0x10, 5),
        (0x08, 5),
    ] {
        let mut m = machine();
        let l = u64::from(bios::lit(g, n as usize).unwrap());
        m.set_r(0, g as u8);
        m.set_r(1, 0x30);
        m.set_r(2, 0x08);
        m.set_r(3, 0x80);
        m.set_r(4, n as u8);
        m.set_cpu(Cpu {
            dc0: bios::FONT,
            ..Cpu::default()
        });
        let t = m.call(bios::BLIT, 100_000).unwrap();
        assert_eq!(t, 96 + 150 * n + 246 * n * n - 2 * l, "glyph {g:#x} n {n}");
        let c = m.cpu();
        assert_eq!(c.dc0, bios::FONT + 5 * g as u16 + n as u16);
        assert_eq!((c.a, m.r(5), m.r(6), m.r(8)), (0, 0, 0, 0));
        let b = m.bus.borrow();
        assert_eq!(b.ports[0], (46, true, 0, 0x40));
        assert_eq!(b.ports[1], (114, false, 5, 0xFF));
        assert_eq!(b.ports[2].0, 144);
        assert_eq!(b.ports[3], (178, true, 4, !0x2C));
        assert_eq!(b.writes.len() as u64, n * n);
        assert_eq!(*b.ports.last().unwrap(), (t - 12, true, 0, 0x00));
    }
}

#[test]
fn blit_port_schedule_of_one_lit_pixel() {
    let base = machine();
    let mut m = base.fresh();
    m.set_r(59, 0x28);
    m.set_r(0, 0x10);
    m.set_r(1, 0x30);
    m.set_r(2, 0x08);
    m.set_r(3, 0x80);
    m.set_r(4, 1);
    m.set_cpu(Cpu {
        dc0: bios::FONT,
        ..Cpu::default()
    });
    assert_eq!(m.call(bios::BLIT, 10_000).unwrap(), 96 + 150 + 246 - 2);
    assert_eq!(
        machine::port_text(&m.bus.borrow().ports),
        "46:w0=40 114:r5=FF 144:w5=F7 178:w4=D3 228:w1=7F 258:w0=60 276:w0=50 478:w0=00"
    );
}

#[test]
fn blit_toggles_the_sound_bits_each_row() {
    let mut m = machine();
    m.bus.borrow_mut().latch[5] = 0x40;
    m.set_r(0, 0x0D);
    m.set_r(1, 0x10);
    m.set_r(2, 0x05);
    m.set_r(4, 3);
    m.set_cpu(Cpu {
        dc0: bios::FONT,
        ..Cpu::default()
    });
    m.call(bios::BLIT, 100_000).unwrap();
    let b = m.bus.borrow();
    let rows: Vec<u8> = b
        .ports
        .iter()
        .filter(|p| p.1 && p.2 == 5)
        .map(|p| p.3)
        .collect();
    assert_eq!(rows, [0x80 | !5 & 0x3F, 0x40 | !6 & 0x3F, 0x80 | !7 & 0x3F]);
}

#[test]
fn draw_char_draws_every_glyph_in_time() {
    for g in 0..0x1Eusize {
        if matches!(g, 0x15) {
            continue;
        }
        let mut m = machine();
        let code = 0x40 | g as u8;
        m.set_r(0, code);
        m.set_r(1, 0x20);
        m.set_r(2, 0x10);
        m.set_r(3, 0x77);
        m.set_r(4, 0x66);
        m.set_cpu(Cpu {
            is: 0o12,
            ..Cpu::default()
        });
        let t = m.call(bios::DRAW_CHAR, 100_000).unwrap();
        assert_eq!(t, 7576 - 2 * lit(g), "glyph {g:#x}");
        let c = m.cpu();
        assert_eq!(c.pc1, 0x06B4);
        assert_eq!(c.dc0, bios::FONT + 5 * g as u16 + 5);
        assert_eq!(
            (m.r(0), m.r(1), m.r(3), m.r(4)),
            (g as u8, 0x26, 0x77, 0x66)
        );
        assert_eq!(
            (m.r(52), m.r(53), m.r(54), m.r(7), c.a),
            (0o12, 0x77, 0x66, 0o12, 0o12)
        );
        assert_eq!(
            (m.r(40), m.r(41), m.r(12), m.r(13)),
            (0x0F, 0xF0, 0x0F, 0xF0)
        );
        let b = m.bus.borrow();
        assert_eq!(b.ports[0], (46 + 384, true, 0, 0x40));
        let rows = bios::glyph(g).unwrap();
        for k in 0..5 {
            for j in 0..5 {
                let on = rows[k] & (0x80 >> j) != 0;
                assert_eq!(b.vram[0x10 + k][0x1C + j], if on { 1 } else { 0 });
            }
        }
    }
}

#[test]
fn draw_char_dc_uses_the_callers_table() {
    let mut m = machine();
    let table = [0xF0u8, 0x90, 0x90, 0x90, 0xF0, 0x80, 0xC0, 0xE0, 0xF0, 0xF8];
    for (i, b) in table.iter().enumerate() {
        m.bus.borrow_mut().cart.insert(0x0F00 + i as u16, *b);
    }
    m.set_r(0, 0x81);
    m.set_r(1, 0x20);
    m.set_r(2, 0x10);
    m.set_cpu(Cpu {
        dc0: 0x0F00,
        ..Cpu::default()
    });
    let t = m.call(bios::DRAW_CHAR_DC, 100_000).unwrap();
    assert_eq!(t, 7552 - 2 * 15);
    assert_eq!(m.cpu().dc0, 0x0F0A);
}

fn slots(m: &Machine) {
    for (r, v) in [
        (16, 0x05),
        (17, 0x30),
        (18, 0x20),
        (19, 0x07),
        (20, 0x40),
        (21, 0x28),
        (24, 0x50),
        (25, 0x30),
        (26, 0x60),
        (27, 0x18),
        (32, 0x44),
        (33, 0x22),
    ] {
        m.set_r(r, v);
    }
}

#[test]
fn draw_char_moves_objects() {
    let cases: [(u8, usize, usize, u64, u64, u64, u16); 5] = [
        (0x30, 17, 0x05, 7888, 15006, 15028, 0x06BD),
        (0x31, 20, 0x07, 7912, 15030, 15052, 0x06CB),
        (0x32, 24, 0x14, 7938, 7938 + 7118, 7938 + 7140, 0x06D9),
        (0x33, 26, 0x14, 7962, 7962 + 7118, 7962 + 7140, 0x06E7),
        (0x15, 32, 0x15, 2236, 3738, 3760, 0x069D),
    ];
    for (g, slot, drawn, same, xd, yd, ret) in cases {
        let l = if g == 0x15 { 0 } else { 2 * lit(drawn) };
        for (dx, dy, want) in [(0u8, 0u8, same), (1, 0, xd), (0, 1, yd)] {
            let mut m = machine();
            slots(&m);
            let (ox, oy) = (m.r(slot), m.r(slot + 1));
            m.set_r(0, 0x80 | g);
            m.set_r(1, ox.wrapping_add(dx));
            m.set_r(2, oy.wrapping_add(dy));
            m.set_r(4, 5);
            let t = m.call(bios::DRAW_CHAR, 100_000).unwrap();
            assert_eq!(t, want - l, "code {g:#x} move {dx},{dy}");
            assert_eq!((m.r(42), m.r(43)), ((ret >> 8) as u8, ret as u8));
            assert_eq!((m.r(slot), m.r(slot + 1)), (ox + dx, oy + dy));
            assert_eq!(
                m.r(0),
                if g == 0x30 || g == 0x31 {
                    m.r(if g == 0x30 { 16 } else { 19 })
                } else {
                    drawn as u8
                }
            );
        }
    }
}

#[test]
fn move_object_erases_the_old_cell() {
    for (n, dx, dy, want) in [
        (5u64, 0u8, 0u8, 326u64),
        (5, 3, 0, 448),
        (5, 0, 3, 470),
        (2, 1, 1, 448),
        (1, 0, 1, 470),
    ] {
        let mut m = machine();
        m.set_r(17, 0x20);
        m.set_r(18, 0x10);
        m.set_r(1, 0x20 + dx);
        m.set_r(2, 0x10 + dy);
        m.set_r(4, n as u8);
        m.set_cpu(Cpu {
            is: 0o21,
            dc0: bios::FONT,
            ..Cpu::default()
        });
        let t = m.call(bios::MOVE_OBJECT, 100_000).unwrap();
        let blit = if want == 326 {
            0
        } else {
            96 + 150 * n + 246 * n * n
        };
        assert_eq!(t, want + blit, "n {n} move {dx},{dy}");
        assert_eq!(m.cpu().pc1, 0x0718);
        assert_eq!((m.r(17), m.r(18)), (0x20 + dx, 0x10 + dy));
        assert_eq!(
            m.bus.borrow().writes.len() as u64,
            if want == 326 { 0 } else { n * n }
        );
    }
}

#[test]
fn prompt_waits_for_a_button() {
    for (k, code) in [(0u64, 0x85u8), (3, 0x4A), (10, 0x8E)] {
        let mut m = machine();
        let first = 15394 - 2 * lit(usize::from(code & 0x3F));
        let press = first - 4 + 36 * k;
        m.bus
            .borrow_mut()
            .script
            .push((press, press + 1_000_000, 0, 0x02));
        m.set_r(0, code);
        let t = m.call(bios::PROMPT, 3_000_000).unwrap();
        assert_eq!(
            t,
            1349734 - 2 * lit(usize::from(code & 0x3F)) + 36 * k,
            "k {k}"
        );
        let c = m.cpu();
        assert_eq!((c.pc1, c.dc0, c.w), (0x00C1, 0x07AD, 0x03));
        assert_eq!((m.r(0), m.r(1), m.r(2), m.r(4)), (0x0D, 0x3F, 0x13, 0x02));
        assert_eq!((m.r(42), m.r(43)), (0x00, 0xBD));
    }
}

#[test]
fn clear_screen_fills_bands() {
    for (c, r31) in [
        (0x00u8, 0u8),
        (0xD6, 0),
        (0xD6, 1),
        (0xD0, 1),
        (0x93, 0),
        (0xDC, 2),
        (0x9B, 0x80),
    ] {
        let mut m = machine();
        m.bus.borrow_mut().vram = vec![[2; 128]; 64];
        m.set_r(3, c);
        m.set_r(31, r31);
        let g = usize::from((c | 0x10) & 0x3F);
        let low = r31 & 3 != 0;
        let unlit: u64 = (0..13)
            .map(|i| if low && i >= 10 { 0 } else { 25 - lit(g) })
            .sum();
        let t = m.call(bios::CLEAR_SCREEN, 3_000_000).unwrap();
        assert_eq!(
            t,
            2286128 + if low { 110 } else { 0 } + 2 * unlit,
            "c {c:#x} r31 {r31}"
        );
        let cpu = m.cpu();
        assert_eq!(
            (cpu.a, cpu.is, cpu.pc1, cpu.dc0, cpu.w),
            (0x1F, 0o37, 0x0107, 0x07AD, 0x03)
        );
        assert_eq!(
            (m.r(0), m.r(1), m.r(2), m.r(3)),
            (0x0D, 0x73, 0x41, if low { 0 } else { c })
        );
        assert_eq!((m.r(42), m.r(43), m.r(52)), (0x00, 0xE7, 0x1F));
        let b = m.bus.borrow();
        let rows = bios::glyph(g).unwrap();
        for (y, r) in b.vram.iter().enumerate() {
            let k = if y == 0 { 4 } else { y % 5 };
            let band_low = low && (y == 0 || y >= 50);
            let want = if band_low || c & 0x80 == 0 {
                0
            } else {
                ((rows[k] >> 3) & 2) | ((rows[k] >> 3) & 1)
            };
            assert_eq!((r[125] & 2) | ((r[126] >> 1) & 1), want, "row {y}");
            assert!(r[1..=110].iter().all(|&p| p == 0));
            assert!(r[111..=121].iter().all(|&p| p == 2) && r[0] == 2 && r[127] == 2);
        }
    }
}

#[test]
fn scores_count_in_bcd() {
    for (entry, reg, x, base) in [
        (bios::SCORE_LEFT, 22, 0x17u8, 15606u64),
        (bios::SCORE_RIGHT, 23, 0x50, 15592),
    ] {
        for (v, after) in [(0x00u8, 0x01u8), (0x09, 0x10), (0x99, 0x00), (0x45, 0x46)] {
            let mut m = machine();
            m.set_r(reg, v);
            let t = m.call(entry, 100_000).unwrap();
            let (hi, lo) = (usize::from(after >> 4), usize::from(after & 15));
            assert_eq!(m.r(reg), after);
            assert_eq!(t, base - 2 * (lit(hi) + lit(lo)), "{v:#x}");
            assert_eq!((m.r(0), m.r(1), m.r(2)), (after & 15, x + 12, 0x33));
            assert_eq!((m.r(42), m.r(43), m.cpu().pc1), (0x02, 0xD6, 0x02DA));
        }
    }
}

#[test]
fn score_positions_survive_a_stack_over_the_cursor() {
    for (entry, reg, end, clocks) in [
        (bios::SCORE_LEFT, 22, 0x23, 15540),
        (bios::SCORE_RIGHT, 23, 0x5C, 15526),
    ] {
        for sp in [0, 1, 0x40, 0x80, 0xC0] {
            let mut m = machine();
            m.set_r(reg, 0x19);
            m.set_r(59, sp);
            let target = if sp == 1 { end << 8 | 0x33 } else { end };
            assert_eq!(
                m.call(entry, 100_000),
                Err(format!("corrupt return to {target:#06x} at {clocks}"))
            );
            assert_eq!(m.r(reg), 0x20);
            assert_eq!(u16::from(m.r(1)), end);
        }
    }
}

#[test]
fn draw_timer_draws_minutes_and_seconds() {
    let mut m = machine();
    m.set_r(57, 0x05);
    m.set_r(58, 0x30);
    let t = m.call(0x0271, 200_000).unwrap();
    let l = lit(0) + lit(5) + lit(0x11) + lit(3) + lit(0);
    assert_eq!(t, 38452 - 2 * l);
    assert_eq!(
        (m.r(1), m.r(42), m.r(43), m.cpu().pc1),
        (0x48, 0x02, 0xA8, 0x02AC)
    );
}

#[test]
fn select_menu_returns_on_start() {
    let mut m = machine();
    m.bus.borrow_mut().script.push((100_000, 220_000, 0, 0x08));
    m.call(bios::SELECT_MENU, 5_000_000).unwrap();
    let c = m.cpu();
    assert_eq!((c.pc1, c.is), (0x0237, 0o00));
    assert_eq!(
        (m.r(42), m.r(43), m.r(44), m.r(45), m.r(4)),
        (0x02, 0x2E, 0x00, 0xBD, 0x08)
    );
    assert_eq!(m.r(59), 0x28);
    let _ = RETURN;
}
