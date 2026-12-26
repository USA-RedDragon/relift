//! Synthetic databases for the discovery tests, built from 68000 and ARM
//! instruction words; never app or game data.

use relift_palm_formats::app::{ARMC_UPPER, CODE, DATA};
use relift_palm_formats::synth::resources;
use relift_palm_formats::{Code0, Data0, Database, JumpEntry, JumpTable};

/// Big-endian bytes of 68000 instruction words.
#[must_use]
pub fn words(w: &[u16]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_be_bytes()).collect()
}

/// Little-endian bytes of ARM words.
#[must_use]
pub fn arm_words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// A `switch` on `d0` over three cases through a PC-relative table of
/// word offsets, at `base` of its segment: 38 bytes.
///
/// ```text
/// +0  cmp.w #2,d0             +16 dc.w 6,10,14
/// +4  bhi.s +34               +22 moveq #0,d0; rts
/// +6  add.w d0,d0             +26 moveq #1,d0; rts
/// +8  move.w 16(pc,d0.w),d0   +30 moveq #2,d0; rts
/// +12 jmp 16(pc,d0.w)         +34 moveq #-1,d0; rts
/// ```
#[must_use]
pub fn switch() -> Vec<u16> {
    vec![
        0xB07C, 0x0002, 0x621C, 0xD040, 0x303B, 0x0006, 0x4EFB, 0x0002, 0x0006, 0x000A, 0x000E,
        0x7000, 0x4E75, 0x7001, 0x4E75, 0x7002, 0x4E75, 0x70FF, 0x4E75,
    ]
}

/// The offset of [`switch`] in `code 1` of [`patterns`].
pub const SWITCH_AT: u32 = 0x2C;

/// `code 1` of [`patterns`].
///
/// ```text
/// 0x00 jsr 42(a5)            jump table entry 1: code 2 + 0
/// 0x04 bsr.w 0x0E
/// 0x08 jsr 0x2C(pc)          the switch
/// 0x0C rts
/// 0x0E lea 0x28(pc),a0       the event handler
/// 0x12 move.l a0,-(sp)
/// 0x14 move.l a2,-(sp)
/// 0x16 trap #15; FrmSetEventHandler
/// 0x1A addq.l #8,sp
/// 0x1C trap #15; EvtGetEvent
/// 0x20 movea.l -4(a5),a0     a code pointer in the globals
/// 0x24 jsr (a0)              not resolved: a stop
/// 0x26 rts
/// 0x28 moveq #1,d0; rts      the event handler
/// 0x2C the switch
/// ```
#[must_use]
pub fn patterns_code1() -> Vec<u8> {
    let mut w = vec![
        0x4EAD, 0x002A, 0x6100, 0x0008, 0x4EBA, 0x0022, 0x4E75, 0x41FA, 0x0018, 0x2F08, 0x2F0A,
        0x4E4F, 0xA19F, 0x508F, 0x4E4F, 0xA11D, 0x206D, 0xFFFC, 0x4E90, 0x4E75, 0x7001, 0x4E75,
    ];
    w.extend(switch());
    words(&w)
}

/// `code 2` of [`patterns`]: two routines, `moveq #3,d0; rts` at 0 and
/// `moveq #4,d0; rts` at 4, then `rts` padding no entry reaches.
#[must_use]
pub fn patterns_code2() -> Vec<u8> {
    words(&[0x7003, 0x4E75, 0x7004, 0x4E75, 0x4E75, 0x4E75])
}

/// The `code 0` of [`patterns`]: entry 0 unloaded to `code 1` + 0, entry
/// 1 unloaded to `code 2` + 0, entry 2 in the loaded form to `code 2` + 4.
#[must_use]
pub fn patterns_code0() -> Code0 {
    Code0 {
        above_a5: 56,
        below_a5: 16,
        jump_table: Some(JumpTable {
            a5_offset: 32,
            entries: vec![
                JumpEntry::Unloaded {
                    offset: 0,
                    segment: 1,
                },
                JumpEntry::Unloaded {
                    offset: 0,
                    segment: 2,
                },
                JumpEntry::Loaded {
                    segment: 2,
                    target: 4,
                },
            ],
            trailer: Vec::new(),
        }),
    }
}

