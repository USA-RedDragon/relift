use relift_guest::toy::{Toy, branch, word};
use relift_guest::{Module, Pad, Root, RootKind, Section, SectionKind};

use super::*;

const BASE: u64 = 0x1000;

fn module(code: &[[u8; 4]], data: &[u8], roots: &[u64]) -> Module {
    let mut image: Vec<u8> = code.iter().flatten().copied().collect();
    let code_size = image.len() as u64;
    image.extend_from_slice(data);
    Module {
        name: "t".into(),
        base: BASE,
        image,
        sections: vec![
            Section {
                addr: BASE,
                size: code_size,
                kind: SectionKind::Code,
            },
            Section {
                addr: BASE + code_size,
                size: data.len() as u64,
                kind: SectionKind::Data,
            },
        ],
        roots: roots
            .iter()
            .map(|&addr| Root {
                addr,
                kind: RootKind::Entry,
                name: None,
            })
            .collect(),
        pads: Vec::new(),
        entry_regs: Default::default(),
    }
}

#[test]
fn previous_layout_version_is_refused() {
    assert!(from_bytes(b"RLLO\x02\x00\x00").is_err());
}

#[test]
fn computed_entry_does_not_split_fallthrough_or_override_a_symbol() {
    let mut m = module(&[word(0, 0, 0), word(3, 0, 0)], &[], &[BASE, BASE + 4]);
    m.roots[1].kind = RootKind::Computed;
    let a = discover(&Toy, &m);
    assert!(a.functions[&BASE].insts.contains_key(&(BASE + 4)));
    assert_eq!(a.functions[&(BASE + 4)].kind, EntryKind::AddressTaken);
    let mut layout = Layout::of(&a, 4);
    let (reused, _, _) = rediscover(&Toy, &m, &m, &layout, &[], &mut |_| {}, &|_| ());
    assert_eq!(reused, layout);
    layout.functions.get_mut(&BASE).unwrap().kind = EntryKind::Root(RootKind::Computed);
    assert_eq!(from_bytes(&to_bytes(&layout, "test")).unwrap().1, layout);
    m.roots.push(Root {
        addr: BASE + 4,
        kind: RootKind::Symbol,
        name: None,
    });
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&(BASE + 4)].kind,
        EntryKind::Root(RootKind::Symbol)
    );
    assert!(!a.functions[&BASE].insts.contains_key(&(BASE + 4)));
}

