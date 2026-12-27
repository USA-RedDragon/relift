# PS5 AMPR command buffers

The HLE matches four public NIDs for PS5 `libSceAmpr`: `8aI7R7WaOlc` (plain constructor, void), `N-FSPA4S3nI` (SetBuffer), `GnxKOHEawhk` (GetCurrentOffset), and `j0+3uJMxYJY` (WriteAddress_04_00). It writes guest memory only: no command submission, execution, destination write, or APR file access. The constructor zeros 24 bytes; the getter reads the used-byte field, not capacity. SetBuffer accepts the observed fresh-buffer capacities `0x20`, `0x40`, `0x80`, `0x100`, `0x200`, `0x400`, `0x800`, and `0x1000`. SetBuffer does not inspect trailing registers RCX, R8, or R9. WriteAddress mode zero appends inline values `0..3` or wide records for `0x10000000..0xefffffff` to a configured buffer. These ranges select the implemented forms; they are not a complete native packet-selection specification.

Evidence: [project-oops/obSCEne `de5efc406319ade18df00654025494804405a7fb`](https://github.com/project-oops/obSCEne/tree/de5efc406319ade18df00654025494804405a7fb), MIT option, PS5 hardware. `include/obscene/platform.h:1597–1623,2403–2409` provides names and signatures; `report-20261013-172400.log:18119–18723` and `report-20261017-gt-census.log:2030–2081,2449–2455` provide object, packet and query measurements.

| Measured refusal | Guest result | Hardware report lines |
| --- | --- | --- |
| Fresh SetBuffer capacity `0x401`; object unchanged | `0x80020016` | 20261013-172400:18719–18723 |
| SetBuffer requested `0x10` after configuring an empty `0x1000` buffer; original pointer and capacity unchanged | `0x80020010` | 20261013-172400:18158–18168,18199–18205 |
| WriteAddress mode zero with a destination offset by four from eight-byte alignment; buffer unchanged | `0x80020016` | 20261017-gt-census:2079–2081 |
| WriteAddress third 12-byte record in a 32-byte buffer with 24 bytes already used; count, cursor and bytes unchanged | `0x80020010` | 20261017-gt-census:2054–2069 |

In a local static census, all five recognized SetBuffer callers prepared the first three registers within the checked instruction window; the forwarding path did not establish the trailing registers. The native probe passed RCX and R9 as zero and recorded success with both null and non-null R8 at capacity `0x400` (`src/probe/sections/agc.c:159–179`, `report-20261013-172400.log:18236,18293`). Ignoring the trailing registers is a guest compatibility choice, not proof of the formal native arity. The WriteAddress forwarding path established ECX with a 32-bit zeroing write, consistent with the native mode-zero probe.

Unverified modes, values `4..0x0fffffff` and `0xf0000000..0xffffffff`, unsupported address shapes, unsupported buffer replacement, inaccessible or overlapping storage, invalid/unconfigured cursors, and count overflow stop with the import name rather than returning a guessed error. Reset is not bound: the source distinguishes void `baQO9ez2gL4` from int `voD27PUOpG0`, and the reset measurements do not identify which fallback was selected. APR operations and destructors stay unbound.
