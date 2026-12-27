use relift_genesis::lift;
use relift_genesis_analyze::synth::Cart;

#[test]
fn emits_both_buses_from_a_driver_upload() {
    let mut cart = Cart::new();
    cart.vector(1, 0x400).words(
        0x400,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0x0000, 0x5000,
            0x43F9, 0x00A0, 0x0000, 0x303C, 0x0005, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0x0000, 0x00A1,
            0x1200, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x33FC, 0x0000, 0x00A1, 0x1100, 0x4E72, 0x2700,
        ],
    );
    cart.raw(0x5000, &[0x3e, 0x23, 0x32, 0x00, 0x40, 0x76]);
    let lifted = lift(&cart.bytes).unwrap();
    for cpu in ["main", "z80"] {
        let unit = lifted.units.iter().find(|u| u.dir == cpu).unwrap();
        assert!(unit.instructions >= 3);
        assert_eq!(unit.output.undefined, 0);
        let source = unit
            .output
            .files
            .iter()
            .map(|f| f.text.as_str())
            .collect::<String>();
        assert!(source.contains(&format!("md_{cpu}_write(")));
        assert!(source.contains(&format!("md_{cpu}_read(")));
        let has = |pc| {
            unit.output
                .files
                .iter()
                .flat_map(|f| &f.fns)
                .any(|f| f.0 == pc)
        };
        if cpu == "main" {
            assert!(has(0x400));
            assert!(has(relift_cpu_m68k::entry(0)));
            assert!(has(relift_cpu_m68k::autovector(6)));
        } else {
            assert!(has(0) && has(2) && has(5));
            assert!(has(relift_cpu_z80::Entry::Im1.addr()));
            assert!(source.contains("md_z80_check("));
        }
        assert!(lifted.program_c.contains(&format!("config->{cpu}_units")));
    }
}

#[test]
fn refuses_a_missing_reset_entry() {
    let mut cart = Cart::new();
    cart.vector(1, 0x10000);
    assert!(lift(&cart.bytes).unwrap_err().contains("reset"));
}