#[test]
fn nested_proofs_reuse_only_matching_call_contexts() {
    let m = module(
        &[
            branch(2, 0, 2),
            word(3, 0, 0),
            branch(2, 0, 2),
            word(3, 0, 0),
            word(3, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let mut lifter = Lifter::new(&Toy, &m, &NO_PADS);
    let memo = memo::Memo::new();
    lifter.memo = Some(&memo);
    let regs = [Reg(1)];
    let first = lifter.code_keeps(BASE, &regs, 2);
    assert_eq!(first.kept, regs);
    lifter.cache.clear();
    assert_eq!(lifter.code_keeps(BASE, &regs, 2), first);
    assert!(lifter.cache.is_empty(), "re-lifted an identical proof");
    assert!(lifter.code_keeps(BASE, &regs, 1).kept.is_empty());
    lifter.keeps.insert(BASE + 16, keeps::Proof::default());
    assert!(lifter.code_keeps(BASE, &regs, 2).kept.is_empty());
    lifter.keeps.clear();
    lifter.cache.clear();
    assert_eq!(lifter.code_keeps(BASE, &regs, 2), first);
    assert!(lifter.cache.is_empty(), "lost the earlier call context");
}

#[test]
fn distinct_proof_walks_share_the_same_lifted_instruction() {
    let m = module(&[word(3, 0, 0)], &[], &[BASE]);
    let memo = memo::Memo::new();
    let proof = || {
        let mut lifter = Lifter::new(&Toy, &m, &NO_PADS);
        lifter.memo = Some(&memo);
        keeps::Code::block(&mut lifter, BASE).unwrap()
    };
    let first = proof();
    let second = proof();
    assert_eq!(first, second);
    assert!(Arc::ptr_eq(&first, &second));
}

#[test]
fn a_cold_collision_does_not_evict_a_reused_proof_block() {
    let other = BASE + 46368;
    let m = module(
        &vec![word(3, 0, 0); ((other - BASE) / 4 + 1) as usize],
        &[],
        &[BASE],
    );
    let memo = memo::Memo::new();
    let proof = |pc| {
        let mut lifter = Lifter::new(&Toy, &m, &NO_PADS);
        lifter.memo = Some(&memo);
        keeps::Code::block(&mut lifter, pc).unwrap()
    };
    let first = proof(BASE);
    assert!(Arc::ptr_eq(&first, &proof(BASE)));
    assert_eq!(proof(other).pc, other);
    assert!(Arc::ptr_eq(&first, &proof(BASE)));
}

#[test]
fn a_chain_of_calls_discovers_each_entry_once_in_wave_order() {
    let mut code = Vec::new();
    for _ in 1..128 {
        code.extend([branch(2, 0, 2), word(3, 0, 0)]);
    }
    code.push(word(3, 0, 0));
    let m = module(&code, &[], &[BASE]);
    let mut found = Vec::new();
    let (_, visits) = outline_visit(
        &Toy,
        &m,
        &mut |p| {
            if let Progress::Found { entries, explored } = p {
                found.push((entries, explored));
            }
        },
        &|f| f.entry,
    );
    assert_eq!(
        found,
        (1..=128).map(|n| ((n + 1).min(128), n)).collect::<Vec<_>>()
    );
    assert_eq!(visits, (0..128).map(|i| BASE + 8 * i).collect::<Vec<_>>());
}

fn entries(a: &Analysis) -> Vec<u64> {
    a.functions.keys().copied().collect()
}

#[test]
fn calls_and_loops_give_functions_with_reachable_extents() {
    let m = module(
        &[
            branch(0x02, 0, 4),
            word(0x09, 0, 1),
            branch(0x07, 0, -1),
            word(0x03, 0, 0),
            word(0x04, 1, 7),
            word(0x03, 0, 0),
            word(0x00, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 16]);
    let main = &a.functions[&BASE];
    assert_eq!(main.kind, EntryKind::Root(RootKind::Entry));
    assert_eq!(
        main.insts.keys().copied().collect::<Vec<_>>(),
        [BASE, BASE + 4, BASE + 8, BASE + 12]
    );
    let callee = &a.functions[&(BASE + 16)];
    assert_eq!(callee.kind, EntryKind::Called);
    assert_eq!(callee.insts.len(), 2);
    assert_eq!(callee.span(4), 8);
}

#[test]
fn a_jump_to_another_entry_is_a_tail_call_not_a_copy() {
    let m = module(
        &[branch(0x01, 0, 2), word(0x00, 0, 0), word(0x03, 0, 0)],
        &[],
        &[BASE, BASE + 8],
    );
    let a = discover(&Toy, &m);
    assert_eq!(a.functions[&BASE].insts.len(), 1);
    assert_eq!(a.functions[&(BASE + 8)].insts.len(), 1);
}

#[test]
fn computed_code_addresses_become_entries() {
    let m = module(
        &[
            word(0x04, 0, 0x1000),
            word(0x09, 0, 0x14),
            word(0x0c, 0, 0),
            word(0x04, 1, 0x1018),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 0x14, BASE + 0x18]);
    assert_eq!(a.functions[&(BASE + 0x14)].kind, EntryKind::AddressTaken);
}

#[test]
fn an_own_address_is_a_code_address_unless_a_bookkeeping_register_records_it() {
    // r1 = the instruction's own address; the next instruction stores r1
    // (as FNSTENV stores x87's last instruction pointer).
    let m = module(
        &[
            word(0x04, 0, 0x1010),
            word(0x04, 1, 0x1004),
            word(0x0b, 1, 0),
            word(0x03, 0, 0),
        ],
        &[0; 8],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        entries(&a),
        [BASE, BASE + 4],
        "an own-address constant (lea r, [rip - len]; adr x, .) is a code address"
    );
    let f = &a.functions[&BASE];
    assert_eq!(f.insts.len(), 4);
    assert!(address_taken(&m, 4, f, &[], &[]).contains(&(BASE + 4)));
    assert!(
        address_taken(&m, 4, f, &[relift_ir::Reg(1)], &[]).is_empty(),
        "a bookkeeping register's own address is none, nor is its store"
    );
}

#[test]
fn bookkeeping_values_at_a_branch_target_are_not_code_addresses() {
    let m = module(
        &[
            word(0x04, 0, 0x1018),
            word(0x04, 1, 0x1004),
            branch(0x01, 0, 2),
            word(0x00, 0, 0),
            word(0x0b, 1, 0),
            word(0x03, 0, 0),
        ],
        &[0; 8],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(address_taken(&m, 4, &a.functions[&BASE], &[relift_ir::Reg(1)], &[]).is_empty());
}

#[test]
fn bookkeeping_derived_values_at_a_branch_target_are_not_code_addresses() {
    let m = module(
        &[
            word(0x04, 0, 0x1024),
            word(0x04, 1, 0x1004),
            word(0x04, 2, 0),
            word(0x05, 2, 1),
            branch(0x01, 0, 2),
            word(0x00, 0, 0),
            word(0x0b, 2, 0),
            word(0x03, 0, 0),
        ],
        &[0; 8],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(address_taken(&m, 4, &a.functions[&BASE], &[relift_ir::Reg(1)], &[]).is_empty());
}

#[test]
fn a_constant_known_on_one_path_only_is_forgotten_at_the_join() {
    let m = module(
        &[
            branch(0x07, 1, 2),
            word(0x04, 0, 0x1014),
            word(0x09, 0, 0),
            word(0x03, 0, 0),
            word(0x00, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 0x14]);
    let m = module(
        &[
            word(0x04, 0, 0x1014),
            branch(0x07, 1, 2),
            word(0x04, 0, 0x2000),
            word(0x09, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        entries(&a),
        [BASE, BASE + 0x14],
        "the value written before the branch is still an address, but the add after the join adds none"
    );
}

#[test]
fn a_loop_invariant_base_builds_a_callback_address_inside_the_loop() {
    // The base is set before the loop and kept across the call in it (r2 is
    // preserved); each pass adds the callback's offset to it and passes the
    // address on, as NSMB Wii's lis r21 / addi r4,r21,lo around a bl.
    let m = module(
        &[
            word(0x04, 2, 0x1000), // 0x00 li r2, 0x1000 (a page base, no entry on its own)
            word(0x04, 1, 0x18),   // 0x04 loop: li r1, 0x18
            word(0x05, 1, 2),      // 0x08 add r1, r2: the callback, 0x1018
            branch(0x02, 0, 4),    // 0x0c bl 0x1c
            branch(0x07, 0, -3),   // 0x10 cbz r0, loop
            word(0x03, 0, 0),      // 0x14 ret
            word(0x03, 0, 0),      // 0x18 the callback: ret
            word(0x03, 0, 0),      // 0x1c the callee: ret
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 0x18, BASE + 0x1c]);
}

#[test]
fn a_register_the_paths_into_a_loop_disagree_on_names_no_address() {
    // As above, but the back edge changes the base: only one path gives
    // 0x1000, so the add in the loop makes no known address.
    let m = module(
        &[
            word(0x04, 2, 0x1000), // 0x00 li r2, 0x1000
            word(0x04, 1, 0x18),   // 0x04 loop: li r1, 0x18
            word(0x05, 1, 2),      // 0x08 add r1, r2
            branch(0x02, 0, 4),    // 0x0c bl 0x1c
            word(0x09, 2, 4),      // 0x10 addi r2, 4
            branch(0x07, 0, -4),   // 0x14 cbz r0, loop
            word(0x03, 0, 0),      // 0x18 ret
            word(0x03, 0, 0),      // 0x1c the callee: ret
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 0x1c]);
}

#[test]
fn undefined_words_are_kept_as_failures() {
    let m = module(&[word(0x04, 0, 1), word(0xff, 0, 0)], &[], &[BASE]);
    let a = discover(&Toy, &m);
    assert_eq!(a.failures(), 1);
    assert!(matches!(
        a.functions[&BASE].insts[&(BASE + 4)],
        Insn::Failed(_)
    ));
}

#[test]
fn roots_outside_code_or_misaligned_are_ignored() {
    let m = module(&[word(0x03, 0, 0)], &[0; 8], &[BASE, BASE + 2, BASE + 4]);
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE]);
}

#[test]
fn an_instruction_that_reads_its_own_address_names_no_entry() {
    let m = module(
        &[
            word(0x04, 1, 0x1000), // 0x00 li r1, 0x1000 (a page base, skipped)
            word(0x04, 0, 0x1008), // 0x04 li r0, 0x1008
            word(0x04, 2, 0x1008), // 0x08 li r2, 0x1008: its own address
            word(0x03, 0, 0),      // 0x0c ret
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 8]);
    let m = module(
        &[
            word(0x04, 1, 0x1000),
            word(0x03, 0, 0),
            word(0x04, 2, 0x1008),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE, BASE + 8],
    );
    assert!(
        consts::code_addresses(
            &m,
            4,
            &discover(&Toy, &m).functions[&(BASE + 8)].insts,
            &[],
            &Default::default()
        )
        .is_empty()
    );
}

#[test]
fn jump_tables_are_resolved_into_the_function() {
    // r1 = index; if r1 == 0 skip... toy has no compare-with-bound, so the
    // bound comes from cmpz on a derived value: r2 = r1 - 3 (bz when r1 == 3
    // means "out of range" for indexes 0..3).
    let table = BASE + 0x40;
    let m = module(
        &[
            word(0x04, 2, 0),              // 0x00 li r2, 0
            word(0x05, 2, 1),              // 0x04 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x08 addi r2, -3
            word(0x0d, 2, 0),              // 0x0c cmpz r2
            branch(0x0e, 0, 8),            // 0x10 bz +8 -> 0x30
            word(0x04, 0, table as u16),   // 0x14 li r0, table
            word(0x05, 1, 1),              // 0x18 add r1, r1
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x24 add r0, r1
            word(0x0a, 0, 0),              // 0x28 ld r0, [r0]
            word(0x06, 0, 0),              // 0x2c br r0
            word(0x03, 0, 0),              // 0x30 ret
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
        ],
        &[0x1000u64 + 0x34, 0x1000 + 0x38, 0x1000 + 0x3c]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    let f = &a.functions[&BASE];
    assert_eq!(
        f.tables[&(BASE + 0x2c)],
        [BASE + 0x34, BASE + 0x38, BASE + 0x3c]
    );
    assert!(f.insts.contains_key(&(BASE + 0x3c)));
    assert_eq!(a.functions.len(), 1);
    assert_eq!(unresolved_transfers(f, &Toy.preserved()), []);
}

/// A table of four code addresses whose base the function loads from the
/// second word of the data that `r1` points to at its entry; `first` is
/// its first instruction. After it: `andi r0, 3`, three `add r0, r0`
/// (`r0 *= 8`), `addi r1, 8`, `ld r1, [r1]` (the table base), `add r1,
/// r0`, `ld r1, [r1]`, `br r1` at 0x24, four `ret` from 0x28, the
/// table's targets, and two `ret` at 0x38 and 0x3c that nothing but
/// `first` reaches.
fn table_through_entry_reg(first: [u8; 4]) -> (Module, u64) {
    let data = BASE + 0x40;
    let table = data + 16;
    let mut words = vec![0u64, table];
    words.extend([0x28u64, 0x2c, 0x30, 0x34].iter().map(|v| BASE + v));
    let m = module(
        &[
            first,
            word(0x0f, 0, 3),
            word(0x05, 0, 0),
            word(0x05, 0, 0),
            word(0x05, 0, 0),
            word(0x09, 1, 8),
            word(0x0a, 1, 1),
            word(0x05, 1, 0),
            word(0x0a, 1, 1),
            word(0x06, 1, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &words
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    (m, data)
}

#[test]
fn a_jump_table_addressed_through_a_register_known_at_entry_is_resolved() {
    let (mut m, data) = table_through_entry_reg(word(0x00, 0, 0));
    let a = discover(&Toy, &m);
    let f = &a.functions[&BASE];
    assert!(f.tables.is_empty());
    assert_eq!(unresolved_transfers(f, &Toy.preserved()).len(), 1);
    m.entry_regs.all = vec![(Reg(1), data)];
    let a = discover(&Toy, &m);
    let f = &a.functions[&BASE];
    assert_eq!(
        f.tables[&(BASE + 0x24)],
        [BASE + 0x28, BASE + 0x2c, BASE + 0x30, BASE + 0x34]
    );
    assert_eq!(unresolved_transfers(f, &Toy.preserved()), []);
}

#[test]
fn a_per_entry_value_replaces_the_value_for_every_function() {
    let (mut m, data) = table_through_entry_reg(word(0x00, 0, 0));
    m.entry_regs.all = vec![(Reg(1), data)];
    m.entry_regs
        .by_entry
        .insert(BASE, vec![(Reg(1), data + 0x100)]);
    let a = discover(&Toy, &m);
    assert!(a.functions[&BASE].tables.is_empty());
    m.entry_regs.all.clear();
    m.entry_regs.by_entry.insert(BASE, vec![(Reg(1), data)]);
    let a = discover(&Toy, &m);
    assert_eq!(a.functions[&BASE].tables[&(BASE + 0x24)].len(), 4);
}

#[test]
fn an_entry_value_holds_again_after_a_call() {
    let (mut m, data) = table_through_entry_reg(branch(0x02, 0, 14));
    let a = discover(&Toy, &m);
    assert!(a.functions[&BASE].tables.is_empty());
    m.entry_regs.all = vec![(Reg(1), data)];
    let a = discover(&Toy, &m);
    let f = &a.functions[&BASE];
    assert_eq!(
        f.tables[&(BASE + 0x24)],
        [BASE + 0x28, BASE + 0x2c, BASE + 0x30, BASE + 0x34]
    );
    assert_eq!(unresolved_transfers(f, &Toy.preserved()), []);
}

#[test]
fn an_entry_value_is_not_used_after_the_function_writes_the_register() {
    let (mut m, data) = table_through_entry_reg(word(0x0a, 1, 3));
    m.entry_regs.all = vec![(Reg(1), data)];
    let a = discover(&Toy, &m);
    let f = &a.functions[&BASE];
    assert!(f.tables.is_empty());
    assert_eq!(unresolved_transfers(f, &Toy.preserved()).len(), 1);
}

fn unchecked_table(mask: Option<u16>) -> Module {
    let table = BASE + 0x30;
    let first = match mask {
        Some(m) => word(0x0f, 1, m),
        None => word(0x00, 0, 0),
    };
    module(
        &[
            first,                       // 0x00 andi r1, mask (or nop)
            word(0x04, 0, table as u16), // 0x04 li r0, table
            word(0x05, 1, 1),            // 0x08 add r1, r1
            word(0x05, 1, 1),            // 0x0c add r1, r1
            word(0x05, 1, 1),            // 0x10 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),            // 0x14 add r0, r1
            word(0x0a, 0, 0),            // 0x18 ld r0, [r0]
            word(0x06, 0, 0),            // 0x1c br r0
            word(0x03, 0, 0),            // 0x20 ret
            word(0x03, 0, 0),            // 0x24 ret
            word(0x03, 0, 0),            // 0x28 ret
            word(0x03, 0, 0),            // 0x2c ret
        ],
        &[0x20u64, 0x24, 0x28, 0x2c]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    )
}

#[test]
fn jump_table_targets_are_read_from_a_packed_section() {
    let mut m = unchecked_table(Some(3));
    let addr = BASE + 0x1000;
    m.image[4..8].copy_from_slice(&word(0x04, 0, addr as u16));
    m.sections.truncate(1);
    m.sections.push(Section {
        addr,
        size: 32,
        kind: SectionKind::PackedReadOnly(0x30),
    });
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x1c)],
        [BASE + 0x20, BASE + 0x24, BASE + 0x28, BASE + 0x2c]
    );
}

#[test]
fn a_jump_table_without_a_check_takes_its_size_from_the_index_mask() {
    let a = discover(&Toy, &unchecked_table(Some(3)));
    let f = &a.functions[&BASE];
    assert_eq!(
        f.tables[&(BASE + 0x1c)],
        [BASE + 0x20, BASE + 0x24, BASE + 0x28, BASE + 0x2c]
    );
    assert_eq!(unresolved_transfers(f, &Toy.preserved()), []);
}

#[test]
fn a_jump_table_without_a_check_or_a_proven_range_is_refused() {
    let a = discover(&Toy, &unchecked_table(None));
    let f = &a.functions[&BASE];
    assert!(f.tables.is_empty());
    assert_eq!(unresolved_transfers(f, &Toy.preserved()).len(), 1);
    let a = discover(&Toy, &unchecked_table(Some(0x7fff)));
    assert!(a.functions[&BASE].tables.is_empty());
}

#[test]
fn a_sum_of_shifted_sign_bits_is_bounded() {
    use relift_ir::{Builder, Exit, Width};
    let regs = Toy.regs();
    let mut b = Builder::new(regs, Width::W64, 0x1000);
    let x = b.get(Reg(1));
    let k = b.konst(Width::W64, 63);
    let hi = b.bin(relift_ir::BinOp::LShr, x, k);
    let y = b.get(Reg(0));
    let lo = b.bin(relift_ir::BinOp::LShr, y, k);
    let two = b.konst(Width::W64, 1);
    let sh = b.bin(relift_ir::BinOp::Shl, hi, two);
    let idx = b.add(lo, sh);
    b.set(Reg(1), idx);
    let blk = b.finish(
        4,
        Exit {
            next: relift_ir::Next::Const(0x1004),
            flow: relift_ir::Flow::Jump,
        },
    );
    let insts = std::collections::BTreeMap::from([
        (0x1000, Insn::Lifted(std::sync::Arc::new(blk))),
        (
            0x1004,
            Insn::Lifted(std::sync::Arc::new(
                Toy.lift(&word(0x03, 0, 0), 0x1004).unwrap(),
            )),
        ),
    ]);
    let s = ranges::in_states(
        &insts,
        &Default::default(),
        0x1000,
        &[],
        &BTreeSet::new(),
        &|_| None,
        &Default::default(),
    );
    assert_eq!(s[&0x1004][&Reg(1)], 3);
}

fn xor_self_states(
    write_between: bool,
) -> std::collections::HashMap<u64, std::collections::HashMap<Reg, u128>> {
    // x86's `xor ebx, ebx`: two reads of one register, their low halves
    // xored and zero-extended back, with nothing known about the register.
    use relift_ir::{Builder, Exit, Width};
    let mut b = Builder::new(Toy.regs(), Width::W64, 0x1000);
    let x = b.get(Reg(1));
    let lo = b.extract(x, 0, Width::W32);
    if write_between {
        let other = b.get(Reg(0));
        b.set(Reg(1), other);
    }
    let y = b.get(Reg(1));
    let lo2 = b.extract(y, 0, Width::W32);
    let z = b.xor(lo, lo2);
    let wide = b.zext(z, Width::W64);
    b.set(Reg(1), wide);
    let blk = b.finish(
        4,
        Exit {
            next: relift_ir::Next::Const(0x1004),
            flow: relift_ir::Flow::Jump,
        },
    );
    let insts = std::collections::BTreeMap::from([
        (0x1000, Insn::Lifted(std::sync::Arc::new(blk))),
        (
            0x1004,
            Insn::Lifted(std::sync::Arc::new(
                Toy.lift(&word(0x03, 0, 0), 0x1004).unwrap(),
            )),
        ),
    ]);
    consts::in_states(
        &insts,
        &Default::default(),
        (0x1000, &[]),
        &[],
        &BTreeSet::new(),
        &|_| None,
    )
}

#[test]
fn a_register_xored_with_itself_is_zero() {
    assert_eq!(xor_self_states(false)[&0x1004].get(&Reg(1)), Some(&0));
}

#[test]
fn two_reads_around_a_write_are_not_the_same_value() {
    assert_eq!(xor_self_states(true)[&0x1004].get(&Reg(1)), None);
}

#[test]
fn unresolved_transfers_say_where_their_target_came_from() {
    let m = module(
        &[
            word(0x0a, 1, 0),
            word(0x0c, 1, 0),
            word(0x0c, 0, 0),
            branch(0x07, 1, 3),
            word(0x05, 2, 2),
            word(0x06, 2, 0),
            word(0x06, 2, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    let t = |pc: u64, kind, source| Transfer {
        pc: BASE + pc,
        kind,
        source,
    };
    assert_eq!(
        unresolved_transfers(&a.functions[&BASE], &Toy.preserved()),
        [
            t(0x04, TransferKind::Call, Source::Loaded),
            t(0x08, TransferKind::Call, Source::Returned),
            t(0x14, TransferKind::Jump, Source::Computed),
            t(0x18, TransferKind::Jump, Source::Argument),
        ]
    );
}

#[test]
fn a_target_set_on_two_paths_has_an_unknown_source() {
    let m = module(
        &[branch(0x07, 1, 2), word(0x0a, 0, 1), word(0x06, 0, 0)],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    let got = unresolved_transfers(&a.functions[&BASE], &Toy.preserved());
    assert_eq!(
        got,
        [Transfer {
            pc: BASE + 8,
            kind: TransferKind::Jump,
            source: Source::Unknown,
        }]
    );
}

#[test]
fn an_address_taken_entry_does_not_cut_the_function_around_it() {
    // The table base is set before an address the code also takes (as a
    // loader does with a loop head it computes with adr); the function
    // must run through that address to know the base at the jump.
    let table = BASE + 0x44;
    let m = module(
        &[
            word(0x04, 0, table as u16),   // 0x00 li r0, table
            word(0x04, 3, 0x1010),         // 0x04 li r3, 0x1010 (address taken)
            word(0x04, 2, 0),              // 0x08 li r2, 0
            word(0x05, 2, 1),              // 0x0c add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x10 addi r2, -3
            word(0x0d, 2, 0),              // 0x14 cmpz r2
            branch(0x0e, 0, 8),            // 0x18 bz +8 -> 0x38
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
        ],
        &[0x1000u64 + 0x34, 0x1000 + 0x3c, 0x1000 + 0x40]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(a.functions[&(BASE + 0x10)].kind, EntryKind::AddressTaken);
    let f = &a.functions[&BASE];
    assert!(f.insts.contains_key(&(BASE + 0x10)), "{:?}", f.insts.keys());
    assert_eq!(
        f.tables[&(BASE + 0x30)],
        [BASE + 0x34, BASE + 0x3c, BASE + 0x40]
    );
}

#[test]
fn functions_that_share_code_share_its_blocks_and_lift_as_alone() {
    let m = module(
        &[
            word(0x04, 3, 0x1008), // 0x00 li r3, 0x1008 (address taken)
            word(0x05, 1, 1),      // 0x04 add r1, r1
            word(0x05, 1, 1),      // 0x08 add r1, r1
            word(0x03, 0, 0),      // 0x0c ret
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    let (outer, inner) = (&a.functions[&BASE], &a.functions[&(BASE + 8)]);
    assert_eq!(inner.kind, EntryKind::AddressTaken);
    for pc in [BASE + 8, BASE + 0xc] {
        let (Insn::Lifted(x), Insn::Lifted(y)) = (&outer.insts[&pc], &inner.insts[&pc]) else {
            panic!("{pc:#x} did not lift");
        };
        assert!(Arc::ptr_eq(x, y), "{pc:#x} is lifted twice");
    }
    let layout = Layout::of(&a, 4);
    for o in layout.functions.values() {
        assert_eq!(a.functions[&o.entry], o.lift(&Toy, &m));
    }
    assert_eq!(layout.lift(&Toy, &m), a);
}

#[test]
fn a_jump_table_check_skips_stores_between_compare_and_branch() {
    // The compiler put a store between the compare and its branch; the
    // check runs the compare and the branch and leaves the store out.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 2, 0),              // 0x00 li r2, 0
            word(0x05, 2, 1),              // 0x04 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x08 addi r2, -3
            word(0x0d, 2, 0),              // 0x0c cmpz r2
            word(0x04, 3, 0x2000),         // 0x10 li r3, 0x2000
            word(0x0b, 0, 3),              // 0x14 st [r3], r0
            branch(0x0e, 0, 8),            // 0x18 bz +8 -> 0x38
            word(0x04, 0, table as u16),   // 0x1c li r0, table
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1
            word(0x05, 1, 1),              // 0x28 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x2c add r0, r1
            word(0x0a, 0, 0),              // 0x30 ld r0, [r0]
            word(0x06, 0, 0),              // 0x34 br r0
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x34)],
        [BASE + 0x3c, BASE + 0x40, BASE + 0x44]
    );
}

#[test]
fn a_jump_table_body_may_follow_a_call_that_keeps_the_index_register() {
    // The compiler called a function between the bound check and the table load (x86-64
    // libunwind's stepWithDwarf does); the index lives in r2, which the call preserves.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 3, 0),              // 0x00 li r3, 0
            word(0x05, 3, 2),              // 0x04 add r3, r2
            word(0x09, 3, (-3i16) as u16), // 0x08 addi r3, -3
            word(0x0d, 3, 0),              // 0x0c cmpz r3
            branch(0x0e, 0, 9),            // 0x10 bz +9 -> 0x34
            branch(0x02, 0, 12),           // 0x14 bl 0x44
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 2, 2),              // 0x1c add r2, r2
            word(0x05, 2, 2),              // 0x20 add r2, r2
            word(0x05, 2, 2),              // 0x24 add r2, r2 (r2 *= 8)
            word(0x05, 0, 2),              // 0x28 add r0, r2
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret (the callee)
        ],
        &[0x1000u64 + 0x38, 0x1000 + 0x3c, 0x1000 + 0x40]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x38, BASE + 0x3c, BASE + 0x40]
    );
}

#[test]
fn a_jump_table_body_before_a_call_runs_with_the_part_after_it() {
    // The index is scaled before the call (the compiler loads or scales the table operand ahead of
    // the call that follows the check, as the IA-32 libunwind does); r2 survives the call.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 3, 0),              // 0x00 li r3, 0
            word(0x05, 3, 2),              // 0x04 add r3, r2
            word(0x09, 3, (-3i16) as u16), // 0x08 addi r3, -3
            word(0x0d, 3, 0),              // 0x0c cmpz r3
            branch(0x0e, 0, 10),           // 0x10 bz +10 -> 0x38
            word(0x05, 2, 2),              // 0x14 add r2, r2
            word(0x05, 2, 2),              // 0x18 add r2, r2
            word(0x05, 2, 2),              // 0x1c add r2, r2 (r2 *= 8)
            branch(0x02, 0, 9),            // 0x20 bl 0x44
            word(0x04, 0, table as u16),   // 0x24 li r0, table
            word(0x05, 0, 2),              // 0x28 add r0, r2
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret (the callee)
        ],
        &[0x1000u64 + 0x38, 0x1000 + 0x3c, 0x1000 + 0x40]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x38, BASE + 0x3c, BASE + 0x40]
    );
}

#[test]
fn a_jump_table_body_leaves_out_loads_the_target_does_not_need() {
    // The compiler scheduled a load from an argument pointer between the
    // check and the table load; the body runs without it, so it cannot fault.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 2, 0),              // 0x00 li r2, 0
            word(0x05, 2, 1),              // 0x04 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x08 addi r2, -3
            word(0x0d, 2, 0),              // 0x0c cmpz r2
            branch(0x0e, 0, 10),           // 0x10 bz +10 -> 0x38
            word(0x0a, 4, 5),              // 0x14 ld r4, [r5]
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x3c, BASE + 0x40, BASE + 0x44]
    );
}

#[test]
fn a_jump_table_body_may_store_to_the_stack() {
    // A spill to a stack slot between the check and the table load; r2 is
    // the stack pointer, unknown here, so running the store would fault.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 0, 0),              // 0x00 li r0, 0
            word(0x05, 0, 1),              // 0x04 add r0, r1
            word(0x09, 0, (-3i16) as u16), // 0x08 addi r0, -3
            word(0x0d, 0, 0),              // 0x0c cmpz r0
            branch(0x0e, 0, 10),           // 0x10 bz +10 -> 0x38
            word(0x0b, 3, 2),              // 0x14 st [r2], r3
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x3c, BASE + 0x40, BASE + 0x44]
    );
}

#[test]
fn a_jump_table_base_spilled_to_a_frame_slot_is_read_back() {
    // The table address is stored to the frame once and the body loads it
    // back from there (newlib's __svfscanf_r does this).
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 3, table as u16),   // 0x00 li r3, table
            word(0x0b, 3, 2),              // 0x04 st [r2], r3
            word(0x04, 0, 0),              // 0x08 li r0, 0
            word(0x05, 0, 1),              // 0x0c add r0, r1
            word(0x09, 0, (-3i16) as u16), // 0x10 addi r0, -3
            word(0x0d, 0, 0),              // 0x14 cmpz r0
            branch(0x0e, 0, 8),            // 0x18 bz +8 -> 0x38
            word(0x0a, 0, 2),              // 0x1c ld r0, [r2]
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1
            word(0x05, 1, 1),              // 0x28 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x2c add r0, r1
            word(0x0a, 0, 0),              // 0x30 ld r0, [r0]
            word(0x06, 0, 0),              // 0x34 br r0
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x34)],
        [BASE + 0x3c, BASE + 0x40, BASE + 0x44]
    );
}

