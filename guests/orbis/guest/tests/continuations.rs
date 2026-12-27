use relift_orbis::{Program, discover};
use relift_orbis_formats::{
    elf::{PT_GNU_EH_FRAME, PT_LOAD, Segment},
    synth::{self, BASE, Spec},
};

#[test]
fn dispatch_address_is_distinct_from_reported_function() {
    let mut code = vec![
        0x0f, 0xb6, 0x0f, 0x48, 0x8d, 0x15, 0xf6, 0x3f, 0, 0, 0x4c, 0x03, 0x7f, 8, 0x48, 0x63,
        0x0c, 0x8a, 0x48, 1, 0xd1, 0xff, 0xe1, 0xff, 0xc0, 0xc3,
    ];
    code.resize(0x100, 0);
    let data = [23i32 - 0x4000, 25 - 0x4000, 0]
        .into_iter()
        .flat_map(i32::to_le_bytes)
        .collect::<Vec<_>>();
    let raw = synth::build_split(
        &Spec {
            code,
            ..Spec::default()
        },
        &data,
    );
    let mut p = Program::parse(&raw).unwrap();
    p.elf
        .segments
        .iter_mut()
        .find(|s| s.kind == PT_LOAD && s.vaddr == BASE + 0x4000)
        .unwrap()
        .flags = 4;
    let before = discover(&p);
    let a = p.entry();
    assert_eq!(before.unresolved, [a + 21]);

    let mut t = vec![1, 0x1b, 0xff, 0xff, 4, 0, 0, 0];
    let cie = t.len();
    t.extend_from_slice(&[
        16, 0, 0, 0, 0, 0, 0, 0, 1, 122, 82, 0, 1, 0x78, 16, 1, 0x1b, 0, 0, 0,
    ]);
    {
        let (addr, len) = (0i32, 26i32);
        t.extend_from_slice(&16u32.to_le_bytes());
        t.extend_from_slice(&((t.len() - cie) as u32).to_le_bytes());
        t.extend_from_slice(&(addr - (0x40 + t.len() as i32)).to_le_bytes());
        t.extend_from_slice(&len.to_le_bytes());
        t.extend_from_slice(&[0; 4]);
    }
    t.extend_from_slice(&[0; 4]);
    p.image[0x40..0x40 + t.len()].copy_from_slice(&t);
    p.elf.segments.push(Segment {
        kind: PT_GNU_EH_FRAME,
        flags: 4,
        vaddr: BASE + 0x40,
        offset: 0,
        filesz: 8,
        memsz: 8,
        align: 4,
    });
    let after = discover(&p);
    assert_eq!(after.unresolved, before.unresolved);
    assert_eq!(after.layout.functions[&a], before.layout.functions[&a]);
    assert_eq!(
        after.layout.functions.len(),
        before.layout.functions.len() + 2
    );
    let mut rows = 0;
    after.emit_c(&p, false, None, &mut |f| {
        for t in [a + 23, a + 25] {
            rows += f
                .text
                .matches(&format!("UINT64_C({t:#x}), UINT64_C({a:#x}), "))
                .count();
        }
    });
    assert_eq!(rows, 2);
}
