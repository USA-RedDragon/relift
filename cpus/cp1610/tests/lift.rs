//! The lifter's own rules: lengths, the SDBD block pair, the jump forms,
//! the entries and which instructions an interrupt may follow.

use relift_cpu_cp1610::{
    DBD, Entry, Group, LiftError, Options, interruptible, lift::has_template, lift_words,
};
use relift_ir::{AddrClass, Flow, IoMap, Next, Op};

fn opts() -> Options {
    Options::new(IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    })
}

#[test]
fn every_decle_has_a_template() {
    for code in 0..0x400u16 {
        assert_eq!(
            has_template(Group::Base, code),
            code != 0x004,
            "{code:#05x}"
        );
    }
    for code in 0x280..0x400u16 {
        assert!(has_template(Group::Double, code), "{code:#05x}");
    }
    for code in 0..16 {
        assert!(has_template(Group::Jump, code), "{code}");
    }
}

#[test]
fn lengths() {
    let len = |w: &[u16]| lift_words(w, 0x5000, &opts()).map(|l| l.len);
    assert_eq!(len(&[0x0B8, 0, 0]), Ok(1));
    assert_eq!(len(&[0x2B8, 0x1234, 0]), Ok(2));
    assert_eq!(len(&[0x240, 0x0100, 0]), Ok(2));
    assert_eq!(len(&[0x278, 0, 0]), Ok(2));
    assert_eq!(len(&[0x200, 5, 0]), Ok(2));
    assert_eq!(len(&[0x004, 0x0118, 0x0200]), Ok(3));
    assert_eq!(
        len(&[0x004]).err(),
        Some(LiftError::Decode(relift_cpu_cp1610::DecodeError::Short))
    );
}

#[test]
fn sdbd_exits_to_the_prefixed_block() {
    let l = lift_words(&[0x001, 0x2B8, 0x34, 0x12], 0x5000, &opts()).unwrap();
    assert_eq!(l.block.exit.next, Next::Const(DBD | 0x5001));
    assert!(!l.interruptible);
    assert!(!l.block.insts.iter().any(|i| matches!(i.op, Op::Sync)));
    let d = lift_words(&[0x2B8, 0x34, 0x12], DBD | 0x5001, &opts()).unwrap();
    assert_eq!(d.len, 3);
    assert_eq!(d.block.pc, DBD | 0x5001);
}

#[test]
fn jumps() {
    let l = lift_words(&[0x004, 0x0118, 0x0200], 0x5000, &opts()).unwrap();
    assert_eq!(l.block.exit.next, Next::Const(0x1A00));
    assert_eq!(l.block.exit.flow, Flow::Call { ret: 0x5003 });
    let j = lift_words(&[0x004, 0x0318, 0x0200], 0x5000, &opts()).unwrap();
    assert_eq!(j.block.exit.flow, Flow::Jump);
    let r = lift_words(&[0x0AF, 0, 0], 0x5000, &opts()).unwrap();
    assert_eq!(r.block.exit.flow, Flow::Return);
}

#[test]
fn entries() {
    let i = lift_words(&[], Entry::Interrupt.addr(), &opts()).unwrap();
    assert_eq!(i.block.exit.next, Next::Const(0x1004));
    let r = lift_words(&[], Entry::Reset.addr(), &opts()).unwrap();
    assert_eq!(r.block.exit.next, Next::Const(0x1000));
}

#[test]
fn interruptibility_is_a_template_fact() {
    let not: Vec<u16> = [0x001, 0x002, 0x003, 0x005, 0x006, 0x007]
        .into_iter()
        .chain(0x040..0x080)
        .chain(0x240..0x280)
        .collect();
    for code in 0..0x400u16 {
        if code == 0x004 {
            continue;
        }
        assert_eq!(
            interruptible(Group::Base, code),
            !not.contains(&code),
            "{code:#05x}"
        );
    }
    for code in 0..16 {
        assert!(interruptible(Group::Jump, code));
    }
}