#[test]
fn a_jump_table_base_in_a_slot_stored_twice_with_different_values_is_left_alone() {
    let table = BASE + 0x50;
    let m = module(
        &[
            word(0x04, 3, table as u16),   // 0x00 li r3, table
            word(0x0b, 3, 2),              // 0x04 st [r2], r3
            word(0x04, 3, 0),              // 0x08 li r3, 0
            word(0x0b, 3, 2),              // 0x0c st [r2], r3
            word(0x04, 0, 0),              // 0x10 li r0, 0
            word(0x05, 0, 1),              // 0x14 add r0, r1
            word(0x09, 0, (-3i16) as u16), // 0x18 addi r0, -3
            word(0x0d, 0, 0),              // 0x1c cmpz r0
            branch(0x0e, 0, 8),            // 0x20 bz +8 -> 0x40
            word(0x0a, 0, 2),              // 0x24 ld r0, [r2]
            word(0x05, 1, 1),              // 0x28 add r1, r1
            word(0x05, 1, 1),              // 0x2c add r1, r1
            word(0x05, 1, 1),              // 0x30 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x34 add r0, r1
            word(0x0a, 0, 0),              // 0x38 ld r0, [r0]
            word(0x06, 0, 0),              // 0x3c br r0
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
            word(0x03, 0, 0),              // 0x48 ret
            word(0x03, 0, 0),              // 0x4c ret
        ],
        &[0x1000u64 + 0x44, 0x1000 + 0x48, 0x1000 + 0x4c]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(!a.functions[&BASE].tables.contains_key(&(BASE + 0x3c)));
}

#[test]
fn a_jump_table_body_that_stores_through_another_register_is_left_alone() {
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 0, 0),              // 0x00 li r0, 0
            word(0x05, 0, 1),              // 0x04 add r0, r1
            word(0x09, 0, (-3i16) as u16), // 0x08 addi r0, -3
            word(0x0d, 0, 0),              // 0x0c cmpz r0
            branch(0x0e, 0, 10),           // 0x10 bz +10 -> 0x38
            word(0x0b, 3, 3),              // 0x14 st [r3], r3
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(!a.functions[&BASE].tables.contains_key(&(BASE + 0x30)));

    let mut m = m;
    m.sections.push(Section {
        addr: table,
        size: 23,
        kind: SectionKind::ReadOnly,
    });
    let a = discover(&Toy, &m);
    assert!(!a.functions[&BASE].tables.contains_key(&(BASE + 0x30)));

    m.sections.last_mut().unwrap().size = 24;
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables.get(&(BASE + 0x30)),
        Some(&vec![BASE + 0x3c, BASE + 0x40, BASE + 0x44])
    );
}

