//! Discovery over synthetic boot ROMs assembled at test time.

use relift_dreamcast_analyze::synth::{
    Asm, NOP, RAM_CODE, REPLY_BUFFER, ROM_LEN, RTS, boot_rom, jmp, mov_b_ld, mov_i, mov_l_r0,
    ram_code, shll2,
};
use relift_dreamcast_analyze::{Config, Report, analyze as discover};

fn run(cmd: u8, check: bool) -> Report {
    analyze(&boot_rom(cmd, check), Config::default())
}

fn has_device(r: &Report, addr: u32, size: u8, write: bool) -> bool {
    r.devices.contains_key(&(addr, size, write))
}

#[test]
fn reset_code_with_delay_slots_pools_and_a_jump_table() {
    let r = run(0x71, true);
    let text = r.text();
    assert!(r.instructions.contains_key(&0xA000_0000), "{text}");
    let tab = r
        .resolved
        .iter()
        .find(|(a, _)| (0xA000_0000..0xA000_0100).contains(*a))
        .unwrap_or_else(|| panic!("no rom jump table: {text}"));
    assert_eq!(tab.1.len(), 4, "{text}");
    assert!(r.truncated.eq(&false), "{text}");
}

#[test]
fn the_copied_code_is_found_by_running_the_copy() {
    let r = run(0x71, true);
    let text = r.text();
    let code = ram_code(0x71, true);
    for pair in r.copies.windows(2) {
        let [a, b] = pair else { unreachable!() };
        if a.round == b.round && a.run.entry == b.run.entry {
            assert!(a.run.args <= b.run.args);
        }
    }
    let (lo, hi) = r.copied.unwrap_or_else(|| panic!("no copy: {text}"));
    assert_eq!(lo, 0x0C00_00B0, "{text}");
    assert!(hi >= 0x0C00_1000 + code.finish().len() as u32 - 4, "{text}");
    for l in ["gd", "stat", "tab", "case0", "case1", "gd_fail"] {
        assert!(
            r.instructions.contains_key(&code.at(l)),
            "{l} not found: {text}"
        );
    }
    assert!(r.functions.contains_key(&RAM_CODE), "{text}");
    assert!(
        r.roots
            .iter()
            .any(|(a, k)| *a == code.at("stat") && k.starts_with("vector:")),
        "{text}"
    );
    let table = r
        .resolved
        .iter()
        .find(|(a, _)| (RAM_CODE..RAM_CODE + 0x200).contains(*a))
        .unwrap_or_else(|| panic!("no ram jump table: {text}"));
    assert!(table.1.contains(&code.at("case1")), "{text}");
}

#[test]
fn the_report_lists_every_device_register() {
    let r = run(0x71, true);
    let text = r.text();
    assert!(has_device(&r, 0x0020_0000, 1, false), "flash: {text}");
    assert!(has_device(&r, 0x005F_6900, 4, false), "holly: {text}");
    assert!(has_device(&r, 0x0070_2800, 4, true), "aica: {text}");
    assert!(has_device(&r, 0x005F_709C, 1, true), "gd command: {text}");
    assert!(
        has_device(&r, 0x005F_7080, 2, true),
        "gd data write: {text}"
    );
    assert!(
        has_device(&r, 0x005F_7080, 2, false),
        "gd data read: {text}"
    );
    let cmd = &r.devices[&(0x005F_709C, 1, true)];
    assert_eq!(cmd.name, Some("command"));
    assert!(cmd.values.contains(&0xA0), "{text}");
    assert!(
        text.contains("device g1-gdrom 005f709c 1 write command"),
        "{text}"
    );
}

#[test]
fn the_0x71_reply_checks_are_listed_with_their_instructions() {
    let r = run(0x71, true);
    let t = &r.reply_71;
    let text = r.text();
    let code = ram_code(0x71, true);
    assert_eq!(t.sends.len(), 1, "{text}");
    assert_eq!(t.reads.len(), 2, "{text}");
    assert!(t.checked(), "{text}");
    let cmps: Vec<_> = t.uses.iter().filter(|u| u.what == "compare").collect();
    assert!(
        cmps.iter()
            .any(|u| u.consts.contains(&0x40) && u.insn.starts_with("CMP_EQ")),
        "{text}"
    );
    assert!(cmps.iter().any(|u| u.consts.contains(&0x1234)), "{text}");
    let b = REPLY_BUFFER & 0x1FFF_FFFF;
    assert!(t.cells.contains(&b) && t.cells.contains(&(b + 1)), "{text}");
    let stat_end = code.at("tab");
    assert!(
        t.uses
            .iter()
            .all(|u| !(code.at("stat")..stat_end).contains(&u.pc)),
        "the 0x10 reply is not the 0x71 reply: {text}"
    );
}

#[test]
fn a_reply_that_is_only_stored_is_not_checked() {
    let r = run(0x71, false);
    let t = &r.reply_71;
    let text = r.text();
    assert_eq!(t.sends.len(), 1, "{text}");
    assert!(!t.checked(), "{text}");
    assert!(t.uses.iter().any(|u| u.what == "store"), "{text}");
}

#[test]
fn another_command_leaves_the_0x71_trace_empty() {
    let r = run(0x70, true);
    let t = &r.reply_71;
    assert!(
        t.sends.is_empty() && t.reads.is_empty() && t.uses.is_empty(),
        "{}",
        r.text()
    );
}

const fn cmp_hs(m: u8, n: u8) -> u16 {
    0x3002 | (n as u16) << 8 | (m as u16) << 4
}

fn bounded_rom(entries: [u32; 4]) -> Asm {
    let mut a = Asm::new(0xA000_0000);
    a.label("reset")
        .mov_l_pc(3, "p_flash")
        .w(mov_b_ld(3, 1))
        .w(mov_i(2, 3))
        .w(cmp_hs(2, 1))
        .bt("out")
        .w(NOP)
        .w(shll2(1))
        .mova("tab")
        .w(mov_l_r0(1, 0))
        .w(jmp(0))
        .w(NOP)
        .label("c0")
        .bra("out")
        .w(NOP)
        .label("c1")
        .bra("out")
        .w(NOP)
        .label("c2")
        .bra("out")
        .w(NOP)
        .label("past")
        .bra("out")
        .w(NOP)
        .label("out")
        .w(RTS)
        .w(NOP)
        .align4()
        .long("tab", entries[0])
        .long("tab1", entries[1])
        .long("tab2", entries[2])
        .long("tab3", entries[3])
        .long("p_flash", 0xA020_0000);
    a
}

#[test]
fn a_cmp_hs_bound_ends_a_table_that_code_pointers_continue() {
    let first = bounded_rom([0; 4]);
    let p0 = |l: &str| first.at(l) & 0x1FFF_FFFF;
    let a = bounded_rom([p0("c0"), p0("c1"), p0("c2"), p0("past")]);
    let code = a.finish();
    let mut img = vec![0u8; ROM_LEN];
    img[..code.len()].copy_from_slice(&code);
    let r = analyze(&img, Config::default());
    let text = r.text();
    let site = r
        .resolved
        .iter()
        .find(|(p, _)| **p < a.at("c0"))
        .unwrap_or_else(|| panic!("no table: {text}"));
    let want: std::collections::BTreeSet<u32> = ["c0", "c1", "c2"].iter().map(|l| p0(l)).collect();
    assert_eq!(*site.1, want, "{text}");
    assert!(!r.instructions.contains_key(&p0("past")), "{text}");
}

fn analyze(rom: &[u8], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(rom, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
