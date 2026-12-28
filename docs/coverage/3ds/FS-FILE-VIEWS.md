# Nintendo 3DS filesystem file views

[3dbrew OpenSubFile](https://3dbrew.org/wiki/FSFile:OpenSubFile) specifies
`0x08010100` with an offset and size and a returned file handle for that range.
[3dbrew OpenLinkFile](https://3dbrew.org/wiki/FSFile:OpenLinkFile) specifies
`0x080C0000` and a cloned file handle. Neither operation opens another host
path or changes the file, archive, or save data.

[Azahar's file service](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/fs/file.cpp)
shows the moved-handle reply, per-session priority inherited from the parent,
rejection of nested and out-of-range subfiles, and rejection of writes,
resize, and flush on a subfile. [Its FS results](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/file_sys/errors.h)
define `0xE0E046C1` for out-of-range subfiles and `0xE0C046F8` for unsupported
subfile operations.

Relift keeps each open view's descriptor for that session, and a bounded
view never exposes bytes beyond its range. Azahar labels OpenLinkFile stubbed,
clones a subfile as a whole file, and does not settle backend lifetime across
closes. Relift supports cloning ordinary file handles; cloning a subfile stops
by name. Reads beyond a declared subfile range also stop by name: 3dbrew does
not give that response and Azahar clips the length without accounting for the
relative offset.