#[test]
fn a_jump_table_entered_by_a_taken_branch() {
    let m = module(
        &[
            word(0x0d, 1, 0),      // 0x00 cmpz r1
            branch(0x0e, 0, 3),    // 0x04 bz +3 -> 0x10 (index 0 only)
            word(0x04, 0, 0),      // 0x08 li r0, 0
            word(0x03, 0, 0),      // 0x0c ret
            word(0x04, 0, 0x1020), // 0x10 li r0, table
            word(0x05, 0, 1),      // 0x14 add r0, r1
            word(0x0a, 0, 0),      // 0x18 ld r0, [r0]
            word(0x06, 0, 0),      // 0x1c br r0
        ],
        &(0x1000u64 + 0x0c).to_le_bytes(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(a.functions[&BASE].tables[&(BASE + 0x1c)], [BASE + 0x0c]);
}

#[test]
fn a_jump_table_check_may_compare_a_copy_of_the_index() {
    // The bound is checked on r2 and the table indexed by r3, both copies of
    // r1 made before the check.
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 2, 0),              // 0x00 li r2, 0
            word(0x05, 2, 1),              // 0x04 add r2, r1
            word(0x04, 3, 0),              // 0x08 li r3, 0
            word(0x05, 3, 1),              // 0x0c add r3, r1
            word(0x09, 2, (-3i16) as u16), // 0x10 addi r2, -3
            word(0x0d, 2, 0),              // 0x14 cmpz r2
            branch(0x0e, 0, 8),            // 0x18 bz +8 -> 0x38
            word(0x04, 0, table as u16),   // 0x1c li r0, table
            word(0x05, 3, 3),              // 0x20 add r3, r3
            word(0x05, 3, 3),              // 0x24 add r3, r3
            word(0x05, 3, 3),              // 0x28 add r3, r3 (r3 *= 8)
            word(0x05, 0, 3),              // 0x2c add r0, r3
            word(0x0a, 0, 0),              // 0x30 ld r0, [r0]
            word(0x06, 0, 0),              // 0x34 br r0
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x34)],
        [BASE + 0x3c, BASE + 0x40, BASE + 0x44]
    );
}

