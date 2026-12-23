# Spec coverage tables

Each guest has a folder here that holds the guest's full surface, taken from its public spec. The status of each entry is not written here: `relift-coverage` (in `core/coverage`) reads it from relift's own dispatch tables on every run, and [the coverage page](../reference/coverage.md) and the README's guest table are generated from that. Nobody updates a row when a handler is added or removed.

## Folder layout

```text
docs/coverage/<guest>/<table>.tsv   one spec table (syscalls, services, registers, modes...): made once from the spec
docs/coverage/<guest>/notes.tsv     the only hand-kept status: partial and n/a entries, with the reason
docs/coverage/<guest>/suites.tsv    the public conformance suites for the guest
guests/<guest>/STATE.md             the guest's one line of state for the README
docs/coverage/planned.tsv           the planned guests with no folder on this branch: guest, name, cpu, state, branch (a branch holding code for it, or empty)
```

## Spec tables

Tab-separated, UTF-8. Lines starting with `#` are header lines:

```text
# title: <one line: what the table lists>
# source: <spec name>, <URL>, <revision: commit, tag or retrieval date>
# scope: <what is in, what is left out and why>
# outside: <ids the code handles that the scope leaves out, space-separated; x* matches a prefix>   (optional)
# evidence: tests   (optional: code with no `coverage-test:` mark reads as partial)
```

Then the column line `id	name	group` and one row per entry of the spec. The lane's generator scripts write these from the downloaded spec; edit them only when the spec, or the scope, changes.

| Column | Meaning |
|---|---|
| `id` | Unique in the table. Syscall or trap number (`0x3c`, `60`), register address (`0x04000000`), `service:command` for IPC (`fsp-srv:18`), or a short key for modes (`ppu.mode3`) |
| `name` | The spec's name for the entry |
| `group` | The spec's grouping: subsystem, device, service name |

## How the status is derived

An entry is **implemented** when relift's code has a handler for it, **partial** when it has one and `notes.tsv` says it is partial, **n/a** when it has none and `notes.tsv` says it does not apply, and **missing** otherwise. A handler is found in one of two ways.

A dispatch table inside a region. The region line names the table and how to read it, and `relift-coverage` parses what is between it and `coverage:end`:

```text
/* coverage:region linux/syscalls-arm64 */
switch (nr) {
case NR_read: ...
}
/* coverage:end */
```

| Option | Meaning |
|---|---|
| `kind=cases` (default) | The `case` labels of the region's first C `switch` (not of switches nested in it). A label is an integer, an `enum` or `#define` name of the file, of the C headers in its folder or of the `names=` files, or a small expression of those; `A ... B` is a range. A case whose code only returns `-ENOSYS` handles nothing |
| `kind=entries` | The elements of the region's first initializer (`{ 1, "Name", fn }`) or X-macro list (`X(1, 2, ...)`): the id is field `args=` (from 1, default 1; several separated by commas) |
| `args.<MACRO>=` | The fields of the elements that call macro `MACRO` |
| `prefix=` | Put before the number to make the spec id (`arm9:`, `fsp-srv:`); several separated by commas. Numbers match in any base |
| `via=<guest>/<table>@<var>` | A case that sets `var` to a number is handled only when that table's regions handle the number (an ABI's table that maps onto the generic one) |
| `internal=` | Labels that are relift's own numbers, not spec entries |

A `.rs` region is read with syn: the arms of its first `match` (integer literals, `const`s of the file, or-patterns and ranges). The Switch `ipc` table also reads every `rl_ipc_register_service("name", ...)` call as the `name:*` row.

A mark, for an entry that no dispatch table lists (a mode, a register decoded by arithmetic, a CPU feature): a comment line right before the code that handles it, naming the table and the ids.

```text
/* coverage: gb/modes ppu.mode0 ppu.mode1 */
// coverage: wiiu/formats rpx.parse
```

A test mark, in a test or a test program, names the ids it exercises. It only matters in a table whose header has `# evidence: tests`: there an entry with code but no test mark is **partial** (the note column says so), and an entry with both is implemented. A table without that header reads code alone.

```text
// coverage-test: gc/modes gx.cmd.61
```

The id `*` marks every entry of the table (the Windows guest forwards every `Nt*` service to the real ntdll).

When you add a handler, put it in a dispatch table that has a region, or add a mark next to it. When you remove one, remove its mark. Nothing else changes.

## notes.tsv

