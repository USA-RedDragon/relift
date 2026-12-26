//! relift's own Fairchild Channel F BIOS: the two 1 KiB PSUs (`0x0000-0x03FF`
//! and `0x0400-0x07FF`) as one 2 KiB image, assembled from `bios.s` in this
//! crate with `relift-cpu-f8-asm`. MIT licensed, relift's own work, written
//! from relift's behavioural specification of the console BIOS (entry points,
//! results, port timing and clock counts) without the original code or data.
//!
//! The routines a cartridge calls keep their addresses, results and clock
//! counts; the font glyphs are our own drawings with the specified lit-pixel
//! counts and palette columns. The built-in games are a stub in this version:
//! with no cartridge the BIOS clears the screen and waits at the "G?" prompt.

/// The image: 2048 bytes, loaded at `0x0000`.
pub static IMAGE: &[u8; 2048] = include_bytes!("../bios.bin");

/// Where the image is loaded.
pub const BASE: u16 = 0x0000;

/// Power-on and soft reset: clears the scratchpad, sets the K-stack pointer
/// r59 to 0x28 and jumps to `0x0802` when the cartridge's byte at `0x0800`
/// is 0x55.
pub const RESET: u16 = 0x0000;

/// Where the reset hands control to the cartridge.
pub const CART_START: u16 = 0x0802;

/// Waits 5132 clocks per count in r5 (0 means 256); returns with POP.
pub const DELAY: u16 = 0x008F;

/// Draws the character in r0 and "?", waits for a console button (to r4),
/// debounces and erases both cells.
pub const PROMPT: u16 = 0x0099;

/// Fills the screen with 13 bands of a palette cell (code r3) and 22 blank
/// cells; r31 chooses whether the bottom bands use palette 0.
pub const CLEAR_SCREEN: u16 = 0x00D0;

/// Pushes K (r12/r13) on the scratchpad stack at r59.
pub const PUSH_K: u16 = 0x0107;

/// Pops K from the scratchpad stack at r59.
pub const POP_K: u16 = 0x011E;

/// The built-in game's settings menu ("S?", "M?", "T?").
pub const SELECT_MENU: u16 = 0x0224;

/// Adds 1 (BCD) to r22 and draws it at the left score position.
pub const SCORE_LEFT: u16 = 0x02AC;

/// Adds 1 (BCD) to r23 and draws it at the right score position.
pub const SCORE_RIGHT: u16 = 0x02B5;

/// Draws the 5x5 character r0 (colour in bits 7-6) from the BIOS font at
/// (r1 - 4, r2) and advances r1 by 6.
pub const DRAW_CHAR: u16 = 0x0679;

/// As [`DRAW_CHAR`], from the caller's glyph table at DC0.
pub const DRAW_CHAR_DC: u16 = 0x067C;

/// Moves an object slot (old position at ISAR) to (r1, r2), erasing the
/// old cell of size r4.
pub const MOVE_OBJECT: u16 = 0x06EC;

/// Draws an r4 x r4 cell of glyph r0 from the table at DC0; returns with
/// POP.
pub const BLIT: u16 = 0x0718;

/// The font: glyph g at `FONT + 5 * g`, 5 rows of pixel columns in bits 7-3.
pub const FONT: u16 = 0x0767;

/// Glyphs in the font (`0x00-0x1D`).
pub const GLYPHS: usize = 30;

/// The 5 rows of font glyph `g`, or `None` past the last glyph.
pub fn glyph(g: usize) -> Option<[u8; 5]> {
    if g >= GLYPHS {
        return None;
    }
    let at = usize::from(FONT) + 5 * g;
    let mut rows = [0; 5];
    rows.copy_from_slice(&IMAGE[at..at + 5]);
    Some(rows)
}

/// The lit pixels of glyph `g` in its top-left `n` x `n` window.
pub fn lit(g: usize, n: usize) -> Option<u32> {
    let rows = glyph(g)?;
    let mask = !(0xFFu8 >> n.min(8));
    Some(rows.iter().take(n).map(|r| (r & mask).count_ones()).sum())
}