#[test]
fn a_jump_table_check_on_an_unrelated_register_is_left_alone() {
    let table = BASE + 0x48;
    let m = module(
        &[
            word(0x04, 2, 0),              // 0x00 li r2, 0
            word(0x05, 2, 0),              // 0x04 add r2, r0
            word(0x04, 3, 0),              // 0x08 li r3, 0
            word(0x05, 3, 1),              // 0x0c add r3, r1
            word(0x09, 2, (-3i16) as u16), // 0x10 addi r2, -3
            word(0x0d, 2, 0),              // 0x14 cmpz r2
            branch(0x0e, 0, 8),            // 0x18 bz +8 -> 0x38
            word(0x04, 0, table as u16),   // 0x1c li r0, table
            word(0x05, 3, 3),              // 0x20 add r3, r3
            word(0x05, 3, 3),              // 0x24 add r3, r3
            word(0x05, 3, 3),              // 0x28 add r3, r3 (r3 *= 8)
            word(0x05, 0, 3),              // 0x2c add r0, r3
            word(0x0a, 0, 0),              // 0x30 ld r0, [r0]
            word(0x06, 0, 0),              // 0x34 br r0
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x03, 0, 0),              // 0x44 ret
        ],
        &[0x1000u64 + 0x3c, 0x1000 + 0x40, 0x1000 + 0x44]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(!a.functions[&BASE].tables.contains_key(&(BASE + 0x34)));
}

