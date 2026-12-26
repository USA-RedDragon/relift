//! The system trap words and their names, from the coverage table
//! `docs/coverage/palm/traps.tsv` (Palm OS SDK `CoreTraps.h`), and what
//! discovery knows about some of them: the traps that take a code pointer
//! and the traps that never come back.

use std::collections::BTreeMap;
use std::sync::OnceLock;

const TABLE: &str = include_str!("../../../../docs/coverage/palm/traps.tsv");

/// The first library trap word: `0xA800` plus the library's entry index,
/// called with the library's `refNum` as the first argument.
pub const LIBRARY_BASE: u16 = 0xA800;

/// `FrmSetEventHandler(FormType *, FormEventHandlerType *)`.
pub const FRM_SET_EVENT_HANDLER: u16 = 0xA19F;
/// `LstSetDrawFunction(ListType *, ListDrawDataFuncPtr)`.
pub const LST_SET_DRAW_FUNCTION: u16 = 0xA1B0;
/// `TblSetCustomDrawProcedure(TableType *, Int16, TableDrawItemFuncPtr)`.
pub const TBL_SET_CUSTOM_DRAW_PROCEDURE: u16 = 0xA1D5;
/// `TblSetLoadDataProcedure(TableType *, Int16, TableLoadDataFuncPtr)`.
pub const TBL_SET_LOAD_DATA_PROCEDURE: u16 = 0xA1D8;
/// `TblSetSaveDataProcedure(TableType *, Int16, TableSaveDataFuncPtr)`.
pub const TBL_SET_SAVE_DATA_PROCEDURE: u16 = 0xA1D9;
/// `AlmSetAlarm(UInt16 cardNo, LocalID dbID, ...)`: with `cardNo`
/// `almProcAlarmCardNo` (0x8000, the `AlmSetProcAlarm` macro) `dbID` is a
/// procedure.
pub const ALM_SET_ALARM: u16 = 0xA238;
/// `SysNotifyRegister(UInt16, LocalID, UInt32, SysNotifyProcPtr, ...)`.
pub const SYS_NOTIFY_REGISTER: u16 = 0xA353;
/// `FrmSetGadgetHandler(FormType *, UInt16, FormGadgetHandlerType *)`.
pub const FRM_SET_GADGET_HANDLER: u16 = 0xA3D8;
/// `PceNativeCall(NativeFuncType *, void *)`: the ARM entry.
pub const PCE_NATIVE_CALL: u16 = 0xA45A;
/// `SndStreamCreate(SndStreamRef *, Int8, UInt32, Int16, Int8,
/// SndStreamBufferCallback, void *, UInt32, Boolean armNative)`.
pub const SND_STREAM_CREATE: u16 = 0xA45B;
/// `SysReset()`: resets the device.
pub const SYS_RESET: u16 = 0xA08C;
/// `ErrThrow(Int32)`: jumps to the innermost `ErrTry` handler.
pub const ERR_THROW: u16 = 0xA087;

/// The almProcAlarmCardNo value of `AlmSetProcAlarm`.
pub const ALM_PROC_ALARM_CARD_NO: u16 = 0x8000;

/// What a trap does with a code pointer argument.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Callback {
    /// The trap word.
    pub trap: u16,
    /// The stack offset of the pointer at the trap (arguments pushed right
    /// to left, 16-bit ones as 2 bytes).
    pub offset: u32,
    /// A 16-bit argument that must hold a value for the pointer to be
    /// code: its offset and value.
    pub when: Option<(u32, u16)>,
    /// The pointer is ARM code (`PceNativeCall`).
    pub arm: bool,
}

/// The traps that register 68k code.
///
/// coverage: palm/traps A19F A1B0 A1D5 A1D8 A1D9 A238 A353 A3D8 A45A A45B
pub const CALLBACKS: [Callback; 10] = [
    cb(FRM_SET_EVENT_HANDLER, 4),
    cb(LST_SET_DRAW_FUNCTION, 4),
    cb(TBL_SET_CUSTOM_DRAW_PROCEDURE, 6),
    cb(TBL_SET_LOAD_DATA_PROCEDURE, 6),
    cb(TBL_SET_SAVE_DATA_PROCEDURE, 6),
    Callback {
        trap: ALM_SET_ALARM,
        offset: 2,
        when: Some((0, ALM_PROC_ALARM_CARD_NO)),
        arm: false,
    },
    cb(SYS_NOTIFY_REGISTER, 10),
    cb(FRM_SET_GADGET_HANDLER, 6),
    Callback {
        trap: PCE_NATIVE_CALL,
        offset: 0,
        when: None,
        arm: true,
    },
    Callback {
        trap: SND_STREAM_CREATE,
        offset: 14,
        when: Some((26, 0)),
        arm: false,
    },
];

const fn cb(trap: u16, offset: u32) -> Callback {
    Callback {
        trap,
        offset,
        when: None,
        arm: false,
    }
}

/// The callback rule of `trap`, if any.
#[must_use]
pub fn callback(trap: u16) -> Option<Callback> {
    CALLBACKS.iter().copied().find(|c| c.trap == trap)
}

/// Whether `trap` never returns to the instruction after it: `SysReset`
/// restarts the device and `ErrThrow` long-jumps to a handler set by
/// `ErrTry`, whose code the walk reaches from the `ErrTry` site.
///
/// coverage: palm/traps A08C A087
#[must_use]
pub fn no_return(trap: u16) -> bool {
    trap == SYS_RESET || trap == ERR_THROW
}

fn table() -> &'static BTreeMap<u16, (&'static str, &'static str)> {
    static T: OnceLock<BTreeMap<u16, (&'static str, &'static str)>> = OnceLock::new();
    T.get_or_init(|| {
        TABLE
            .lines()
            .filter(|l| !l.starts_with('#') && !l.starts_with("id\t"))
            .filter_map(|l| {
                let mut f = l.split('\t');
                let id = u16::from_str_radix(f.next()?, 16).ok()?;
                Some((id, (f.next()?, f.next()?)))
            })
            .collect()
    })
}

/// The name of system trap `trap` (`FrmSetEventHandler`), if it has one.
#[must_use]
pub fn name(trap: u16) -> Option<&'static str> {
    table().get(&trap).map(|t| t.0)
}

/// The manager of system trap `trap` (`Frm`), if it has a name.
#[must_use]
pub fn group(trap: u16) -> Option<&'static str> {
    table().get(&trap).map(|t| t.1)
}

/// The number of named system traps.
#[must_use]
pub fn count() -> usize {
    table().len()
}
