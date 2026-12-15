//! Button prompts for any guest.
//!
//! A game draws its own buttons: a Switch game the Switch's, a GBA game the
//! GBA's. When the player holds an Xbox pad or plays on the keyboard, relift
//! shows that device's buttons in the game's own text and HUD instead:
//!
//! - [`kenney`]: each host input's glyph per controller family from Kenney's
//!   Input Prompts (CC0, vendored in `third_party/kenney_input`), and [`art`]:
//!   relift's own drawing for what Kenney lacks (the guide buttons, whose
//!   Kenney glyphs are the makers' logos), labels cut out in letters from a
//!   font of the player's own game data;
//! - [`table`]: the `[prompts]` table of `relift.toml`, which says which of
//!   the game's files show buttons and which controls each place stands for;
//! - [`font`]: the font backends (the OpenType CFF writer) and [`build`],
//!   which adds every drawing to a game's font;
//! - [`places`]: layout parts that move to where the inputs bound to some
//!   controls are, and [`spacing`]: rows of icons spaced for wide ones;
//! - [`overlay`]: what the build writes beside the program, from which the
//!   runtime picks, at start, the drawings of the inputs bound in that run
//!   and serves the result in place of the game's file (the runtime side is
//!   `runtime/core/prompts.c`).
//!
//! Nothing here knows a guest: a guest wraps and unwraps its own file
//! containers around the files this crate makes.

pub mod art;
pub mod build;
pub mod font;
pub mod icon;
pub mod kenney;
pub mod outline;
pub mod overlay;
pub mod places;
pub mod spacing;
pub mod table;