#[test]
fn a_jump_table_base_survives_a_call_that_flows_into_the_body() {
    // The bound check's other way out is a call that never returns: its
    // unreachable marker falls through into the body in the flow graph, but
    // that is no way in, so the body is entered from the branch only, with
    // r0 set.
    let m = module(
        &[
            word(0x04, 0, 0x1028), // 0x00 li r0, table
            word(0x0d, 1, 0),      // 0x04 cmpz r1
            branch(0x0e, 0, 3),    // 0x08 bz +3 -> 0x14
            branch(0x02, 0, 6),    // 0x0c bl 0x24, returns to 0x10
            word(0x08, 0, 0xffff), // 0x10 trap (unreachable)
            word(0x05, 0, 1),      // 0x14 add r0, r1
            word(0x0a, 0, 0),      // 0x18 ld r0, [r0]
            word(0x06, 0, 0),      // 0x1c br r0
            word(0x03, 0, 0),      // 0x20 ret
            word(0x03, 0, 0),      // 0x24 ret
        ],
        &(0x1000u64 + 0x20).to_le_bytes(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(a.functions[&BASE].tables[&(BASE + 0x1c)], [BASE + 0x20]);
}

#[test]
fn a_jump_table_body_with_a_second_way_in_takes_the_proven_range() {
    // Mono +0xc2760's shape: the bound check (cbz r1: index 0 only) jumps
    // to the body, but a second branch enters it with r1 in 1..3, so the
    // check's bound says nothing there; the masked index (0..3) gives the
    // table's 4 entries.
    let m = module(
        &[
            word(0x0f, 1, 3),      // 0x00 andi r1, 3
            branch(0x07, 1, 4),    // 0x04 cbz r1, +4 -> 0x14
            branch(0x07, 0, 3),    // 0x08 cbz r0, +3 -> 0x14 (r1 in 1..3)
            word(0x04, 0, 0),      // 0x0c li r0, 0
            word(0x03, 0, 0),      // 0x10 ret
            word(0x04, 0, 0x1040), // 0x14 li r0, table
            word(0x05, 1, 1),      // 0x18 add r1, r1
            word(0x05, 1, 1),      // 0x1c add r1, r1
            word(0x05, 1, 1),      // 0x20 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),      // 0x24 add r0, r1
            word(0x0a, 0, 0),      // 0x28 ld r0, [r0]
            word(0x06, 0, 0),      // 0x2c br r0
            word(0x03, 0, 0),      // 0x30 ret
            word(0x03, 0, 0),      // 0x34 ret
            word(0x03, 0, 0),      // 0x38 ret
            word(0x03, 0, 0),      // 0x3c ret
        ],
        &[0x30u64, 0x34, 0x38, 0x3c]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x2c)],
        [BASE + 0x30, BASE + 0x34, BASE + 0x38, BASE + 0x3c]
    );
}

#[test]
fn a_second_way_in_with_an_index_inside_the_bound_keeps_the_check() {
    // Mono +0x377cd9's shape: a jump into the body sets the index to a
    // constant the bound check allows, so the check's 3 entries hold for
    // both ways in.
    let table = BASE + 0x4c;
    let m = module(
        &[
            branch(0x07, 0, 17),           // 0x00 cbz r0, +17 -> 0x44
            word(0x04, 2, 0),              // 0x04 li r2, 0
            word(0x05, 2, 1),              // 0x08 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x0c addi r2, -3
            word(0x0d, 2, 0),              // 0x10 cmpz r2
            branch(0x0e, 0, 8),            // 0x14 bz +8 -> 0x34
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
            word(0x04, 1, 1),              // 0x44 li r1, 1
            branch(0x01, 0, -12),          // 0x48 b -> 0x18
        ],
        &[0x38u64, 0x3c, 0x40]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x38, BASE + 0x3c, BASE + 0x40]
    );
}

#[test]
fn a_second_way_in_through_its_own_check_is_bounded_by_it() {
    // Mono's memcpy shape: a second branch into the body checks the same
    // index itself (cbz r1: index 0), inside the bound check's 3 entries.
    let table = BASE + 0x44;
    let m = module(
        &[
            branch(0x07, 1, 6),            // 0x00 cbz r1, +6 -> 0x18
            word(0x04, 2, 0),              // 0x04 li r2, 0
            word(0x05, 2, 1),              // 0x08 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x0c addi r2, -3
            word(0x0d, 2, 0),              // 0x10 cmpz r2
            branch(0x0e, 0, 8),            // 0x14 bz +8 -> 0x34
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x05, 1, 1),              // 0x1c add r1, r1
            word(0x05, 1, 1),              // 0x20 add r1, r1
            word(0x05, 1, 1),              // 0x24 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),              // 0x28 add r0, r1
            word(0x0a, 0, 0),              // 0x2c ld r0, [r0]
            word(0x06, 0, 0),              // 0x30 br r0
            word(0x03, 0, 0),              // 0x34 ret
            word(0x03, 0, 0),              // 0x38 ret
            word(0x03, 0, 0),              // 0x3c ret
            word(0x03, 0, 0),              // 0x40 ret
        ],
        &[0x38u64, 0x3c, 0x40]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x30)],
        [BASE + 0x38, BASE + 0x3c, BASE + 0x40]
    );
}

