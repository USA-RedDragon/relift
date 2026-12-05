//! The DOL reader on a DOL built by devkitPPC (`tests/prog`)
//! and on hand-made headers.

use relift_gc_formats::dol::{Dol, Error, HEADER_SIZE};

const UART: &[u8] = include_bytes!("prog/uart.dol");

#[test]
fn reads_the_devkitppc_dol() {
    let d = Dol::parse(UART).expect("a DOL");
    assert_eq!(d.entry, 0x8000_3100);
    // One text section from the entry, one data section after it.
    let s = d.sections[0];
    assert!(s.text && s.addr == 0x8000_3100);
    assert!(!d.sections[1].text && d.sections[1].addr >= s.addr + s.size);
    assert!(d.sections.iter().all(|s| s.size % 32 == 0));
    let code = d.bytes(UART, &s);
    // _start: lis r1, 0x816f
    assert_eq!(&code[..4], &[0x3c, 0x20, 0x81, 0x6f]);
}

fn header() -> Vec<u8> {
    let mut f = vec![0u8; HEADER_SIZE + 0x40];
    let put =
        |f: &mut Vec<u8>, off: usize, v: u32| f[off..off + 4].copy_from_slice(&v.to_be_bytes());
    put(&mut f, 0, HEADER_SIZE as u32); // text 0 offset
    put(&mut f, 0x48, 0x8000_3100); // text 0 address
    put(&mut f, 0x90, 0x20); // text 0 size
    put(&mut f, 0x1C, (HEADER_SIZE + 0x20) as u32); // data 0 offset
    put(&mut f, 0x64, 0x8000_4000); // data 0 address
    put(&mut f, 0xAC, 0x20); // data 0 size
    put(&mut f, 0xD8, 0x8000_5000);
    put(&mut f, 0xDC, 0x100);
    put(&mut f, 0xE0, 0x8000_3104);
    f
}

#[test]
fn reads_a_made_header() {
    let d = Dol::parse(&header()).expect("a DOL");
    assert_eq!(d.sections.len(), 2);
    assert!(!d.sections[1].text);
    assert_eq!(
        (d.bss_addr, d.bss_size, d.entry),
        (0x8000_5000, 0x100, 0x8000_3104)
    );
}

#[test]
fn refuses_broken_files() {
    assert_eq!(Dol::parse(&[0; 16]), Err(Error::Short(16)));
    let mut f = header();
    f[0xE0..0xE4].copy_from_slice(&0x8000_4000u32.to_be_bytes());
    assert_eq!(Dol::parse(&f), Err(Error::EntryOutsideText(0x8000_4000)));
    let mut f = header();
    f[0x64..0x68].copy_from_slice(&0x8000_3110u32.to_be_bytes());
    assert_eq!(
        Dol::parse(&f),
        Err(Error::Overlap(0x8000_3100, 0x8000_3110))
    );
    let mut f = header();
    f[0xAC..0xB0].copy_from_slice(&0x1000u32.to_be_bytes());
    assert_eq!(
        Dol::parse(&f),
        Err(Error::SectionOutside {
            text: false,
            slot: 0
        })
    );
}
