# PlayStation 5 application format evidence

The format meter counts documented structures, not the share of retail games that load. The sources and their licenses are in `formats.tsv`. Generic ELF entries are the x86-64 baseline, not a claim that each occurs in a PS5 release. The private retail structures are not a closed public catalog. As on PS4, encrypted or protected input stays missing. Relift consumes inputs that are already clear and does not perform decryption or check console signatures.

Paths below are relative to `guests/orbis/`. The tests are synthetic. They exercise clear parsing and linking, not retail package or hardware behavior.

| Coverage entries | Implementation | Tests |
| --- | --- | --- |
| `elf.header`, `type.dynexec`, `ph.dynamic`, `elf.symbols`, implemented standard `DT_*` table tags | `formats/src/elf.rs` | `formats/tests/orbis.rs`: `ps5_module_and_library_tag_numbers_read`, `standard_tag_tables_read`, `dynamic_extent_is_checked_even_after_the_terminator` |
| `type.dynamic`, `dt.sce_export_lib` | `formats/src/elf.rs` | `formats/tests/orbis.rs`: `module_exports_resolve_to_their_library` |
| `ph.sce_dynlibdata` and implemented shared Sony table tags | `formats/src/elf.rs` | `formats/tests/orbis.rs`: `ps4_style_dynlibdata_tables_read` (shared legacy table layout), `module_exports_resolve_to_their_library` |
| Implemented PS5-specific Sony module and import library tags | `formats/src/elf.rs` | `formats/tests/orbis.rs`: `ps5_module_and_library_tag_numbers_read` |
| `ph.load`, `rela.7` | `guest/src/program.rs` | `guest/tests/lift.rs`: `entry_exports_and_plt_calls_are_found`, `invalid_load_ranges_are_rejected_before_allocating`, `ps5_tags_or_container_select_zen2_through_emission` |
| `rela.8` | `guest/src/program.rs` | `guest/tests/lift.rs`: `ps5_relative_relocation_writes_bias_plus_addend_and_checks_the_target`; AMD64 psABI §4.4.1, [Relocation Types](https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/x86-64-ABI/object-files.tex) |
| `dt.symtabsz`, `dt.syment`, `dt.relaent`, `dt.pltrel` and shared `dt.sce_syment`, `dt.sce_relaent`, `dt.sce_pltrel` | `formats/src/elf.rs` | `formats/tests/dynamic.rs`: `declared_symbol_extent_includes_unreferenced_exports`, `inconsistent_symbol_extents_are_refused`, `explicit_table_shapes_must_match_the_records`. ELF gABI 8.3, Table 8.1 and tag descriptions; shared Sony layout from sce-elf `dynamic.rs` and `formats/src/synth.rs`. Explicit PLT format must select RELA; no support for REL implied. |
| `dt.sce_original_filename`, `dt.sce_original_filename_ps5`, `dt.sce_fingerprint`, `dt.sce_export_lib_attr`, `dt.sce_export_lib_ps5` | `formats/src/elf.rs` | `formats/tests/dynamic.rs`: `sony_metadata_uses_the_declared_string_table`, `declared_symbol_extent_includes_unreferenced_exports`. Fingerprint bytes are metadata, not proof of authenticity. |
| Partial `dt.rpath`, `dt.runpath`, `dt.needed`, `dt.soname`, `dt.hash` | `formats/src/elf.rs` | `formats/tests/dynamic.rs`: `search_paths_are_bounded_by_the_string_table`, `declared_symbol_extent_includes_unreferenced_exports`. Guest names are data, not host search instructions. |
| `self.clear` | `formats/src/fself.rs` | `formats/tests/fself.rs`: `a_ps5_self_with_plain_segments_unwraps_to_the_same_elf` |
| `self.extended` | `formats/src/fself.rs` | `formats/tests/fself.rs`: `extended_information_must_fit_the_declared_ps5_header`. Clear 64-byte extension only: authority ID, program type, application and firmware versions and stored digest. Both the declared header and the container must contain the record. `self.signed` remains missing. |
| `ph.sce_version` | `formats/src/elf.rs` with `formats/src/fself.rs` | `formats/tests/fself.rs`: `the_version_segment_is_read_from_the_end_of_the_self` |
| Partial `rela.1`, `rela.6`, `elf.sprx` | `stage/src/modules.rs` | `stage/src/tests.rs`: `ps5_object_import_uses_typed_provider_size_and_abs64_addend`, `bundled_binding_requires_both_names_and_uses_the_relocated_export` |
| Partial `param.json` | `formats/src/param.rs` | `formats/tests/orbis.rs`: `param_json_reads_the_fields_and_drops_asa` |
| Unsupported encrypted or compressed SELF | `formats/src/fself.rs` refuses these inputs | `formats/tests/fself.rs`: `an_encrypted_or_compressed_ps5_segment_is_refused` (negative test, no credit) |

`LibProsperoPKG` documents the debug package and split-disc layouts. The table uses its public format names only; it does not import that implementation or assume retail layout parity.
