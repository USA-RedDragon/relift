//! The aygshell menu bar resource (`SHMENUBAR`, or `RCDATA` under the id
//! the program passes to `SHCreateMenuBar`): the menu resource id, the button
//! count and one 14-byte record per button.

use super::Error;
use super::reader::Reader;

pub const I_IMAGENONE: u16 = 0xFFFE;
pub const NOMENU: u16 = 0xFFFF;
pub const TBSTYLE_BUTTON: u16 = 0x00;
pub const TBSTYLE_SEP: u16 = 0x01;
pub const TBSTYLE_DROPDOWN: u16 = 0x08;
pub const TBSTYLE_AUTOSIZE: u16 = 0x10;
pub const TBSTATE_ENABLED: u16 = 0x04;
const MAX_BUTTONS: usize = 64;

/// One button or soft key.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Button {
    pub bitmap: u16,
    pub command: u16,
    pub state: u16,
    pub style: u16,
    pub string_id: u16,
    pub tooltip_id: u16,
    pub submenu: u16,
}

impl Button {
    /// Whether the button opens a menu of the menu resource.
    #[must_use]
    pub fn has_menu(&self) -> bool {
        self.submenu != NOMENU
    }

    /// Whether the button has no image.
    #[must_use]
    pub fn is_text_only(&self) -> bool {
        self.bitmap == I_IMAGENONE
    }
}

/// A decoded menu bar.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MenuBar {
    pub menu_id: u16,
    pub buttons: Vec<Button>,
}

/// Decodes a menu bar resource.
///
/// coverage: wince/resources menubar.buttons
///
/// # Errors
/// [`Error::Limit`] for more than 64 buttons, [`Error::Truncated`] when the
/// records are cut, [`Error::Malformed`] when bytes follow the last record.
pub fn parse(data: &[u8]) -> Result<MenuBar, Error> {
    let mut r = Reader::new(data, "menu bar");
    let menu_id = r.u16()?;
    let count = usize::from(r.u16()?);
    if count > MAX_BUTTONS {
        return Err(Error::Limit { what: "buttons" });
    }
    let mut buttons = Vec::new();
    for _ in 0..count {
        buttons.push(Button {
            bitmap: r.u16()?,
            command: r.u16()?,
            state: r.u16()?,
            style: r.u16()?,
            string_id: r.u16()?,
            tooltip_id: r.u16()?,
            submenu: r.u16()?,
        });
    }
    if r.left() != 0 {
        return Err(r.malformed("data follows the last button"));
    }
    Ok(MenuBar { menu_id, buttons })
}
