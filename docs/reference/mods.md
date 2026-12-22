# Mods

A bundled code mod is part of a relift project. The build compiles it into the program, even if it is off by default. Each bundled mod adds a Boolean game setting, `mod.<name>`, so switching it on or off does not require another build. This differs from user code patches, which change the input before lifting, and from data packs, which the program reads at launch.

**Load only trusted sources.** Bundled hooks compile and run as host C with the program's permissions. The guest's memory model is not a sandbox for native mod code. `mods check` and `mods.lock` check compatibility, not whether code is safe to run.

See the [mod guide](../guides/mods.md) for a worked example and the [C mod API](mod-api.md) for hooks, bindings, and module offsets.

## Project manifest

Declare mods in `[[mods.bundled]]`, the `bundled` array of tables under `[mods]` in the project's `relift.toml`. When the array is absent, the project declares no bundled mods. The check and list commands read the manifest in the current directory. Global tool settings such as `--runtime-dir` do not select a different project manifest.

| Field | TOML type | Default | Accepted values and use |
| --- | --- | --- | --- |
| `name` | string | Required | A unique, nonempty name using ASCII lowercase letters, digits, and `_`. The switch is `mod.<name>`. |
| `label` | string | The name | Player-facing label. |
| `description` | string | Empty | Longer player-facing description. |
| `default` | Boolean | `false` | Whether the switch is on when no value is set. |
| `patch` | string | Absent | Switch and Switch 2 only. A path to an ExeFS patch file or code mod directory. Relative paths start at the project root. See [Switch patches](#switch-patches). |
| `source` | string | Absent | A project-relative C file inside the project. Put the hook or supported mod declarations here. See [Hook sources](#hook-sources). |
| `sources` | array of strings | `[]` | Additional project-relative `.c` files. A nonempty array requires `source`; helper files cannot declare hooks. |
| `requires` | array of strings | `[]` | Names of bundled mods that must be on. Forward references are allowed. Does not set load order. |
| `exclusive` | array of strings | `[]` | Names of other bundled mods that cannot be on together with this one. Forward references are allowed; either mod can declare the pair. |
| `after` | array of strings | `[]` | Names of bundled mods declared **earlier** that must apply before this one. |
| `apply` | string | `"start"` | `"start"` or `"live"`. Live changes require a runtime that refreshes mod state at frame boundaries. |
| `extra-memory-mib` | integer or table | `0` | Switch and Switch 2 application memory added when this mod is on. Use a fixed amount from zero through `4294967295` or a [table keyed by a numeric setting](configuration.md#switch-application-memory). A table or nonzero amount requires `apply = "start"`. |
| `page` | string | Empty | Settings page for the switch. |
| `section` | string | Empty | Heading for the switch on its page. |
| `order` | integer | `0` | Signed 32-bit display position within the settings page, lowest first. Not load order. |
| `help` | string | Empty | Short help text for the switch. |
| `mod` | string | Empty | Name of another bundled mod. Shows this switch in that mod's options or only while that mod is on in the runtime settings screen. Does not make it a dependency. |
| `hidden` | Boolean | `false` | Hide this mod from the launcher list. It still builds, has a switch, and participates in dependency and conflict checks. |

Specify `patch`, `source`, or both. `override` is rejected. The parser does not report other unknown bundled keys. In particular, `shown_when` belongs to `[settings.<key>]`, not to `[[mods.bundled]]`.

The settings and order fields use the same manifest syntax on every build that supports bundled mods, subject to the runtime's support for presenting and changing settings. Builds that place hooks include Switch, Switch 2, AArch64 Linux, Game Boy and Game Boy Color, Game Boy Advance, Nintendo DS, Nintendo 64, Master System, Game Gear, and SG-1000. The set that supports [offline checks](#relift-mods-check) is smaller. AArch64 Linux program builds use a start-time `RELIFT_MOD_<NAME>` environment value, with the name in uppercase; the generated Linux switch does not support live changes. On builds with runtime options, `--relift-set mod.<name>=true` selects a switch at startup.

### Browser builds

`relift build --target wasm32-wasip1` compiles bundled C hooks into `program.wasm` for Game Boy and Game Boy Color, Game Boy Advance, Nintendo DS and Nintendo 64. The CLI uses Zig; the browser launcher compiles the same generated C with its WebAssembly toolchain. Hook locations, helper sources, dependencies and load order follow the desktop rules. No cartridge hook needs a Switch `mods.lock`.

Use **Mods** in the browser library to change switches or options for the next launch. Rebuild after changing the order or editing C. A mod can save files through the [mod file API](mod-api.md) in the browser's game storage. Keep the same browser profile and origin to reopen them. These files are separate from Switch RomFS and cheat packs.

`--dev` selects a cartridge development build. `--mods` supplies external ROM patches on Game Boy and Game Boy Advance, just as on desktop. Do not pass C files to `--mods`; declare them in `[[mods.bundled]]`.

### Switch patches

`patch` can name an IPS or IPS32 file (`.ips`) named for its target module build ID, a `.pchtxt` with a target build ID, or an Atmosphere or Ryujinx-style directory with ExeFS patches. The directory reader accepts patches at its top level, in `exefs/` or `exefs_patches/`, or in those subdirectories under `contents/<title id>/`. A bundled mod cannot replace a whole module. A RomFS or cheat pack is not an ExeFS patch. Use `relift build --mods` for handheld ROM patches.

A Switch build rejects a bundled mod with patches if none target a loaded module. Offline checking requires at least one patch to match a pinned module in `[[game.module]]`; patches for other builds in the same mod are not locked. When two ordered and enabled mods replace the same instruction bytes, the later writes take precedence at the bytes they cover. The lifted code contains alternatives at the changed instructions, not a separate copy for each mix of mods.

At startup, enabled mods can add to the [Switch application memory pool](configuration.md#switch-application-memory). The total sets the size reported to the guest and the limit on physical mappings. It does not allocate host RAM upfront or expand virtual address regions.

This example uses a synthetic module ID. Both patch files target `main`. The `extra` mod needs `base` on and applies after it. The guest has 4,096 MiB with both off and 4,224 MiB with both on.

```toml
[game]
guest = "switch"
application-memory-mib = 4096

[[game.module]]
name = "main"
build_id = "0102030405060708000000000000000000000000000000000000000000000000"

[[mods.bundled]]
name = "base"
patch = "mods/base.pchtxt"

[[mods.bundled]]
name = "extra"
patch = "mods/extra.pchtxt"
requires = ["base"]
after = ["base"]
extra-memory-mib = 128
```

### Hook sources

Include `<relift/mod.h>` in the primary C file. The primary source must declare a hook or use a supported mod declaration such as `RL_PAD_FILTER`, `RL_PROGRAM_CONST`, `RL_SOUND_CLASSES`, or `RL_ROMFS_STAND_IN`. See the [C mod API](mod-api.md) for guest support and for what each declaration does.

Put hook declarations in `source` and standalone helper translation units in `sources`. Duplicate source files are rejected. Resolve a quoted include relative to the file that includes it and keep the included headers inside the project. The build tracks primary source, helper sources, and their quoted project headers as mod inputs.

## Mod-owned settings

Use `[settings.<key>]` for options a mod reads. Use `[settings."<key>"]` if the key contains a literal dot; unquoted dots in a TOML table header create nested tables. A key starts with an ASCII lowercase letter and can contain lowercase letters, digits, `_`, and `.`. The `bind.` prefix belongs to runtime input bindings. Use a new key rather than redefining the generated `mod.<name>` switch.

| `type` | Other fields | Value and default |
| --- | --- | --- |
| `bool` | None | Boolean, default `false`. |
| `int` | Required `min` and `max`; optional `step` | Integer, default `min`. Bounds are inclusive and `step` defaults to zero. If `step` is positive, the default must be a whole number of steps above `min`. |
| `float` | Required `min` and `max`; optional `step` | Finite number, default `min`. Bounds are inclusive and `step` defaults to zero. Neither numeric type accepts a negative step. |
| `enum` | Required `choices`; optional `choice_labels` and `choice_help` | String. The choices list must be nonempty with no repeated values. Default is the first choice. If supplied, labels and help each have one string per choice; labels cannot be empty, but help may be. |
| `string` | None | String, default empty. |
| `key_binding` | None | A [host input list](input.md), default empty. |
| `action` | Optional `button` and `opens` strings | No `default` and no saved value. A press is an event. `button` names the button and `opens` can open a separate settings view. |

The `type` field is required. `label` and `description` are strings and default to empty. `apply`, `page`, `section`, `order`, and `help` have the same purpose as for a bundled switch. Game settings are saved separately for each game. They do not extend the list of relift's own tool settings.

- `mod = "<name>"` gives the row an owner. The manifest rejects an unknown owner. In the runtime settings screen, the row is visible only while its owner is on. In the launcher mod options, supported rows are grouped under their owner; the launcher editor supports Boolean, enum, integer, and float options.
- `shown_when = "<key>=<value>"` adds a condition for visibility in the runtime settings screen. For example, `"text_mode=custom"` tests an enum choice. Use the choice's name, a Boolean value, or a number. An empty condition does not hide the row. Neither visibility field enables another mod or changes the saved setting value.
- `audience` is `"player"` (default), `"advanced"`, or `"debug"`. Advanced settings appear on the Advanced page in the runtime; debug settings are not displayed. `hosts` is an array drawn from `"desktop"`, `"android"`, and `"ios"`; an empty array allows all hosts.
- `locked_when` is a runtime display condition, `<key>=<value>` or `<key>!=<value>`. `locked_note` can replace the shown value while locked. `number_format` gives numeric rows decimal places and an optional unit, for example `"0.0x"`. These strings default to empty.

This Game Boy project declares a live switch and an integer option. Its `mods/controls.c` declares a `rom` hook that reads `repeat_rate` with `relift_setting_int`.

```toml
[game]
guest = "gb"

[[mods.bundled]]
name = "controls"
label = "Controls"
source = "mods/controls.c"
apply = "live"
page = "Controls"

[settings.repeat_rate]
type = "int"
label = "Repeat rate"
min = 1
max = 4
step = 1
default = 2
apply = "live"
mod = "controls"
page = "Controls"
section = "Repeat"
order = 10
help = "How quickly a button repeats."
```

### Start-time and live changes

`apply = "start"` selects the mod or value when the process starts. `apply = "live"` permits a change at a frame boundary in the running program, through supported settings controls or an input script's `set` step. Changing a switch does not make its owned options live; each row has its own `apply`. The launcher saves settings for the next launch.

At a present, the runtime processes pending settings before it updates the set of active mods. A Switch lifted call that already started keeps the instruction alternatives it started with. The runtime restores saved bytes for switched-off live data patches, reapplies active data patches in order, and publishes the new switch set. Enabled pad filters run on subsequent input states. Declarations that operate when data is opened, such as RomFS stand-ins, do not reopen it when a switch changes.

## Order, dependencies, and conflicts

The default application order is declaration order. `.relift-mods/bundled-order.json` can supply a preferred order as a JSON array of names, first to last. The CLI ignores a missing, unreadable, invalid, or empty list, ignores stale names, takes the first duplicate, and puts unlisted and hidden mods after the listed mods in their original relative order. It then takes the first remaining mod whose `after` entries have already been placed, until all mods have a position. This can move a mod ahead of the requested position. It does not enable any mod.

- `after` can only reference earlier declarations, so a self-reference, a forward reference, or a cycle cannot pass manifest validation. There is no `before` field. If two mods need a specific order, declare the first one earlier and name it in the second one's `after` list.
- `requires` can name any declared mod, including a hidden one. The full transitive dependency set must be selectable together with the mod. The manifest rejects an unknown requirement, a dependency cycle (including self-dependency), or any exclusive pair in that set. `requires` does not constrain application order; use `after` separately for that.
- `exclusive` forbids selecting both mods. An unknown name or self-reference is rejected. Unrelated mods can be exclusive without either being invalid on its own.
- At startup the runtime rejects a selection with a disabled prerequisite or an enabled exclusive pair. It does not automatically turn on prerequisites. At a live boundary it keeps an already-on mod over a newly requested exclusive partner; if neither was on, the earlier mod wins for that pair. After resolving exclusions, if a prerequisite is missing, the whole mod switch update waits and the active set stays unchanged.
- For Switch builds, every pair of bundled mods that patches or hooks the same lifted function must declare a direct `after` relationship or be `exclusive`. A transitive order, saved preference, or `requires` does not satisfy this check. The build needs the guest to find instruction placement and these conflicts; `mods check` does not.

Other hook builds that place multiple hooks at a site emit them in effective mod order. The Switch function-level overlap rule does not apply to those hook-only builds.

## `mods.lock`

Commit `mods.lock` next to `relift.toml` for Switch projects with hook or patch sites. It records module build IDs and fingerprints of the original image at each affected site, not the original bytes. The mod checks read the lock; a regular build does not use it to apply patches. `mods check` needs no lock when there are no sites and no lock file is present. Game Boy, Game Boy Color, and Nintendo DS checks do not use this lock.

The file is TOML. Its `version` is <!-- docgen:const crate=relift name=mods::check::LOCK_VERSION print=raw -->`1`<!-- /docgen:const -->. The `[modules]` table maps each module used by a site to its pinned build ID string. Each `[[site]]` entry has these string fields:

| Field | Format |
| --- | --- |
| `mod` | Bundled mod name. |
| `kind` | `"hook"`, `"entry"`, `"return"`, or `"patch"`. |
| `at` | Module plus a hexadecimal offset, such as `main+0x20`. For a patch, the range end is exclusive, such as `main+0x30..0x34`. The offsets do not include the NSO header. |
| `sha256` | 64 hexadecimal digits. The writer uses lowercase. |

Each fingerprint covers the site plus <!-- docgen:const crate=relift name=mods::check::WINDOW print=raw -->`16`<!-- /docgen:const --> bytes on each side, clipped to the module image. A hook site covers one four-byte instruction, including for entry and return hooks. A patch site covers a merged written range. `RL_ADDR` references are not sites.

`mods check` compares site keys (`mod`, `kind`, `at`) and the build IDs of modules they use; without a dump it only checks the digest's format. Use `relift mods verify --update` with the pinned dump or an existing import to regenerate the file after sites are added, moved, renamed, or removed, or the pinned game build changes. Changing only a hook body or a patch's replacement bytes, without changing the sites or original image, does not change the fingerprints. The writer emits sites in the current application order, so regenerating after a reorder can reorder the entries without changing their digests.

## Mod commands

Flags specific to each command are listed below. See the [CLI reference](command-line.md#relift) for common relift options. `relift mods --help` and `relift mods help <command>` print the command list and usage.

### `relift mods check`

`relift mods check [--no-compile]`

Checks the project without game data. It reads the settings and mod manifests, validates names and relationships, and compiles each C unit with warnings treated as errors. `--no-compile` skips the C compiler, not the other checks. Literal `relift_setting_*` reads are checked for key and type, and declared settings need a reader in a mod or override. A mod-owned key present as a string in the owner's source counts as read for this purpose; an action opening a page needs no reader.

| Guest | What the check knows without the guest image |
| --- | --- |
| Switch and Switch 2 (`switch`) | A64 hook offsets must be four-byte aligned. Hooks and `RL_ADDR` must name pinned modules. Each mod's patches must match at least one pinned build ID. The site inventory must match `mods.lock`. |
| Game Boy and Game Boy Color (`gb`) | Uses SM83 and the `rom` module. Hook offsets are byte offsets; no lock or cartridge is needed. |
| Nintendo DS (`nds`) | Uses ARM32. Accepts module names `arm9`, `arm7`, `ov<ID>`, and `arm7_ov<ID>`, with a decimal overlay ID and no leading zeros except `0`. Hook offsets must be even. No lock or cartridge is needed. |

For other hook guests, use `relift build`. For any guest, an offline check cannot prove that a hook lands on a lifted instruction or that a named overlay exists in a particular cartridge.

### `relift mods verify`

`relift mods verify [--game <DUMP>] [--update] [--no-build]`

Runs the offline checks with compilation. On Switch, `--game <DUMP>` imports the decrypted dump as `relift import` does; without it, verification uses the project's existing import. It checks every pinned module build ID against the import and compares each site fingerprint. `--update` writes new fingerprints instead of comparing the old ones. `--no-build` stops before the build. Without it, the build also checks placement and function-level conflicts. The lock is written before that build, so a successful update alone is not proof that the hooks place.

On Game Boy and Game Boy Color, verification checks hook offsets against cartridge length and normally builds. To select a local cartridge instead of the existing import, pin `game.rom_sha256` and put the original binding before the command: `relift --original game.rom <file> mods verify`. `--no-build` skips instruction placement. `--game` and `--update` are not accepted for Game Boy. Nintendo DS uses `relift build` with the cartridge, not `mods verify`.

### `relift mods list`

`relift mods list [--json]`

Reads the bundled catalog without compiling or running C. The plain list prints a name and label for each mod in effective order. `--json` adds the guest, `bundled` entries with keys, labels, descriptions, source hashes, load constraints and hidden flags, and `settings` for the declared options and generated switches. The list includes hidden mods; the launcher filters them out of its visible catalog.

### `relift mods preview`

`relift mods preview --guest <GUEST> [--source <PATH>] --mods <MOD>`

Validates external user mods without creating an import or building. `--guest` is required and accepts `switch`, `gb`, or `gba`; use `gb` for Game Boy Color. `--source` supplies a decrypted Switch NUP (with the newest update selected) or a handheld ROM. If omitted, preview reads the project's existing import. `--mods` is required and can be repeated or given a comma-separated list. The order is significant.

The command returns a JSON array of `{name, code, data, hash}` rows in input order. Switch preview tests ExeFS patches and replacements against loaded modules, rejects conflicting writes and mods with no matching code write, and identifies RomFS or cheat directories without validating each data file's contents as game data. GB and GBA preview apply the ordered IPS, UPS, or BPS files to a copy of the ROM in memory and reject a patch whose declared base checksum fails. A plain IPS has no embedded base checksum.

## User mods and the launcher

### User patches and data packs

Pass external code patches to `relift build --mods <MOD>`. Repeat the option or separate paths with commas. On Switch, each mod's ExeFS replacements apply before its own IPS or `.pchtxt` patches. Two user mods replacing the same module or writing different byte values at the same address are refused. Nonconflicting writes within one function apply in order. A user patch to a function already touched by a bundled mod, including a hook, fails the build. A user byte patch to a function with a runtime override also fails. Turning off a bundled setting does not remove the bundled change from the build; remove the conflicting input or change the recipe. On GB, GBC, and GBA the supplied ROM patches apply in order before analysis.

Switch RomFS and cheat packs are launch inputs rather than C hooks or ExeFS patches. Project authors can ship data packs in `data-mods/<name>/`; desktop staging puts them in `mods/` beside the executable, separate from launcher imports. See [shipping data mods](../guides/workflow.md#ship-data-mods-with-a-desktop-build) for runtime selection and precedence.

### Import and rebuild

The launcher's **Load order** screen keeps each native project's imported user mods in `.relift-mods/`, separate from the source and patches declared in `relift.toml`. Import takes a regular file, directory, or supported ZIP, not a symbolic link. A handheld ZIP must contain exactly one IPS, UPS, or BPS patch. The launcher unpacks into a private staged directory and normalizes supported Switch pack layouts, then asks `relift mods preview` to validate the input. It checks the enabled list again together to surface conflicts.

`.relift-mods/order.json` saves external selections, order, the original source path, the digest, and the path to the staged copy. Reimporting a mod of the same name replaces its row, keeps its enabled state, and records a new revision. When the editor refreshes, it checks enabled originals still on disk and reimports a changed file or folder. A missing original does not discard the stored copy. Nintendo DS accepts only bundled mods; its launcher has no external patch import.

- **Review rebuild** appears when enabled code patches change or the build receipt is stale. The receipt (`.relift-built.json`) tracks the manifest, the effective bundled catalog and content hashes, bundled order, and the applied external mod rows. Editing a bundled patch, C file, or tracked header can make the receipt stale. The launcher keeps the working build until the replacement succeeds.
- **Apply at launch** is for changes to enabled data-only packs when code inputs have not changed. The launcher saves which data packs are applied and passes the stored directories to the program in order. These changes do not require recompilation. A failed validation does not replace the working selection.

### Bundled order and options

Use **Move earlier** and **Move later** where the Load order screen exposes bundled reorder controls. These controls save a preference, not a new recipe. The launcher cannot replace or remove a bundled mod as if it were an external import. The displayed order can differ from the order the CLI builds after applying `after`. Changing the preference requires a rebuild; changing a bundled on/off switch or an option does not. In the native editor, **Discard changes** restores the opening bundled order. The browser library can save bundled options and preferred order; it asks you to pick the project again to rebuild when the order changes.

The launcher saves bundled switches and options in `.relift-mods/options.json` for a native project and uses that file at launch. When it enables a mod, it can also enable unset, default-off prerequisites, including hidden ones, in one save. It does not override an explicit off choice. It refuses the change if any prerequisite stays off, if a selected mod would lose a prerequisite, or if the resulting selection contains an exclusive pair.
