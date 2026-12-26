# guests/macppc

The PowerPC Macintosh format crates. They read PEF programs and libraries, `cfrg` resources, HFS+ and HFSX volumes and the user's own ROM files and nothing else; the guest itself is not here yet.

| Crate | Folder | Does |
|---|---|---|
| `relift-macppc-formats` | `formats` | PEF containers, the `cfrg` resource, data-fork containers, Old World ROM identification, the New World `Mac OS ROM` script and parcels, HFS+ and HFSX volumes |
| `relift-macppc-tools` | `tools` | `relift-macppcrom`: `info` prints the result as text or JSON; `hfsplus info`, `ls` and `cat` read a volume |

A PEF container gives its architecture (`pwpc` or `m68k`), its sections and their instances (pattern-initialized data is unpacked), and its loader section: the main, init and term entries, the imported libraries and symbols, the relocation instructions of each section, decoded and run into a list of fixups, and the exports, found by name through PEF's hash table. A `cfrg` resource is read from its own bytes (the resource fork reader is `relift-mac68k-formats`) and locates the containers of a data fork.

An HFS+ or HFSX volume is read from the bytes of a volume or partition, or from an HFS wrapper that embeds one: the volume header, the catalog, extents overflow and attributes B-trees, folders and files by path, both forks of a file (extents past the first eight come from the extents overflow file), and hard links, resolved to their `iNode` files in the metadata directory. Names are UTF-16 and compared as the volume does: HFS+ and case-folding HFSX with Apple's FastUnicodeCompare table, binary HFSX code unit by code unit. The attributes file is listed, not read, and a journal is reported but never replayed. Plain HFS and partition maps are `relift-mac68k-formats`' job.

ROM files are identified only. An Old World 4 MB ROM image reports its version word, its stored and computed checksums and the ConfigInfo that locates its nanokernel and 68k emulator. A New World `Mac OS ROM` file reports its `<CHRP-BOOT>` script sections, the constants that place its payloads, and its `prcl` parcel chain, with LZSS parcels unpacked. relift never ships, patches or runs these files; the user supplies their own.

```sh
cargo test -p relift-macppc-formats -p relift-macppc-tools
relift-macppcrom info --json Application
relift-macppcrom info --cfrg cfrg0.bin
relift-macppcrom info "Mac OS ROM"
relift-macppcrom hfsplus info disk.img
relift-macppcrom hfsplus ls /Applications --json disk.img
relift-macppcrom hfsplus cat --rsrc /Docs/Notes disk.img > notes.rsrc
```

Tests build their input with `synth`; no Apple or game data is used. The format facts come from Apple's "Mac OS Runtime Architectures" (1997), Elliot Nunn's tbxi (MIT) and Ghidra's PEF loader (Apache-2.0), as facts only; no code was copied. The HFS+ facts come from Apple's Technical Note TN1150, "HFS Plus Volume Format"; the case-folding table is the `gLowerCaseTable` of the note's `FastUnicodeCompare.c` downloadable, stored as runs.
