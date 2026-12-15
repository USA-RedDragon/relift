//! relift-windows: the Windows guest. relift lifts only the program's own
//! PE images (its `.exe` and the DLLs it ships) and writes each back as a
//! host PE of the same name, base and layout: the guest's sections stay at
//! their RVAs without execute permission, the lifted code and the runtime
//! follow in sections of their own, and the import, exception, relocation
//! and TLS directories are merged so the real loader resolves the guest's
//! imports against the real system DLLs. Design:
//! `.work/design/windows-guest.md`.

pub mod image;
pub mod library;
pub mod lift;
pub mod program;
pub mod table;