#[test]
fn a_loop_counter_known_on_its_first_pass_is_still_the_index() {
    // Mono +0x3441ca's shape: the index starts as a constant, and the loop
    // that counts it up is reached only through the table's first entry.
    let table = BASE + 0x50;
    let m = module(
        &[
            word(0x04, 1, 0),              // 0x00 li r1, 0
            word(0x04, 2, 0),              // 0x04 li r2, 0
            word(0x05, 2, 1),              // 0x08 add r2, r1
            word(0x09, 2, (-3i16) as u16), // 0x0c addi r2, -3
            word(0x0d, 2, 0),              // 0x10 cmpz r2
            branch(0x0e, 0, 10),           // 0x14 bz +10 -> 0x3c
            word(0x04, 0, table as u16),   // 0x18 li r0, table
            word(0x04, 2, 0),              // 0x1c li r2, 0
            word(0x05, 2, 1),              // 0x20 add r2, r1
            word(0x05, 2, 2),              // 0x24 add r2, r2
            word(0x05, 2, 2),              // 0x28 add r2, r2
            word(0x05, 2, 2),              // 0x2c add r2, r2 (r2 = r1 * 8)
            word(0x05, 0, 2),              // 0x30 add r0, r2
            word(0x0a, 0, 0),              // 0x34 ld r0, [r0]
            word(0x06, 0, 0),              // 0x38 br r0
            word(0x03, 0, 0),              // 0x3c ret
            word(0x09, 1, 1),              // 0x40 addi r1, 1
            branch(0x01, 0, -16),          // 0x44 b -> 0x04
            word(0x03, 0, 0),              // 0x48 ret
            word(0x03, 0, 0),              // 0x4c ret
        ],
        &[0x40u64, 0x48, 0x4c]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(
        a.functions[&BASE].tables[&(BASE + 0x38)],
        [BASE + 0x40, BASE + 0x48, BASE + 0x4c]
    );
}

#[test]
fn a_jump_table_body_with_a_second_unbounded_way_in_is_refused() {
    // As above without the mask: nothing bounds r1 on the second way in.
    let m = module(
        &[
            word(0x00, 0, 0),      // 0x00 nop
            branch(0x07, 1, 4),    // 0x04 cbz r1, +4 -> 0x14
            branch(0x07, 0, 3),    // 0x08 cbz r0, +3 -> 0x14 (r1 anything)
            word(0x04, 0, 0),      // 0x0c li r0, 0
            word(0x03, 0, 0),      // 0x10 ret
            word(0x04, 0, 0x1040), // 0x14 li r0, table
            word(0x05, 1, 1),      // 0x18 add r1, r1
            word(0x05, 1, 1),      // 0x1c add r1, r1
            word(0x05, 1, 1),      // 0x20 add r1, r1 (r1 *= 8)
            word(0x05, 0, 1),      // 0x24 add r0, r1
            word(0x0a, 0, 0),      // 0x28 ld r0, [r0]
            word(0x06, 0, 0),      // 0x2c br r0
            word(0x03, 0, 0),      // 0x30 ret
            word(0x03, 0, 0),      // 0x34 ret
            word(0x03, 0, 0),      // 0x38 ret
            word(0x03, 0, 0),      // 0x3c ret
        ],
        &[0x30u64, 0x34, 0x38, 0x3c]
            .iter()
            .flat_map(|v| (BASE + v).to_le_bytes())
            .collect::<Vec<u8>>(),
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert!(!a.functions[&BASE].tables.contains_key(&(BASE + 0x2c)));
}

#[test]
fn progress_reports_every_entry_and_function_with_real_counts() {
    let m = module(
        &[
            word(0x04, 0, 1),
            word(0xff, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE, BASE + 12],
    );
    let mut seen = Vec::new();
    let a = discover_with(&Toy, &m, &mut |p| seen.push(p));
    assert_eq!(a, discover(&Toy, &m));
    let found: Vec<(usize, usize)> = seen
        .iter()
        .filter_map(|p| match p {
            Progress::Found { entries, explored } => Some((*entries, *explored)),
            Progress::Lifted { .. } => None,
        })
        .collect();
    assert_eq!(found, [(2, 1), (2, 2)]);
    let lifted: Vec<(usize, usize, usize)> = seen
        .iter()
        .filter_map(|p| match p {
            Progress::Lifted {
                done,
                total,
                unlifted,
            } => Some((*done, *total, *unlifted)),
            Progress::Found { .. } => None,
        })
        .collect();
    assert_eq!(lifted, [(1, 2, 1), (2, 2, 1)]);
    assert_eq!(a.failures(), 1);
}

#[test]
fn discover_more_returns_only_what_a_new_root_reaches() {
    let m = module(
        &[
            branch(0x02, 0, 4),
            word(0x03, 0, 0),
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x04, 1, 7),
            word(0x03, 0, 0),
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 16]);
    let known: BTreeMap<u64, EntryKind> = a.functions.values().map(|f| (f.entry, f.kind)).collect();
    let one = discover_more(&Toy, &m, &known, &[BASE + 8]);
    assert_eq!(entries(&one), [BASE + 8]);
    assert_eq!(
        one.functions[&(BASE + 8)].kind,
        EntryKind::Root(RootKind::Hint)
    );
    assert_eq!(one.functions[&(BASE + 8)].insts.len(), 2);
    let two = discover_more(&Toy, &m, &known, &[BASE + 24]);
    assert_eq!(entries(&two), [BASE + 24, BASE + 32]);
    assert_eq!(two.functions[&(BASE + 32)].kind, EntryKind::Called);
    assert_eq!(
        crate::outline_more_leaving(&Toy, &m, &known, &BTreeSet::new(), &[BASE + 24]),
        Layout::of(&two, Toy.granule()),
        "the outlines are those of the lifted functions"
    );
    assert!(
        discover_more(&Toy, &m, &known, &[BASE, BASE + 2])
            .functions
            .is_empty()
    );
}

#[test]
fn a_landing_pad_that_serves_a_call_joins_the_function() {
    let mut m = module(
        &[
            branch(0x02, 0, 3),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let plain = discover(&Toy, &m);
    assert!(!plain.functions[&BASE].insts.contains_key(&(BASE + 8)));
    m.pads = vec![Pad {
        site: BASE,
        len: 4,
        addr: BASE + 8,
    }];
    let a = discover(&Toy, &m);
    assert_eq!(entries(&a), [BASE, BASE + 12]);
    let f = &a.functions[&BASE];
    assert!(f.insts.contains_key(&(BASE + 8)));
    assert_eq!(f.pads, BTreeSet::from([BASE + 8]));
}

#[test]
fn a_pad_whose_site_is_in_no_function_is_ignored() {
    let mut m = module(&[word(0x03, 0, 0), word(0x03, 0, 0)], &[], &[BASE]);
    m.pads = vec![Pad {
        site: BASE + 0x100,
        len: 4,
        addr: BASE + 4,
    }];
    let a = discover(&Toy, &m);
    assert!(a.functions[&BASE].pads.is_empty());
    assert_eq!(a.functions[&BASE].insts.len(), 1);
}

#[test]
fn stack_frames_follow_the_stack_and_frame_pointers_across_calls() {
    let code = [
        word(0x09, 2, 0xFFC0),
        word(0x04, 0, 8),
        word(0x05, 0, 2),
        word(0x04, 1, 0x1234),
        word(0x0b, 1, 0),
        word(0x04, 1, 0x20),
        word(0x0c, 1, 0),
        word(0x09, 2, 8),
        word(0x03, 0, 0),
    ];
    let m = module(&code, &[], &[BASE]);
    let insts: BTreeMap<u64, Insn> = (0..code.len() as u64)
        .map(|k| {
            let pc = BASE + 4 * k;
            let b = Toy.lift(m.bytes_at(pc).expect("code"), pc).expect("lifts");
            (pc, Insn::Lifted(Arc::new(b)))
        })
        .collect();
    let frames = consts::stack_frames(
        &insts,
        &BTreeMap::new(),
        BASE,
        &Toy.preserved(),
        &BTreeSet::new(),
        (Reg(2), 64),
        &|_| None,
    );
    let v = 0x1234u64.to_le_bytes().to_vec();
    assert!(frames.slots(Reg(2), BASE + 0x10).is_empty());
    assert_eq!(
        frames.slots(Reg(2), BASE + 0x1c),
        BTreeMap::from([(8, v.clone())])
    );
    assert_eq!(
        frames.slots(Reg(2), BASE + 0x20),
        BTreeMap::from([(0, v.clone())])
    );
    assert_eq!(frames.slots(Reg(0), BASE + 0x14), BTreeMap::from([(0, v)]));
    let regs = frames.regs(BASE + 0x14);
    assert_eq!(regs.get(&Reg(1)), Some(&0x1234));
    assert!(!regs.contains_key(&Reg(0)));
    assert!(!regs.contains_key(&Reg(2)));
}

fn escapes_of(code: &[[u8; 4]], roots: &[u64]) -> escape::Escapes {
    let m = module(code, &[], roots);
    escape::return_escapes(&Toy, &m, &discover(&Toy, &m))
}

#[test]
fn a_call_to_a_function_that_saves_its_return_address_elsewhere_is_a_resume_point() {
    let e = escapes_of(
        &[
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x0b, 3, 1),
            word(0x03, 0, 0),
        ],
        &[BASE],
    );
    assert_eq!(e.resume_points, [(BASE, BASE + 4)]);
    assert!(e.continuations.is_empty());
}

#[test]
fn saving_the_return_address_in_the_functions_own_frame_is_not_an_escape() {
    let e = escapes_of(
        &[
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x0b, 3, 2),
            word(0x03, 0, 0),
        ],
        &[BASE],
    );
    assert_eq!(e, escape::Escapes::default());
}

#[test]
fn a_value_derived_from_the_return_address_counts_and_a_tail_call_inherits_the_escape() {
    let e = escapes_of(
        &[
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            branch(0x01, 0, 1),
            word(0x05, 1, 3),
            word(0x0b, 1, 0),
            word(0x03, 0, 0),
        ],
        &[BASE, BASE + 12],
    );
    assert_eq!(e.resume_points, [(BASE, BASE + 4)]);
}

#[test]
fn an_escaper_that_calls_an_escaper_has_a_continuation_and_its_caller_a_resume_point() {
    let e = escapes_of(
        &[
            word(0x0b, 3, 1),
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x0b, 3, 1),
            word(0x03, 0, 0),
            branch(0x02, 0, -5),
            word(0x03, 0, 0),
        ],
        &[BASE, BASE + 20],
    );
    assert_eq!(e.continuations, BTreeSet::from([BASE + 8]));
    assert_eq!(e.resume_points, [(BASE + 20, BASE + 24)]);
}

#[test]
fn applying_the_escapes_adds_the_pads() {
    let m = module(
        &[
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x0b, 3, 1),
            word(0x03, 0, 0),
        ],
        &[],
        &[BASE],
    );
    let mut a = discover(&Toy, &m);
    let e = escape::return_escapes(&Toy, &m, &a);
    escape::apply(&mut a, &e);
    assert_eq!(a.functions[&BASE].pads, BTreeSet::from([BASE + 4]));
}