/// An application with every 68k pattern discovery resolves, and one it
/// lists as unresolved: a call through a code pointer in the globals,
/// whose relocation `data 0` holds in its unpublished cross-reference
/// section.
#[must_use]
pub fn patterns() -> Database {
    let code0 = patterns_code0().to_bytes();
    let data0 = Data0::build(&[(-4, &[0, 0, 0, 0x28])], &[0; 8]).to_bytes();
    resources(
        "Patterns",
        b"appl",
        b"rlPa",
        &[
            (&CODE.0, 0, &code0),
            (&CODE.0, 1, &patterns_code1()),
            (&CODE.0, 2, &patterns_code2()),
            (&DATA.0, 0, &data0),
        ],
    )
}

/// `code 1` of [`library`]: the install routine stores the dispatch table
/// in the `SysLibTblEntryType` it is given, then the table (name offset,
/// four entry offsets, each to a `jmp`), the routines and the name.
///
/// ```text
/// 0x00 movea.l 6(sp),a0      the SysLibTblEntryType
/// 0x04 lea 0x10(pc),a1       the dispatch table
/// 0x08 move.l a1,(a0)
/// 0x0A moveq #0,d0
/// 0x0C rts
/// 0x0E nop
/// 0x10 dc.w 0x22,0x0A,0x0E,0x12,0x16    name, open, close, sleep, wake
/// 0x1A jmp 0x2E(pc) ... 0x26 jmp 0x2E(pc)
/// 0x2A moveq #0,d0; rts      sleep and wake
/// 0x2E moveq #0,d0; rts      open and close
/// 0x32 "Lb\0\0"
/// ```
#[must_use]
pub fn library_code1() -> Vec<u8> {
    words(&[
        0x206F, 0x0006, 0x43FA, 0x000A, 0x2089, 0x7000, 0x4E75, 0x4E71, 0x0022, 0x000A, 0x000E,
        0x0012, 0x0016, 0x4EFA, 0x0012, 0x4EFA, 0x000E, 0x4EFA, 0x0006, 0x4EFA, 0x0002, 0x7000,
        0x4E75, 0x7000, 0x4E75, 0x4C62, 0x0000,
    ])
}

/// A shared library (`libr`) with a four-entry dispatch table.
#[must_use]
pub fn library() -> Database {
    resources("Lib", b"libr", b"rlLb", &[(&CODE.0, 1, &library_code1())])
}

/// The `ARMC 1` of [`arm_app`]: a PNOlet entered in ARM state at 0.
///
/// ```text
/// 0x00 push {r4,lr}
/// 0x04 mov r4,r2             call68KFuncP
/// 0x08 bl 0x20
/// 0x0C blx 0x28              Thumb
/// 0x10 blx r4                a call back to 68k: not resolved
/// 0x14 pop {r4,pc}
/// 0x18 .word 0, 0
/// 0x20 mov r0,#1; bx lr
/// 0x28 movs r0,#2; bx lr     Thumb
/// ```
#[must_use]
pub fn pnolet() -> Vec<u8> {
    let mut b = arm_words(&[
        0xE92D_4010,
        0xE1A0_4002,
        0xEB00_0004,
        0xFA00_0005,
        0xE12F_FF34,
        0xE8BD_8010,
        0,
        0,
        0xE3A0_0001,
        0xE12F_FF1E,
    ]);
    b.extend_from_slice(&0x2002u16.to_le_bytes());
    b.extend_from_slice(&0x4770u16.to_le_bytes());
    b
}

/// An application whose `code 1` calls `PceNativeCall` with `ARMC 1`.
///
/// ```text
/// 0x00 pea 0.w
/// 0x04 move.l a3,-(sp)       the locked ARMC 1
/// 0x06 trap #15; PceNativeCall
/// 0x0A addq.l #8,sp
/// 0x0C rts
/// ```
#[must_use]
pub fn arm_app() -> Database {
    let code1 = words(&[0x4878, 0x0000, 0x2F0B, 0x4E4F, 0xA45A, 0x508F, 0x4E75]);
    resources(
        "Native",
        b"appl",
        b"rlNa",
        &[(&CODE.0, 1, &code1), (&ARMC_UPPER.0, 1, &pnolet())],
    )
}
