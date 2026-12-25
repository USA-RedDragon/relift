use relift_cpu_x86::lift::{LiftError, PORT_IN, PORT_OUT, lift_bytes, lift_bytes_sys};
use relift_cpu_x86::regs;
use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};

#[derive(Default)]
struct Ports {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Ports {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(match name {
            PORT_IN => 0x1234_5678,
            _ => 0,
        })
    }
}

fn exec(code: &[u8], eax: u32, edx: u32) -> (State, Ports, u32) {
    let mut buf = code.to_vec();
    buf.resize(16, 0x90);
    let l = lift_bytes_sys(&buf, 0x1000).unwrap_or_else(|e| panic!("{code:02x?}: {e}"));
    let mut st = State::new(regs::regs().len());
    st.regs[regs::EAX.index()] = u128::from(eax);
    st.regs[regs::EDX.index()] = u128::from(edx);
    st.regs[regs::ESP.index()] = 0x100;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x200],
    };
    let mut p = Ports::default();
    run(&l.block, &mut st, &mut mem, &mut p).expect("runs");
    (st, p, l.len)
}

#[test]
fn port_input_reads_the_guest_layer_at_every_width() {
    for (code, port, w, len, want) in [
        (&[0xE4, 0x60][..], 0x60, 8, 2, 0xAAAA_AA78u32),
        (&[0x66, 0xE5, 0x61][..], 0x61, 16, 3, 0xAAAA_5678),
        (&[0xE5, 0x62][..], 0x62, 32, 2, 0x1234_5678),
        (&[0xEC][..], 0xCF8, 8, 1, 0xAAAA_AA78),
        (&[0x66, 0xED][..], 0xCF8, 16, 2, 0xAAAA_5678),
        (&[0xED][..], 0xCF8, 32, 1, 0x1234_5678),
    ] {
        let (st, p, n) = exec(code, 0xAAAA_AAAA, 0xFFFF_0CF8);
        assert_eq!(n, len, "{code:02x?}");
        assert_eq!(p.calls, vec![(PORT_IN, vec![port, w])], "{code:02x?}");
        assert_eq!(st.regs[regs::EAX.index()], u128::from(want), "{code:02x?}");
    }
}

#[test]
fn port_output_writes_the_guest_layer_at_every_width() {
    for (code, port, w, len, v) in [
        (&[0xE6, 0x80][..], 0x80, 8, 2, 0xEF),
        (&[0x66, 0xE7, 0x81][..], 0x81, 16, 3, 0xBEEF),
        (&[0xE7, 0x82][..], 0x82, 32, 2, 0xDEAD_BEEF),
        (&[0xEE][..], 0xCFC, 8, 1, 0xEF),
        (&[0x66, 0xEF][..], 0xCFC, 16, 2, 0xBEEF),
        (&[0xEF][..], 0xCFC, 32, 1, 0xDEAD_BEEF),
    ] {
        let (_, p, n) = exec(code, 0xDEAD_BEEF, 0x0000_0CFC);
        assert_eq!(n, len, "{code:02x?}");
        assert_eq!(p.calls, vec![(PORT_OUT, vec![port, v, w])], "{code:02x?}");
    }
}

#[test]
fn the_user_set_still_has_no_port_io() {
    let mut buf = vec![0xEC];
    buf.resize(16, 0x90);
    assert!(lift_bytes(&buf, 0x1000).is_err());
}

#[test]
fn the_system_profile_refuses_sse2() {
    for code in [
        &[0x66, 0x0F, 0xEF, 0xC1][..],
        &[0xF2, 0x0F, 0x58, 0xC1],
        &[0x0F, 0xAE, 0xF0],
        &[0x66, 0x0F, 0x38, 0x00, 0xC1],
        &[0xC5, 0xF8, 0x58, 0xC1],
    ] {
        let mut buf = code.to_vec();
        buf.resize(16, 0x90);
        assert!(
            matches!(
                lift_bytes_sys(&buf, 0x1000),
                Err(LiftError::NotInProfile(..))
            ),
            "{code:02x?}"
        );
    }
    for code in [
        &[0x0F, 0x58, 0xC1][..],
        &[0xF3, 0x0F, 0x58, 0xC1],
        &[0x0F, 0xAE, 0xF8],
    ] {
        let mut buf = code.to_vec();
        buf.resize(16, 0x90);
        assert!(lift_bytes_sys(&buf, 0x1000).is_ok(), "{code:02x?}");
    }
}