The columns are `table	status	ids	note`: the table name, `partial` or `n/a`, the ids it applies to (space-separated) and the reason. Only these two statuses are written by hand.

## What the checker fails on

`relift-coverage check` (and the test `the_coverage_breaks_no_rule`) fails on:

- a stale note: a `partial` id that no code handles any more, an `n/a` id that code now handles, or an id or table that does not exist;
- an unknown id: a dispatch table entry or mark for an id that no spec row covers (add the row, or list it under `# outside:` when the scope leaves it out on purpose);
- a region that does not parse, or a label whose value it cannot read;
- a malformed table, a duplicate id, a guest folder with no tables, notes or suites;
- a README progress-bar SVG (`assets/coverage/<guest>.svg`) that is missing or stale, one that no shown guest owns (an orphan), or a guest id that is not safe as a file name (`a-z`, `0-9`, `-`, `_`): `relift-coverage bars` rewrites the missing and stale ones (it refuses to write while an id is invalid), and an orphan is deleted by hand; the test `the_readme_bars_are_current` runs the same check;
- a guest folder (`guests/*`, `runtime/guests/*`) with no `docs/coverage` folder or no `STATE.md`, and a state line that names a branch (branch work goes to GAPS.md) or a path that does not exist; a coverage folder with no guest folder and no row in `planned.tsv`, and a `planned.tsv` row for a guest that has a folder now.

The coverage page and the README table are docgen markers, so `docgen check -diff` in CI fails when the code changed and the pages were not regenerated (`docgen update`).

## Suites

`suites.tsv` has the same header lines and these columns:

```text
suite	source	license	status	runs	results	note
```

| Column | Meaning |
|---|---|
| `suite` | The suite's name |
| `source` | Its URL and the pinned revision relift uses or would use |
| `license` | SPDX id, or `unclear` |
| `status` | `used` (wired into CI), `partial` (some of it wired, or run by hand only), `missing` |
| `runs` | How it runs headless: the reference it is compared against and the harness or CI job |
| `results` | A committed results file (lines `<case>\tpass` or `<case>\tfail`), or empty; the README shows pass/total from it |
| `note` | What it covers of the surface, and for `partial` what is not wired |

## STATE.md

`guests/<guest>/STATE.md` is a title line (`# Game Boy Advance`) and one line of prose: the guest's state on this branch. It is the State column of the README's guest table. Work on other branches goes to GAPS.md, not here.

## The meter

A guest's bar is one bar for the whole platform, split into equal-width sections, one per measured area, each filling by its own measured share (no weighting) and tinted by the kind of area (CPU, GPU, audio, input, OS calls and services, hardware modes, registers and devices, formats and loaders; one legend sits under the README table). The share of the bar that is filled, the plain mean of the area shares (sections are equal width, so it matches what the eye sees), is printed to the right of the bar as a whole percent, rounded half up, `<1%` when above 0 and under half a percent, `0%` for a guest with nothing measured; the image title and the aria label lead with it. The README shows only the bar and that number: each section has a `<title>` naming the area and its share, the image title lists them all, the image links to the guest's `docs/coverage/<guest>/` folder, and the docs site inlines the SVGs so the section titles show on hover.

An area is one of:

- spec entries grouped by `docs/coverage/<guest>/areas.tsv` (columns `area`, `kind`, `table`, `groups`: the first rule whose `|`-separated group prefixes, or `*`, take an entry's group wins; the share is the entries relift handles of those that apply). A group no rule takes, and a rule that matches nothing, fail `relift-coverage check`. A guest with no `areas.tsv` gets one area per table;
- a CPU instruction set: the forms that lift of the forms the generated model defines, from `cpus/<cpu>/census.tsv` (the CPU crate's `census` test writes it with `RELIFT_BLESS=1`), x86 from `cpus/x86/gen/missing*.txt`, WebAssembly operators from `guests/wasm/guest/census.tsv`;
- a shader set: Maxwell forms with a translation, out of those forms plus each distinct operand variant the lowering refuses (every refusal reason in `gpus/sm53/src/lower`), from `gpus/sm53/LOWERING.md` and the sources; R700 entries from `gpus/r700/census.tsv`.

`docs/coverage/components.tsv` names, for every directory of `runtime/guests`, `cpus` and `gpus`, the area of each guest that measures it (or `-` with a reason for tooling). `relift-coverage check` fails on a directory with no row, on an area that does not exist, on an area with nothing to measure and on an area of code that counts nothing implemented. `relift-coverage areas` lists every guest's areas and shares.
