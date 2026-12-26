//! `RT_MENU`: the Windows 3.x menu template.

use crate::error::Result;
use crate::reader::Reader;

/// Menu item flags.
pub struct MenuFlags;

impl MenuFlags {
    /// Greyed out.
    pub const GRAYED: u16 = 0x0001;
    /// Disabled.
    pub const DISABLED: u16 = 0x0002;
    /// Checked.
    pub const CHECKED: u16 = 0x0008;
    /// Opens a popup menu (set by the template, not kept in items).
    pub const POPUP: u16 = 0x0010;
    /// Starts a new column with a separator bar.
    pub const MENUBARBREAK: u16 = 0x0020;
    /// Starts a new column.
    pub const MENUBREAK: u16 = 0x0040;
    /// Last item of its menu (set by the template, not kept in items).
    pub const END: u16 = 0x0080;
    /// Drawn by the owner.
    pub const OWNERDRAW: u16 = 0x0100;
}

/// One item of a menu.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum MenuItem {
    /// A command or a separator (flags 0, id 0, empty text).
    Item {
        /// Flags without `POPUP` and `END`.
        flags: u16,
        /// The command id.
        id: u16,
        /// The text (ANSI).
        text: Vec<u8>,
    },
    /// A popup menu.
    Popup {
        /// Flags without `POPUP` and `END`.
        flags: u16,
        /// The text (ANSI).
        text: Vec<u8>,
        /// The items of the popup.
        items: Vec<MenuItem>,
    },
}

/// A menu template.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Menu {
    /// The top level items.
    pub items: Vec<MenuItem>,
}

impl Drop for MenuItem {
    fn drop(&mut self) {
        let Self::Popup { items, .. } = self else {
            return;
        };
        let mut pending = std::mem::take(items);
        while let Some(mut item) = pending.pop() {
            if let Self::Popup { items, .. } = &mut item {
                pending.append(items);
            }
        }
    }
}

fn items(r: &mut Reader<'_>) -> Result<Vec<MenuItem>> {
    let mut out = Vec::new();
    let mut parents = Vec::new();
    loop {
        let flags = r.u16()?;
        let kept = flags & !(MenuFlags::POPUP | MenuFlags::END);
        if flags & MenuFlags::POPUP != 0 {
            parents.push((flags, r.sz()?, std::mem::take(&mut out)));
            continue;
        }
        out.push(MenuItem::Item {
            flags: kept,
            id: r.u16()?,
            text: r.sz()?,
        });
        let mut end = flags & MenuFlags::END != 0;
        while end {
            let Some((flags, text, mut siblings)) = parents.pop() else {
                return Ok(out);
            };
            siblings.push(MenuItem::Popup {
                flags: flags & !(MenuFlags::POPUP | MenuFlags::END),
                text,
                items: out,
            });
            out = siblings;
            end = flags & MenuFlags::END != 0;
        }
    }
}

/// Read a menu template.
///
/// coverage: win16/resources 4
pub fn parse(data: &[u8]) -> Result<Menu> {
    let mut r = Reader::new(data, "menu");
    if r.u16()? != 0 {
        return Err(r.fail("version"));
    }
    let header = usize::from(r.u16()?);
    r.bytes(header)?;
    Ok(Menu {
        items: items(&mut r)?,
    })
}