#[test]
fn a_return_address_parked_in_a_register_across_a_call_still_escapes() {
    let e = escapes_of(
        &[
            branch(0x02, 0, 2),
            word(0x03, 0, 0),
            word(0x05, 1, 3),
            branch(0x02, 0, 3),
            word(0x0b, 1, 0),
            word(0x03, 0, 0),
            word(0x03, 0, 0),
        ],
        &[BASE],
    );
    assert_eq!(e.resume_points, [(BASE, BASE + 4)]);
}

#[test]
fn an_indirect_call_is_a_resume_point_when_an_escapers_address_is_taken() {
    let code = |imm: u16| {
        [
            word(0x04, 1, imm),
            word(0x0c, 1, 0),
            word(0x03, 0, 0),
            word(0x00, 0, 0),
            word(0x0b, 3, 1),
            word(0x03, 0, 0),
        ]
    };
    let e = escapes_of(&code(0x1010), &[BASE]);
    assert_eq!(e.resume_points, [(BASE, BASE + 8)]);
    let e = escapes_of(&code(0x1100), &[BASE, BASE + 16]);
    assert_eq!(e, escape::Escapes::default());
}

fn stack_writes_of(code: &[[u8; 4]]) -> stack::StackWrites {
    let m = module(code, &[], &[BASE]);
    stack::stack_writes(&Toy, &discover(&Toy, &m))
}

#[test]
fn adding_a_constant_to_the_stack_pointer_is_relative() {
    let w = stack_writes_of(&[word(0x09, 2, 0xfff0), word(0x09, 2, 16), word(0x03, 0, 0)]);
    assert_eq!(w.writes, 2);
    assert!(w.proven());
}

#[test]
fn a_stack_pointer_loaded_from_memory_is_not_proven() {
    let w = stack_writes_of(&[word(0x0a, 2, 1), word(0x03, 0, 0)]);
    assert_eq!(
        w.unproven,
        [stack::Unproven {
            function: BASE,
            at: BASE
        }]
    );
}

#[test]
fn adding_a_register_to_the_stack_pointer_is_not_proven() {
    let w = stack_writes_of(&[word(0x05, 2, 1), word(0x03, 0, 0)]);
    assert_eq!(w.unproven.len(), 1);
}

#[test]
fn a_constant_stack_pointer_is_not_proven() {
    let w = stack_writes_of(&[word(0x04, 2, 0x100), word(0x03, 0, 0)]);
    assert_eq!(w.unproven.len(), 1);
}

#[test]
fn a_loop_of_constant_steps_stays_relative() {
    let w = stack_writes_of(&[
        word(0x09, 2, 0xff00),
        word(0x0d, 1, 0),
        branch(0x0e, 0, -2),
        word(0x03, 0, 0),
    ]);
    assert!(w.proven());
}

#[test]
fn a_call_keeps_the_stack_pointer_and_a_callee_is_checked_on_its_own() {
    let w = stack_writes_of(&[
        word(0x09, 2, 0xfff0),
        branch(0x02, 0, 3),
        word(0x09, 2, 16),
        word(0x03, 0, 0),
        word(0x0a, 2, 1),
        word(0x03, 0, 0),
    ]);
    assert_eq!(
        w.unproven,
        [stack::Unproven {
            function: BASE + 16,
            at: BASE + 16
        }]
    );
}
/// A conditional computed transfer (`beqlr`: `select(cond, LR, next)`)
/// falls through to its constant arm, which is a successor in the function.
#[test]
fn a_conditional_computed_transfer_falls_through_to_its_constant_arm() {
    use relift_ir::{Builder, CmpOp, Exit, Flow, Next, Width};
    let mut b = Builder::new(Toy.regs(), Width::W64, 0x1000);
    let lr = b.get(Reg(1));
    let x = b.get(Reg(0));
    let zero = b.konst(Width::W64, 0);
    let cond = b.cmp(CmpOp::Eq, x, zero);
    let next = b.konst(Width::W64, 0x1004);
    let t = b.select(cond, lr, next);
    let blk = b.finish(
        4,
        Exit {
            next: Next::Dynamic(t),
            flow: Flow::Jump,
        },
    );
    assert_eq!(select_targets(&blk), [0x1004]);
    let m = module(&[word(0x03, 0, 0), word(0x03, 0, 0)], &[], &[0x1000]);
    let insn = Insn::Lifted(std::sync::Arc::new(blk));
    assert_eq!(
        successors(&m, &BTreeSet::from([0x1000]), 0x1000, &insn),
        [0x1004]
    );
    let plain = Toy.lift(&word(0x03, 0, 0), 0x1000).unwrap();
    assert!(select_targets(&plain).is_empty(), "no computed transfer");
}

/// A 32-bit guest lifted with 64-bit registers (PowerPC) truncates every
/// stack address to 32 bits, and its stores go through the address map as
/// I/O stores of kind Any: a store proven on the stack is still a slot; one
/// elsewhere (a device register) is not, and nothing is read from it.
#[test]
fn stack_frames_follow_a_truncated_stack_through_io_stores() {
    use relift_ir::{BinOp, Builder, Endian, Exit, Flow, IoKind, Next, Width};
    let regs = Toy.regs();
    let at = |k: u64| BASE + 4 * k;
    let jump = |k: u64| Exit {
        next: Next::Const(at(k + 1)),
        flow: Flow::Jump,
    };
    // sp = zext32(sp - 0x318); r1 = 0x8001C150 (stwu, lis/addi)
    let mut b = Builder::new(regs, Width::W32, at(0));
    let sp = b.get(Reg(2));
    let k = b.konst(Width::W64, 0x318);
    let d = b.bin(BinOp::Sub, sp, k);
    let t = b.trunc(d, Width::W32);
    let z = b.zext(t, Width::W64);
    b.set(Reg(2), z);
    let v = b.konst(Width::W64, 0x8001_C150);
    b.set(Reg(1), v);
    let i0 = b.finish(4, jump(0));
    // stw r1, 692(sp), through the address map
    let mut b = Builder::new(regs, Width::W32, at(1));
    let sp = b.get(Reg(2));
    let k = b.konst(Width::W64, 692);
    let a = b.add(sp, k);
    let a = b.trunc(a, Width::W32);
    let r1 = b.get(Reg(1));
    let r1 = b.trunc(r1, Width::W32);
    b.io_store(a, r1, Endian::Big, IoKind::Any);
    let i1 = b.finish(4, jump(1));
    // stw r1, 0xCC003004: a device register, never a slot
    let mut b = Builder::new(regs, Width::W32, at(2));
    let a = b.konst(Width::W32, 0xCC00_3004);
    let r1 = b.get(Reg(1));
    let r1 = b.trunc(r1, Width::W32);
    b.io_store(a, r1, Endian::Big, IoKind::Any);
    let i2 = b.finish(4, jump(2));
    let mut b = Builder::new(regs, Width::W32, at(3));
    let r = b.get(Reg(3));
    let r = b.trunc(r, Width::W32);
    let i3 = b.finish(
        4,
        Exit {
            next: Next::Dynamic(r),
            flow: Flow::Return,
        },
    );
    let insts: BTreeMap<u64, Insn> = [i0, i1, i2, i3]
        .into_iter()
        .enumerate()
        .map(|(k, b)| (at(k as u64), Insn::Lifted(Arc::new(b))))
        .collect();
    let frames = consts::stack_frames(
        &insts,
        &BTreeMap::new(),
        BASE,
        &Toy.preserved(),
        &BTreeSet::new(),
        (Reg(2), 32),
        &|_| None,
    );
    assert_eq!(
        frames.slots(Reg(2), at(3)),
        BTreeMap::from([(692, vec![0x80, 0x01, 0xC1, 0x50])])
    );
}