fn sys_calls(code: &[u8], eax: u32) -> (State, Vec<(&'static str, Vec<u128>)>, relift_ir::Exit) {
    let mut buf = code.to_vec();
    buf.resize(16, 0x90);
    let l = lift_bytes_sys(&buf, 0x1000).unwrap_or_else(|e| panic!("{code:02x?}: {e}"));
    let mut st = State::new(regs::regs().len());
    st.regs[regs::EAX.index()] = u128::from(eax);
    st.regs[regs::ECX.index()] = 0x174;
    st.regs[regs::EDX.index()] = 0x11;
    st.regs[regs::ESP.index()] = 0x100;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x200],
    };
    mem.bytes[0x100..0x10C].copy_from_slice(&[0x00, 0x20, 0, 0, 0x08, 0, 0, 0, 0x02, 0x02, 0, 0]);
    let mut p = Ports::default();
    run(&l.block, &mut st, &mut mem, &mut p).expect("runs");
    (st, p.calls, l.block.exit)
}

#[test]
fn privileged_instructions_call_the_guest_layer() {
    use relift_cpu_x86::lift::{RDMSR, SYS, WRMSR, sys};
    let has = |code: &[u8], name: &str, op: Option<u32>| {
        let (_, calls, _) = sys_calls(code, 0x40);
        assert!(
            calls
                .iter()
                .any(|(n, a)| *n == name && op.is_none_or(|o| a[0] == u128::from(o))),
            "{code:02x?}: {calls:?}"
        );
    };
    has(&[0x0F, 0x32], RDMSR, None);
    has(&[0x0F, 0x30], WRMSR, None);
    has(&[0x0F, 0x20, 0xD8], SYS, Some(sys::READ_CR));
    has(&[0x0F, 0x22, 0xC0], SYS, Some(sys::WRITE_CR));
    has(&[0xF4], SYS, Some(sys::HLT));
    has(&[0x0F, 0x01, 0x38], SYS, Some(sys::INVLPG));
    has(&[0x0F, 0x01, 0x10], SYS, Some(sys::WRITE_DT));
    has(&[0x0F, 0x01, 0x18], SYS, Some(sys::WRITE_DT));
    has(&[0x0F, 0x01, 0x00], SYS, Some(sys::READ_DT));
    has(&[0x0F, 0x01, 0x20], SYS, Some(sys::READ_CR));
    has(&[0x0F, 0x01, 0xF0], SYS, Some(sys::WRITE_CR));
    for code in [
        &[0x0F, 0x01, 0x00][..],
        &[0x0F, 0x01, 0x10],
        &[0x0F, 0x01, 0x18],
    ] {
        let (_, calls, _) = sys_calls(code, 0x40);
        assert!(
            !calls
                .iter()
                .any(|(n, a)| *n == SYS && a[0] == u128::from(sys::INVLPG)),
            "{code:02x?}: {calls:?}"
        );
    }
    has(&[0xEA, 0x00, 0x20, 0, 0, 0x08, 0], SYS, Some(sys::FAR));
    has(&[0xCB], SYS, Some(sys::FAR));
    has(&[0xCF], SYS, Some(sys::FAR));
}

#[test]
fn far_transfers_on_the_flat_machine_are_jumps() {
    let (st, _, exit) = sys_calls(&[0xEA, 0x00, 0x20, 0, 0, 0x08, 0], 0);
    assert_eq!(exit.next, relift_ir::Next::Const(0x2000));
    assert_eq!(st.regs[regs::seg(1).index()], 0x08);
    let (st, _, _) = sys_calls(&[0xCB], 0);
    assert_eq!(st.regs[regs::ESP.index()], 0x108);
    assert_eq!(st.regs[regs::seg(1).index()], 0x08);
    let (st, _, _) = sys_calls(&[0xCF], 0);
    assert_eq!(st.regs[regs::ESP.index()], 0x10C);
    assert_eq!(st.regs[regs::IF.index()], 1);
}

#[test]
fn cli_sti_wbinvd_and_segment_pushes_lift_with_real_semantics() {
    let (st, calls, _) = sys_calls(&[0xFA], 0);
    assert!(calls.is_empty());
    assert_eq!(st.regs[regs::IF.index()], 0);
    let (st, _, _) = sys_calls(&[0xFB], 0);
    assert_eq!(st.regs[regs::IF.index()], 1);
    let (_, calls, _) = sys_calls(&[0x0F, 0x09], 0);
    assert!(calls.is_empty());
    for code in [0x06u8, 0x0E, 0x16, 0x1E] {
        let (st, _, _) = sys_calls(&[code], 0);
        assert_eq!(st.regs[regs::ESP.index()], 0xFC, "{code:02x}");
    }
}

#[test]
fn enter_and_aam_lift() {
    let (st, _, _) = sys_calls(&[0xC8, 0x10, 0x00, 0x00], 0);
    assert_eq!(st.regs[regs::ESP.index()], 0xFC - 0x10);
    assert_eq!(st.regs[regs::EBP.index()], 0xFC);
    let (st, _, _) = sys_calls(&[0xD4, 0x0A], 47);
    assert_eq!(st.regs[regs::EAX.index()] & 0xFFFF, 0x0407);
    let mut buf = vec![0xC8, 0x10, 0x00, 0x02];
    buf.resize(16, 0x90);
    assert!(lift_bytes_sys(&buf, 0x1000).is_err());
}
