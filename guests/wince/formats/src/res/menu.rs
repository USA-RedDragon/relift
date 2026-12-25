//! Menu templates: the standard form and `MENUEX`, popups nested.

use super::Error;
use super::reader::Reader;

pub const MF_GRAYED: u32 = 0x01;
pub const MF_DISABLED: u32 = 0x02;
pub const MF_CHECKED: u32 = 0x08;
pub const MF_POPUP: u32 = 0x10;
pub const MF_MENUBARBREAK: u32 = 0x20;
pub const MF_MENUBREAK: u32 = 0x40;
pub const MF_END: u32 = 0x80;
const MFR_POPUP: u16 = 0x01;
const MFR_END: u16 = 0x80;
const MAX_DEPTH: usize = 32;
const MAX_ITEMS: usize = 1 << 16;

/// One menu item. `flags` holds the item options (the type word of the
/// extended form) without the popup and end markers; `popup` holds the items
/// of a popup.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuItem {
    pub flags: u32,
    pub state: u32,
    pub id: u32,
    pub help_id: u32,
    pub text: String,
    pub popup: Option<Vec<MenuItem>>,
}

impl MenuItem {
    /// Whether the item is a separator.
    #[must_use]
    pub fn is_separator(&self) -> bool {
        self.popup.is_none() && self.id == 0 && self.text.is_empty() && self.flags == 0
    }
}

/// A decoded menu.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Menu {
    pub extended: bool,
    pub help_id: u32,
    pub items: Vec<MenuItem>,
}

/// Decodes a menu template.
///
/// coverage: wince/resources menu.std menu.ex
///
/// # Errors
/// [`Error::Unsupported`] for a version other than 0 or 1,
/// [`Error::Truncated`], [`Error::Limit`] for nesting deeper than 32 or more
/// than 65536 items.
pub fn parse(data: &[u8]) -> Result<Menu, Error> {
    let mut r = Reader::new(data, "menu template");
    let version = r.u16()?;
    let offset = usize::from(r.u16()?);
    let mut count = 0;
    match version {
        0 => {
            r.skip(offset)?;
            let items = std_items(&mut r, 0, &mut count)?;
            Ok(Menu {
                extended: false,
                help_id: 0,
                items,
            })
        }
        1 => {
            let help_id = r.u32()?;
            r.pos = 4usize.saturating_add(offset).max(8);
            if r.pos > r.len() {
                return Err(r.truncated());
            }
            let items = ex_items(&mut r, 0, &mut count)?;
            Ok(Menu {
                extended: true,
                help_id,
                items,
            })
        }
        v => Err(Error::Unsupported {
            what: "menu version",
            value: u32::from(v),
        }),
    }
}

fn std_items(r: &mut Reader<'_>, depth: usize, count: &mut usize) -> Result<Vec<MenuItem>, Error> {
    if depth >= MAX_DEPTH {
        return Err(Error::Limit {
            what: "menu levels",
        });
    }
    let mut out = Vec::new();
    loop {
        *count += 1;
        if *count > MAX_ITEMS {
            return Err(Error::Limit { what: "menu items" });
        }
        let option = u32::from(r.u16()?);
        let popup = option & MF_POPUP != 0;
        let id = if popup { 0 } else { u32::from(r.u16()?) };
        let text = r.wstr()?;
        let children = if popup {
            Some(std_items(r, depth + 1, count)?)
        } else {
            None
        };
        out.push(MenuItem {
            flags: option & !(MF_POPUP | MF_END),
            state: 0,
            id,
            help_id: 0,
            text,
            popup: children,
        });
        if option & MF_END != 0 {
            return Ok(out);
        }
    }
}

fn ex_items(r: &mut Reader<'_>, depth: usize, count: &mut usize) -> Result<Vec<MenuItem>, Error> {
    if depth >= MAX_DEPTH {
        return Err(Error::Limit {
            what: "menu levels",
        });
    }
    let mut out = Vec::new();
    loop {
        *count += 1;
        if *count > MAX_ITEMS {
            return Err(Error::Limit { what: "menu items" });
        }
        r.align(4)?;
        let flags = r.u32()?;
        let state = r.u32()?;
        let id = r.u32()?;
        let info = r.u16()?;
        let text = r.wstr()?;
        let (help_id, children) = if info & MFR_POPUP != 0 {
            r.align(4)?;
            let help = r.u32()?;
            (help, Some(ex_items(r, depth + 1, count)?))
        } else {
            (0, None)
        };
        out.push(MenuItem {
            flags,
            state,
            id,
            help_id,
            text,
            popup: children,
        });
        if info & MFR_END != 0 {
            return Ok(out);
        }
    }
}
