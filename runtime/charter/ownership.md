# Native runtime ownership

`make -C runtime charter` uses Clang's native AST and `nm` to check four ownership boundaries. It checks the fields and function declarations actually referenced, including in macros and pointer initializers. It also checks that the owning symbols are file-local in unoptimized native objects.

- S01: `window_session_run` owns the window backend pump and pairs it with the session worker and completion callback. Backends can still install the pump.
- S02: `deliver_xfb_frame` owns XFB decode and field publication. Raw EFB capture can also publish a frame. Standalone scanline conversion is allowed; the ownership check also joins separately compiled GC objects by linker name to distinguish conversion from delivery.
- S04: Cartridge RAM belongs to the mapper and save runner. The mapper uses bounded indexing. The runner reads and writes complete images at the mapper extent, including the legacy load and exclusive save paths.
- S08: Audio device enumeration and its snapshot are local to the menu. Only the enumeration helper reads the backend output slot.

The checks cover the active native preprocessor paths; they are not whole-program pointer analysis. The dependency scan selects consumers through transitive includes. Android fixtures use the Android preprocessor path and Wii clients use the checked-in native test profile. The Wasm host adapters use a separate toolchain and are outside this scan. For unavailable foreign SDK headers the checker uses Clang's recovery AST where available, so coverage of those clients is limited. Owner objects must compile without recovery.
