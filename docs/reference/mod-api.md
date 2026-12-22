# Mod API

Bundled mods are host C code linked into the built program, not guest C code or dynamically loaded plug-ins. Only build mods you trust. Start with the [mod guide](../guides/mods.md) for a project and the [mods reference](mods.md) for manifest fields, patches, commands, and `mods.lock`.

Include `<relift/mod.h>`. The build prepends the selected CPU header, assigns the mod an index, supplies module bases and the guest's write-mark policy, and injects binding declarations at the start of each hook body. It preserves source locations for C diagnostics. Put hook declarations in the manifest's `source` file, not in included headers, `sources` helper files, or a macro that expands to a hook. Quoted includes are relative to the including file and must stay inside the project. `sources` can provide separately compiled helpers. Register and memory macros obtain their context from thread-local state in the current translation unit: use them in the hook or a function in the same file called by the hook, not in a separate helper file. Pass ordinary values to separately compiled helpers.

A hook runs on the guest thread with the guest state at that site. Keep it short; do not block, take a lock held by the guest, or call private runtime functions. A compiled hook runs only while its mod is on. One build includes every declared mod. The `mod.<name>` setting defaults to off unless the manifest enables it. On AArch64 Linux, set `RELIFT_MOD_<NAME>=true` with the name uppercased; on guests with runtime settings flags, use `--relift-set mod.<name>=true`.

This page covers the hook and mod-facing helpers. Headers that they include also expose runtime internals such as CPU contexts, settings registries, guest-layer publishers, reset routines, and generated patch tables. Those declarations are not additional mod entry points. Do not access `rl_hc`, `rl_hm`, `rl_hr`, `rl_hook_result`, or generated `RL_MOD_*` plumbing from mod code. The low-level registration functions below are for cases where a mod needs to handle registration errors directly.

## Hook sites

| Form | When it runs |
| --- | --- |
| `RL_HOOK(module, offset, ...)` | Before the lifted instruction at `offset`. |
| `RL_HOOK_ENTRY(module, offset, ...)` | Before the first instruction of the function whose entry is at `offset`. Can return without running the original function. |
| `RL_HOOK_RETURN(module, offset, ...)` | Before each recognized return of the function whose **entry** is at `offset`. A tail call is not a return. |

Use a bare module identifier and a single nonnegative integer literal in decimal or `0x` hex, not a variable, expression or suffixed literal. Pass zero or more bindings after the offset. The scanner sees the written source, not the result of preprocessing: it skips comments, quoted literals and directive lines, but does not evaluate `#if` guards around declarations. `RL_ADDR(module, offset)` follows the same spelling rules anywhere in the source. It produces a constant `uint64_t` expression, including for static initializers. It is an address, not a lookup or a mapper operation, and it need not name an instruction. Switch builds check the offset against the loaded module, including `.bss`. On other guests, check the offset yourself: checking a module name does not validate a data address.

### Guests and module offsets

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py guests" code=false -->
| Guest | CPU | Module | Offset | Offline `mods check` |
| --- | --- | --- | --- | --- |
| Switch and Switch 2 | A64 | `main`, `subsdk0`, and other loaded code modules | From the module's start | Yes |
| AArch64 Linux | A64 | `main` and normalized library file names | From the module's load address | No |
| Game Boy and Game Boy Color | SM83 | `rom` | ROM file offset | Yes |
| Game Boy Advance | ARM32 | `rom` | ROM file offset mapped from `0x08000000` | No |
| Nintendo DS | ARM32 | `arm9`, `arm7`, `ov<ID>`, `arm7_ov<ID>` | From the binary or overlay's load address | Yes |
| Master System, Game Gear, and SG-1000 | Z80 | `rom` | ROM file offset after any copier header is removed | No |
| Nintendo 64 | MIPS | `rdram` | Physical RDRAM offset mapped in kseg0 | No |
<!-- /docgen:output -->

This is hook placement in native program builds, not WASI output or support for executing original guest instructions. AArch64 Linux library names replace punctuation with `_` and prefix `_` if they would begin with a digit; ambiguous names are rejected. x86, x86-64, and PowerPC Linux guests do not place hooks. The list is about guest CPUs, not host CPUs. For Switch and Switch 2, the project guest identifier for the offline check is `switch`.

- **GB/GBC:** Use file offsets, not bank-window addresses. Bank 2 at CPU address `0x5234` is file offset `0x9234`. `RL_ADDR(rom, offset)` gives the file offset, usable as a CPU address only in the fixed window. No ROM-offset hook for code executing only from RAM, HALT-bug forms, live operands, or interpreter-only instructions.
- **Sega Z80:** Bank `n` starts at `n * 0x4000`. A hook applies to each lifted slot containing that instruction. Placement uses the instruction trace (`RELIFT_SMS_TRACE`) and does not address RAM code. `RL_ADDR(rom, offset)` gives the file offset, not the currently mapped CPU address.
- **GBA:** `RL_ADDR(rom, offset)` gives `0x08000000 + offset`. ROM offsets do not hook code executing in work RAM.
- **DS:** Static binaries and overlays have separate module names. Overlay 3 is `ov3` on ARM9 or `arm7_ov3` on ARM7. Count from the decoded image, not from the cartridge. If two images overlap and their checked bytes cannot distinguish the chosen overlay on the same CPU, the build rejects the hook.
- **ARM32:** Give Thumb hook sites and function entries as even offsets. For guest calls, set bit 0 of a Thumb function's resolved address.
- **Nintendo 64:** `rdram` offsets run from `0` through `0x7FFFFF`. For example, `RL_ADDR(rdram, 0x200030)` gives sign-extended `0x80200030`. Lifted overlays at that address share the hook. RSP microcode and SP memory are not hook sites.

## Register bindings by CPU

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py bindings" code=false -->
| CPU | Header | Integer argument slots | Floating-point argument slots | Result binding |
| --- | --- | --- | --- | --- |
| A64 | `relift/arm64/mod.h` | 8 | 8 | Yes |
| ARM32 | `relift/arm32/mod.h` | 4 | 0 | Yes |
| SM83 | `relift/sm83/mod.h` | 0 | 0 | No |
| Z80 | `relift/z80/mod.h` | 0 | 0 | No |
| MIPS | `relift/mips/mod.h` | 4 | 2 | Yes |
| RSP | `relift/rsp/mod.h` | 0 | 0 | No |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py symbols hooks" code=false -->
| Use | C form |
| --- | --- |
| Bindings | `RL_REG(r, T, n)`, `RL_ARG(i, T, n)`, `RL_FARG(i, T, n)`, `RL_RET(T, n)` |
| Early return | `rl_return()`, `rl_return_u64(v)`, `rl_return_f32(v)`, `rl_return_f64(v)` |
| A64 | `X`, `SP`, `W(n)`, `S(n)`, `D(n)`, `S_LANE(n, k)`, `rl_set_s(n, val)`, `rl_set_d(n, val)`, `rl_set_s_lane(n, k, val)`, `FLAG(n)`, `rl_set_flag(n, v)` |
| ARM32 | `R`, `SP`, `FLAG(f)`, `rl_set_flag(f, v)` |
| SM83 | `R(r)`, `SP`, `rl_set_r(r, v)`, `FLAG(n)`, `rl_set_flag(n, v)` |
| Z80 | `R(r)`, `SP`, `rl_set_r(r, v)`, `FLAG(n)`, `rl_set_flag(n, v)` |
| MIPS | `R(n)`, `HI`, `LO`, `SP`, `RA`, `F32(n)`, `F64(n)`, `rl_set_f32(n, val)`, `rl_set_f64(n, val)`, `FLAG(n)`, `rl_set_flag(n, v)` |
| RSP (header only) | `R(n)`, `VR_LANE(n, k)`, `rl_set_vr_lane(n, k, val)` |
<!-- /docgen:output -->

`RL_REG` binds a named register. `RL_ARG` and `RL_FARG` take a zero-based register argument index and work only in `RL_HOOK_ENTRY`. They cannot reach stack arguments. `RL_RET` binds a result by type in `RL_HOOK_RETURN`. Each binding creates a local of type `T` named `n`. The locals start with the register values, and only locals whose bytes change are written back when the body exits, even on an ordinary C `return;`. Direct register views and setters change the live register immediately, not the bound local. Do not update the same register in two bindings or mix a changed binding with a direct write to that register: the binding's writeback can override the direct change.

An ordinary C `return;` ends only the hook body. In `RL_HOOK_ENTRY`, `rl_return()` also skips the original guest function and returns to its caller. The typed variants take an integer or guest address, a `float`, or a `double` and put it in the CPU result register after binding writeback. Use those forms only in the hook body, not in helper functions. SM83 and Z80 ignore the floating-point value even though the macros compile. A condition flag read yields 0 or 1; a supported flag setter treats a nonzero value as 1.

### A64

`RL_REG` accepts `x0` through `x30`, `w0` through `w30`, `sp`, `s0` through `s31`, and `d0` through `d31`. Writing a `w` binding zero-extends the 32-bit result. A `double` on `x` or a `float` on `w` reads and writes its bits; the reverse widths fail to compile. Use `double`, not `float`, if treating an integer argument register as raw floating-point bits. Bind guest pointers on `x` registers, `sp`, integer arguments, or the integer return path, not `w` or vector registers. `s` and `d` both name a vector register; use `float` or `double` respectively to access its low 32 or 64 bits. The macro copies by type size, not by the letter in the register name, and keeps the rest of the register unchanged. `RL_FARG` takes the low part of `v0` through `v7` according to `T`; use `float` or `double` for scalar arguments. `RL_ARG` uses `x0` through `x7`. `RL_RET` uses `x0` or the low part of `v0` for a floating-point result. Early-return forms write `x0`, `s0`, or `d0`.

`X[n]` and `SP` are writable `uint64_t` views. `W(n)` reads the low `uint32_t` of `X[n]`. `S(n)` and `D(n)` read scalar `float` and `double` values; use `rl_set_s` and `rl_set_d` to write them. `S_LANE(n, k)` and `rl_set_s_lane(n, k, val)` access the four float lanes, numbered 0 through 3 starting at the low bits. Flags are `N`, `Z`, `C`, and `V`.

This Switch fixture sets a field through a guest pointer, scales a floating-point argument using a setting, and adjusts a function result before return. The offsets are synthetic. The three sites use lifted execution, not native execution.

<!-- docgen:code file=check/mod-api/switch/scale.c -->
```c
#include <relift/mod.h>

RL_GUEST_STRUCT(sample, RL_FIELD(0x4, float, scale));

RL_HOOK(main, 0x10, RL_REG(x2, struct sample *, sample)) {
    RL_SET(sample->scale, 1.0f);
}

RL_HOOK_ENTRY(main, 0x30, RL_FARG(0, float, step)) {
    step *= (float)relift_setting_float("scale_factor");
}

RL_HOOK_RETURN(main, 0x30, RL_RET(float, result)) {
    result += 1.0f;
}
```
<!-- /docgen:code -->

### ARM32 and Thumb (GBA and DS)

`RL_REG` accepts `r0` through `r14` and `fp`, `ip`, `sp`, and `lr` (`r11` through `r14`). Use an integer type up to 32 bits or `float` for the raw bits. Pointer bindings and types larger than 32 bits fail to compile. `RL_ARG` uses `r0` through `r3` and `RL_RET` uses `r0`; this soft-float convention has no `RL_FARG`. `R[n]` and `SP` are writable `uint32_t` views of the current CPU mode. Read and set `N`, `Z`, `C`, and `V`; `T` (Thumb state) is read-only. Use a guest call if you need to enter a function in another instruction state.

Early return behaves like `bx lr`, including the state change from bit 0 of `lr`. The integer and float forms write `r0`, and the double form writes the low word to `r0` and the high word to `r1`. Recognized unconditional return sites include `bx lr`, `mov pc, lr`, `pop` including `pc`, and the matching stack-based `ldr pc, [sp], #4`. Conditional ARM returns and ordinary computed jumps are not return-hook sites.

This DS fixture doubles a result and sets carry:

<!-- docgen:code file=check/mod-api/nds/result.c -->
```c
#include <relift/mod.h>

RL_HOOK_RETURN(arm9, 0x1C0, RL_RET(uint32_t, result)) {
    result *= 2;
    rl_set_flag(C, 1);
}
```
<!-- /docgen:code -->

### SM83 (Game Boy and Game Boy Color)

`RL_REG` and direct `R(r)` and `rl_set_r(r, v)` access `a`, `b`, `c`, `d`, `e`, `f`, `h`, `l`, `af`, `bc`, `de`, `hl`, and `sp`. Use integer types. The pairs and writable `SP` hold 16 bits; writes to `f` or `af` clear the low nibble of `f`. `R(r)` returns `uint16_t`. Pointer bindings are rejected. Flags are `Z`, `N`, `H`, and `C`. No positional argument or result bindings exist. `rl_return_u64` sets `a` to the low byte before returning early.

This GB fixture skips a function and returns 1 when a RAM byte is zero. A second hook increments `hl` if carry is set:

<!-- docgen:code file=check/mod-api/gb/counter.c -->
```c
#include <relift/mod.h>

RL_HOOK_ENTRY(rom, 0x180) {
    if (rl_u8(0xC010) == 0)
        rl_return_u64(1);
}

RL_HOOK(rom, 0x4123, RL_REG(hl, uint16_t, counter)) {
    if (FLAG(C))
        counter += 2;
}
```
<!-- /docgen:code -->

### Z80 (Master System, Game Gear, and SG-1000)

`RL_REG`, `R(r)` and `rl_set_r(r, v)` accept the SM83 names plus `ix`, `iy`, `ixh`, `ixl`, `iyh`, `iyl`, `i`, `r`, and the shadow pairs `af_`, `bc_`, `de_`, and `hl_`. Use integer types with the register's width. All eight bits of `f` are meaningful. `R(r)` returns `uint16_t` and `SP` is a writable `uint16_t`. Flags are `S`, `Z`, `Y`, `H`, `X`, `PV`, `N`, and `C`. There are no positional argument or result bindings. `rl_return_u64` sets `a` to the low byte.

### MIPS (Nintendo 64 VR4300)

`RL_REG` accepts `r0` through `r31` and their o32 aliases: `zero`, `at`, `v0`, `v1`, `a0` through `a3`, `t0` through `t9`, `s0` through `s8`, `k0`, `k1`, `gp`, `sp`, `fp`, and `ra`. It also accepts `hi`, `lo`, and `f0` through `f31` in the 64-bit FR=1 view. A bound 32-bit integer written back to a GP register is sign-extended. Bind guest pointers in GP registers; the runtime converts them to RDRAM pointers. `R(n)`, `HI`, `LO`, `SP`, and `RA` are writable `uint64_t` views. Do not assign directly to `R(0)`; the binding form ignores writes to `r0`. `F32(n)` and `F64(n)` read floating-point bits; `rl_set_f32` and `rl_set_f64` write them. Writing a 32-bit float clears the high half. The only flag, `C`, is the floating-point condition, not integer carry.

`RL_ARG` binds `a0` through `a3`; `RL_FARG` binds `f12` and `f14` when the leading arguments follow the o32 floating-point convention. `RL_RET` uses `v0` or `f0` for floating-point. Early return acts like `jr ra; nop`: integer values go to `v0` as sign-extended 32-bit values; float or double values go to `f0`. A return hook runs before `jr ra` and its delay slot, so it does not see values written by the slot. A hook placed on the delay slot runs only if control enters that instruction directly.

### RSP (header only)

The RSP header accepts `r0` through `r31` as 32-bit scalar registers and `vr0` through `vr31` as 128-bit vectors. `R(n)` is a writable scalar view. `VR_LANE` and `rl_set_vr_lane` access eight 16-bit lanes numbered from most to least significant. There are no argument bindings, result bindings, flag helpers, or guest call macros. The header exists for C tests and tooling; the Nintendo 64 build does not place these hooks or expose a module name for microcode.

## Guest memory and calls

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py symbols memory" code=false -->
| Use | C form |
| --- | --- |
| Addresses | `RL_ADDR(mod, off)`, `rl_ptr(a)`, `rl_guest_addr(p)`, `rl_stack_alloc(n)` |
| Loads | `rl_u8(a)`, `rl_u16(a)`, `rl_u32(a)`, `rl_u64(a)`, `rl_f32(a)`, `rl_f64(a)` |
| Stores | `rl_put_u8(a, v)`, `rl_put_u16(a, v)`, `rl_put_u32(a, v)`, `rl_put_u64(a, v)`, `rl_put_f32(a, v)`, `rl_put_f64(a, v)` |
| Strings | `rl_str(a, buf, n)`, `rl_streq(a, s)` |
| Field views | `RL_GUEST_STRUCT(name, ...)`, `RL_FIELD(off, T, n)`, `RL_SET(lv, v)` |
| Persistent allocation | `uint64_t relift_guest_memory(uint64_t size)` |
| A64 and MIPS calls | `rl_call(fn, ...)`, `rl_call_f32(fn, ...)`, `rl_call_f64(fn, ...)` |
| ARM32 calls | `rl_call(fn, ...)` |
| Z80 calls | `rl_call(fn, ...)`, `rl_call_u16(fn, ...)` |
<!-- /docgen:output -->

Unsigned loads return `uint8_t`, `uint16_t`, `uint32_t`, or `uint64_t`; `rl_f32` and `rl_f64` read the corresponding bits as `float` and `double`. Stores take an address and value, convert to the indicated width, and mark writes where the guest uses write tracking. `rl_str` returns `buf` after copying at most `n - 1` bytes, NUL-terminated when `n` is nonzero; it does nothing for `n == 0`. `rl_streq` returns nonzero for an exact C string match. The caller supplies valid guest addresses. These helpers do not check object bounds or make an arbitrary address safe.

- **A64:** `rl_ptr` returns a host `void *` for a guest address; `rl_guest_addr` converts a pointer inside the guest mapping back to a `uint64_t` guest address. Pointer bindings do the same conversion for their register. `RL_GUEST_STRUCT(name, RL_FIELD(offset, type, name) ...)` declares a packed view by byte offsets, with no commas between `RL_FIELD` entries. Fields are `const`. Use `RL_SET(field, value)` or a store helper to preserve runtime write marks. Do not point a guest register at host-only objects or keep a pointer past the mapping's lifetime.
- **ARM32:** Use guest integer addresses. `rl_ptr`, `rl_guest_addr`, pointer bindings, and `RL_SET` fail to compile. Reads and writes use the machine bus, without charging cycles; DS uses the hooked CPU's bus. Halfwords and words align down to their size, and a doubleword is two word accesses. A write to a device address can have device side effects.
- **SM83 and Z80:** Use guest integer addresses and the byte-based `rl_u*`/`rl_put_u*` or string helpers. These use the current bus mapping, with 16-bit address wrap and little-endian assembly for multibyte values, without charging cycles. A device write can have side effects. The inherited flat-address pointer, struct, and floating-point access macros do not provide those bus semantics; do not use them. Convert floating-point bits yourself if needed.
- **MIPS:** The helpers access RDRAM, not device registers or arbitrary TLB mappings. They strip the segment bits and account for the word-swapped host layout (byte address XOR 3, halfword XOR 2, doublewords rotate the words). Use `rl_u8`, `rl_u16`, and their writers rather than host pointer arithmetic for byte and halfword access. `rl_ptr` returns a pointer to the raw layout; `rl_guest_addr` returns a sign-extended kseg0 address. `RL_FIELD` handles 1-, 2-, or 4-byte fields of a four-byte-aligned view; use `rl_u64` for larger fields.
- **RSP header:** The DMEM load, store, and string helpers wrap each byte in the 4 KiB window; multibyte values are big-endian. A pointer from `rl_ptr` sees the raw host layout and does not wrap when incremented. Use the memory helpers rather than a host struct to read values across the end of DMEM.

`rl_stack_alloc(n)` is available only in a hook body. It reserves temporary guest stack space aligned down to 16 bytes and returns its guest address. Repeated calls reserve more; there is no bounds check. It does not change the hook's stack pointer, but `rl_call` puts the callee's stack below the reserved space. Nothing keeps this space after the hook returns. For Switch guests, `relift_guest_memory(size)` takes zeroed, 16-byte-aligned guest memory that lives until exit; allocate once and reuse it. It returns 0 on failure, for a zero size, or if the guest layer provides no allocator. This is not a substitute for a per-frame allocator.

`rl_call` and its result variants work only in a hook body. Pass a guest code address and integer or guest-address arguments, not host pointers, floating-point arguments or stack arguments. A successful call restores the hook's register context; guest memory and other side effects of the callee remain. The callee must return normally. Do not call back into the same hook or call a routine that takes a lock the hooked guest code holds. The runtime reports a call that cannot return and stops; it does not propagate a guest exception through the C hook.

| Guest CPU | Arguments | Result |
| --- | --- | --- |
| A64 | Up to eight in `x0` through `x7`; absent slots are zero. | `uint64_t` from `x0`; `rl_call_f32` or `rl_call_f64` reads `s0` or `d0`. |
| ARM32 | Up to four in `r0` through `r3`; absent slots are zero. Bit 0 of the address selects Thumb. Cycles count normally. | `uint32_t` from `r0`. |
| Z80 | Up to three in `a`, `hl`, and `de`; omitted registers retain their values. Use the currently mapped CPU address. Cycles count normally. | `uint8_t` from `a`; `rl_call_u16` reads `hl`. |
| MIPS | Up to four sign-extended 32-bit values in `a0` through `a3`; absent slots are zero. The callee must not switch threads. | `uint64_t` from `v0`; floating-point forms read `f0`. |
| SM83 | The header has `rl_call` and `rl_call_u16`, but a GB/GBC hook runs inside an open device-library instruction. Calling either stops the guest. | None on GB/GBC. |
| RSP | No guest call interface. | None. |

## Settings and live changes

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py settings" code=false -->
| C form | Result |
| --- | --- |
| `relift_setting_bool(key)` | Truth value for a bool. |
| `relift_setting_int(key)` | `int64_t` for an integer. |
| `relift_setting_enum(key)` | `uint32_t` index into the declared choices, starting at zero. |
| `relift_setting_float(key)` | `double` for a float setting. |
| `relift_setting_pressed(key)` | Truth value when the action's press counter changed since this call site last read it. |
| `relift_setting_is(key, name)` | Truth value for the named enum choice. |
<!-- /docgen:output -->

Two or more action presses between reads give one true result. Call `relift_setting_pressed` from one site per action unless each site should see the press.

Use literal keys and literal enum choices with these forms. They read project settings and bundled mod switches. Switch builds also accept built-in runtime keys, such as `video.frame_cap`. The cartridge build validators check literal `relift_setting_*` keys against the project settings and mod switches, not the runtime catalogue, even where an offline check also accepts that catalogue. AArch64 Linux registers the mod switches rather than the game-settings schema. Where the build scans settings reads, it rejects nonliteral keys, undeclared keys, type mismatches, and missing or unknown enum choices. These macros cache the cell or choice at each call site; do not feed a variable key to a cached macro. They do not require a running hook context and can be used in a pad filter or render callback. A mod can look up a runtime-selected key with a direct `rl_setting_*` function rather than the cached `relift_setting_*` macro. Unknown or wrongly typed keys read as zero for scalar accessors. `rl_setting_choice` returns `-1` when there is no such choice. The string and binding reads are functions, not cached numeric macros. Use them where the guest registers those setting types. The returned strings stay valid until the key changes; copy them if you need to retain them. Binding values read current player 0 inputs, with buttons or triggers in 0 to 1 and axes in -1 to 1. `rl_setting_cell` is the low-level typed cell lookup (`rl_setting_type`); it returns the address of a zero cell for an unknown key or wrong type. Read the cell with a relaxed atomic load; it contains bits of the `double` for a float setting and the count for an action. Do not write it. `rl_setting_cached` takes a zero-initialized `rl_setting_cache` and caches the cell for a bool, int, or enum until the registry generation changes; it does not cache the value.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions override relift_setting_str relift_setting_binding relift_setting_binding_value" code=false -->
| C function |
| --- |
| `const char *relift_setting_str(const char *key)` |
| `const char *relift_setting_binding(const char *key)` |
| `float relift_setting_binding_value(const char *key)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions settings rl_setting_bool rl_setting_int rl_setting_enum rl_setting_float rl_setting_choice rl_setting_str rl_setting_binding rl_setting_cell rl_setting_cached" code=false -->
| C function |
| --- |
| `bool rl_setting_bool(const char *key)` |
| `int64_t rl_setting_int(const char *key)` |
| `uint32_t rl_setting_enum(const char *key)` |
| `double rl_setting_float(const char *key)` |
| `int64_t rl_setting_choice(const char *key, const char *name)` |
| `const char *rl_setting_str(const char *key)` |
| `const char *rl_setting_binding(const char *key)` |
| `const uint64_t *rl_setting_cell(const char *key, rl_setting_type type)` |
| `uint64_t rl_setting_cached(const char *key, rl_setting_type type, rl_setting_cache *c)` |
<!-- /docgen:output -->

No C callback runs just because a mod or setting is applied live. On guests that attach bundled mods to the frame loop, updates are applied at a present boundary: the settings frame step runs before the mod frame step, patch data is restored or reapplied, and the new on flags are published for hooks and filters. A rejected dependency can leave the requested setting different from the actual enabled state. To read actual flags, use `rl_mod_on(index)`, or obtain one `rl_mods_snapshot()` and query several flags with `rl_mod_snapshot_on(snapshot, index)`. A snapshot stays valid until the calling thread requests another snapshot or exits. `rl_mods_snapshot()` can return `NULL` before the first publication or if it cannot pin the snapshot. The lifted-code interface `rl_mods_words()` uses a separate pin with the same thread-local lifetime. `rl_mod_snapshot_count` returns the number of flags, zero for `NULL`. `RL_MOD_ID` is the generated index of the current mod; indices are not a stable identifier between builds. When a mod must undo a side effect on disable, do not put that cleanup solely in a hook that stops running when the mod turns off.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions mods rl_mod_on rl_mods_snapshot rl_mod_snapshot_on rl_mod_snapshot_count" code=false -->
| C function |
| --- |
| `bool rl_mod_on(uint32_t index)` |
| `const rl_mod_snapshot *rl_mods_snapshot(void)` |
| `bool rl_mod_snapshot_on(const rl_mod_snapshot *s, uint32_t index)` |
| `uint32_t rl_mod_snapshot_count(const rl_mod_snapshot *s)` |
<!-- /docgen:output -->

## Input and frames

`rl_pad(player)` and `rl_pad_read(player)` return the last published `rl_pad_state` after bindings and input scripts but before mod filters. Player indices start at 0. A slot that has not been published, or an out-of-range slot, reads disconnected with all fields zero. `connected` is `bool`, `buttons` is a `uint32_t` mask, and the four `float` axes `lx`, `ly`, `rx`, and `ry` range from -1 to 1 with right and up positive. `RL_PAD_ALL` is the mask of all `enum rl_pad_button` values; `RL_PAD_PLAYERS` is the slot count.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py enum pad rl_pad_button" code=false -->
| `rl_pad_button` | Value |
| --- | --- |
| `RL_PAD_A` | `1u << 0` |
| `RL_PAD_B` | `1u << 1` |
| `RL_PAD_X` | `1u << 2` |
| `RL_PAD_Y` | `1u << 3` |
| `RL_PAD_LSTICK` | `1u << 4` |
| `RL_PAD_RSTICK` | `1u << 5` |
| `RL_PAD_L` | `1u << 6` |
| `RL_PAD_R` | `1u << 7` |
| `RL_PAD_ZL` | `1u << 8` |
| `RL_PAD_ZR` | `1u << 9` |
| `RL_PAD_PLUS` | `1u << 10` |
| `RL_PAD_MINUS` | `1u << 11` |
| `RL_PAD_LEFT` | `1u << 12` |
| `RL_PAD_UP` | `1u << 13` |
| `RL_PAD_RIGHT` | `1u << 14` |
| `RL_PAD_DOWN` | `1u << 15` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions pad rl_pad_read" code=false -->
| C function |
| --- |
| `rl_pad_state rl_pad_read(uint32_t player)` |
<!-- /docgen:output -->

Switch publishes its controller state. GB/GBC, GBA, DS, and Sega Z80 guests publish player 0; only the controls present on that machine are meaningful. Start maps to `RL_PAD_PLUS` and Select to `RL_PAD_MINUS`; DS also exposes X and Y. Sega button 1 and 2 map to A and B. Nintendo 64 publishes by controller port, with Z on `RL_PAD_ZL` and C buttons reflected in the right stick. AArch64 Linux does not publish these gamepad snapshots.

`RL_PAD_FILTER(name)` defines a `void` callback with `uint32_t player` and `rl_pad_state *pad`. Switch invokes active filters in registration order before the guest reads the pad. The callback sees prior filters' edits; `rl_pad` still sees the unfiltered state. Clear or set button bits or change axes in `*pad`. A filter runs outside the guest hook context, so it cannot use registers, guest memory helpers, or guest calls. Do not block; coordinate with hook code using atomics. Direct registration takes a `rl_pad_filter_fn` of type `void(uint32_t player, rl_pad_state *pad, void *user)`, a `user` pointer, and the mod index (`-1` for always active). It returns 0 or -1 at `RL_PAD_FILTERS_MAX`. The macro performs registration at startup and discards that return value.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions frame rl_frame_count rl_frame_seconds rl_frame_picture rl_frame_watch_program rl_frame_program_seen rl_time_seconds rl_script_frame" code=false -->
| C function |
| --- |
| `uint64_t rl_frame_count(void)` |
| `float rl_frame_seconds(void)` |
| `void rl_frame_picture(uint32_t *width, uint32_t *height)` |
| `bool rl_frame_watch_program(const char *prefix)` |
| `uint64_t rl_frame_program_seen(const char *prefix)` |
| `double rl_time_seconds(void)` |
| `uint64_t rl_script_frame(void)` |
<!-- /docgen:output -->

- `rl_frame_count` counts reported presents, including handheld guest frames and Nintendo 64 VI frames. AArch64 Linux has no guest present publisher. `rl_frame_seconds` measures the last interval on the guest clock, driven by fixed-step time in scripted runs or a monotonic host clock otherwise. Before an interval is available it uses one period of `video.frame_cap`, or 1/60 second by default. `rl_time_seconds` reads that clock from an arbitrary origin, not wall-clock time. `rl_script_frame` is the script's separate frame counter and ignores frames held for blocking shader warm-up.
- `rl_frame_picture` returns the last published guest picture size, before window scaling, or zeroes before it is published. The Switch Vulkan display path publishes it. When mapping a host pointer to the picture, use `relift_picture_size` to query the window-facing picture size instead.
- On Switch, call `rl_frame_watch_program(prefix)` before using `rl_frame_program_seen(prefix)` to track the last frame in which a GPU program ran. The prefix is 8 to 64 lowercase hex characters from its shader key. Registration returns false on a bad prefix or if `RL_FRAME_WATCHES` slots are full; only registration of a new prefix takes a lock. The query returns 0 before a match.

The port helpers work where a guest and its window or input backend expose the named controls. Unknown ports or controls read as zero. `relift_input_hold` overrides a control until released or 30 presents pass without renewal. `relift_input_claim` reserves the host inputs in a binding setting for the mod until released or the same timeout; the binding value remains readable. `relift_input_key_tilt` changes the share of a keyboard-driven stick tilt for that duration, without changing the gamepad or mouse.

`relift_mouse_delta` consumes scaled motion (right and up positive) in captured `delta` mode; `relift_mouse_give_back` returns unused motion to stick bindings. `relift_pointer` consumes button presses and wheel motion and reports normalized coordinates from the top left, held and pressed button masks, and wheel notches. It returns false outside the picture or while runtime menus or text entry are active. Calling it keeps the cursor visible and releases capture briefly; only read it while the game wants a pointer. `relift_wheel` consumes the wheel without switching pointer mode. These need a window with corresponding input. `relift_input_family` returns the current prompt family. `relift_input_prompt` fills an `rl_prompt` for a named control, or reports no binding. Its `kind` is an `enum rl_prompt_kind`; `half` is 0 for a whole input, 1 for its positive half, and -1 for its negative half. Interpret `value` by `kind`. For per-frame reads, `rl_ports_find` gives an `rl_control_ref` to pass to `rl_ports_read`; `RL_PORT_NONE` reads as zero. Use `relift_input_family_serial` to detect a family change, `relift_prompts_serial` to detect any prompt change, and `relift_prompts_code` to translate a prompt code before a guest caches its glyph.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions override relift_input relift_input_hold relift_input_release relift_input_claim relift_input_unclaim relift_input_key_tilt relift_mouse_delta relift_mouse_give_back relift_pointer relift_wheel relift_picture_size relift_input_family relift_input_family_serial relift_input_prompt relift_prompts_code relift_prompts_serial" code=false -->
| C function |
| --- |
| `float relift_input(const char *port, const char *control)` |
| `void relift_input_hold(const char *port, const char *control, float value)` |
| `void relift_input_release(const char *port, const char *control)` |
| `void relift_input_claim(const char *key)` |
| `void relift_input_unclaim(const char *key)` |
| `void relift_input_key_tilt(float share)` |
| `bool relift_mouse_delta(float *x, float *y)` |
| `void relift_mouse_give_back(float x, float y)` |
| `bool relift_pointer(float *x, float *y, uint32_t *buttons, uint32_t *pressed, int32_t *wheel)` |
| `int32_t relift_wheel(void)` |
| `bool relift_picture_size(uint32_t *width, uint32_t *height)` |
| `unsigned relift_input_family(void)` |
| `uint32_t relift_input_family_serial(void)` |
| `bool relift_input_prompt(const char *port, const char *control, rl_prompt *out)` |
| `uint32_t relift_prompts_code(uint32_t code)` |
| `uint32_t relift_prompts_serial(void)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions ports rl_ports_find rl_ports_read" code=false -->
| C function |
| --- |
| `rl_control_ref rl_ports_find(const char *port, const char *control)` |
| `float rl_ports_read(rl_control_ref ref)` |
<!-- /docgen:output -->

## Logging and observation

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions mods relift_log relift_recording relift_record_note relift_record_expected" code=false -->
| C function |
| --- |
| `void relift_log(const char *fmt, ...)` |
| `bool relift_recording(void)` |
| `void relift_record_note(const char *tag, const char *fmt, ...)` |
| `bool relift_record_expected(const char *tag, char *out, size_t size, uint64_t *frame)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions control relift_control_wants relift_publish" code=false -->
| C function |
| --- |
| `bool relift_control_wants(void)` |
| `bool relift_publish(const char *name, const char *json)` |
<!-- /docgen:output -->

`relift_log` writes a printf-style info line under the `mod` tag. It can be called from any thread. Gate per-frame logs behind a debug setting. On guests with input recording, `relift_recording` tells whether recording is active. `relift_record_note` adds a tagged line at the current frame when recording. `tag` is one word; commas and line breaks in the formatted text become spaces. During playback, `relift_record_expected` copies the newest unread note with that tag at or before the current frame into the caller's buffer and reports its frame. It returns false until a matching newer note is available.

`relift_control_wants` avoids sampling guest state when the [control bridge](control.md) has no request. `relift_publish` copies one named JSON value stamped with the current frame. The name may contain ASCII letters, digits, `_`, `.`, and `-`; the JSON must have no line break. It returns false when the bridge is off, an input is invalid, or the name table is full. Use `RL_CONTROL_NAME_MAX` and `RL_CONTROL_VALUE_MAX` for sizes, not including terminators. Socket I/O is on the bridge thread, not the publishing thread. The bridge starts from the guest's frame loop if configured.

`rl_app_set_area(name)` copies an area label for diagnostics, and `rl_app_area(out, cap)` reads it back. Use an empty string when there is no area. `rl_report_info_value` looks up runtime report metadata by key and can return `NULL`. `rl_app_is_game`, `rl_app_title` and `rl_app_icon_png` read the program's declared identity; a title or icon can be missing.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions appinfo rl_app_set_area rl_app_area rl_report_info_value rl_app_is_game rl_app_title rl_app_icon_png" code=false -->
| C function |
| --- |
| `void rl_app_set_area(const char *name)` |
| `size_t rl_app_area(char *out, size_t cap)` |
| `const char *rl_report_info_value(const char *key)` |
| `int rl_app_is_game(void)` |
| `const char *rl_app_title(const char *const *tags, size_t ntags)` |
| `const uint8_t *rl_app_icon_png(size_t *size)` |
<!-- /docgen:output -->

## Switch native hooks and patches

With `emit.exec = "native"` or `"both"`, the Switch build supports `RL_HOOK_ENTRY` only. The native stub calls the host hook before the first guest instruction; the original instruction runs unless the hook returns early. The first instruction must be movable to the stub. The build rejects a PC-relative first instruction such as a branch or literal load, and any instruction or return hook in a native build. With `"both"`, each path uses its own module addresses for `RL_ADDR`, including in static initializers. Lifted is the default for that build; selecting `RELIFT_CPU_EXEC=native` requires a supported AArch64 host. Native code uses identity-mapped memory and does not have lifted write marks.

A bundled executable patch is a manifest input, not a C macro. Do not write guest instruction bytes with the C memory helpers expecting already lifted code to change. In lifted mode, the build emits the patched instructions beside the originals at the modified sites. A lifted call uses the chosen patch alternatives for that call; an in-flight call does not restart if mods switch. The native path emits no such alternatives. Use lifted execution for bundled code-byte patches; build-time user patches are a separate input processed before code generation. Data writes are applied or restored by the guest at the boundary. If two mods touch one function, order them with `after` or make them `exclusive`. A bundled patch for which no file matches a loaded module's build ID is rejected. See the [mods reference](mods.md) for supported patch layouts and checks.

### Data and audio hooks

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py symbols callbacks" code=false -->
| Use | C form |
| --- | --- |
| Pad filter | `RL_PAD_FILTER(name)`, `int rl_pad_filter_add(rl_pad_filter_fn *fn, void *user, int32_t mod)` |
| GPU constant patch | `RL_PROGRAM_CONST(name, program, bank, word)`, `int rl_prog_const_add(const char *program, uint32_t bank, uint32_t word, rl_prog_const_fn *fn, int32_t mod)` |
| RomFS stand-in | `RL_ROMFS_STAND_IN(name, path, with, when)`, `int rl_romfs_stand_in_add(const char *path, const char *with, rl_romfs_when when, int32_t mod)` |
| Sound classification | `RL_SOUND_CLASSES(classify, ...)`, `int rl_pad_audio_classes(const rl_sound_class *classes, uint32_t n, rl_sound_classify_fn *classify, void *user, int32_t mod)` |
<!-- /docgen:output -->

- **GPU constants:** `RL_PROGRAM_CONST` defines a `float` callback with one `float value` parameter. It returns the float substituted for 4-byte word `word` in constant bank `bank` (`3` is the first game-bound bank). Give a shader-table key prefix of 8 to 64 lowercase hex digits, or `stage:` followed by the 16-digit lowercase hex stage hash from the shader tools. The runtime patches a copy for the matching draw or dispatch without changing guest memory. The callback runs while the mod is on, on a render thread, not in a hook context. Keep it fast; share state with hooks through atomics. `rl_prog_const_fn` is `float(float value)`; direct registration returns -1 for an invalid name, callback, or bank greater than 16, or at `RL_PROG_CONSTS_MAX`. Keep the program string alive for the run.
- **RomFS:** `RL_ROMFS_STAND_IN` serves a file at `with` from the same RomFS in place of `path`, with the substitute's size. Paths are relative to the image root with no leading slash. The `rl_romfs_when` test is `RL_ROMFS_NOT_ZSTD` (neither zstd frame nor zstd skippable magic), `RL_ROMFS_ZERO_START` (first 16 bytes all zero), or `RL_ROMFS_ALWAYS`. A conditional stand-in must pass the same test as undamaged. The substitution is selected when the image is opened with the mod enabled; a live toggle does not reopen it. Nothing is written to the dump. Direct registration returns -1 for a null path or at `RL_ROMFS_STAND_INS_MAX`; keep the path strings alive for the process. `rl_romfs_read` returns an allocated copy of a file (free it), or `NULL` if the file or reader is missing. `rl_romfs_list` enumerates the paths below an image directory. Do not put file I/O on a hot hook path.
- **Audio routing:** `RL_SOUND_CLASSES(classify, ...)` takes `rl_sound_class` records, each with `const char *setting` and `const char *name`, and a previously declared `rl_sound_classify_fn` of type `int32_t(void *user, rl_sound_read_fn *read, uint64_t addr, uint64_t size, uint32_t format, uint32_t *id)`. Its return is the zero-based class index or -1 for unclassified. `id` can supply a wave ID for logging. `rl_sound_read_fn` is `bool(uint64_t addr, void *bytes, uint64_t len)`; read guest sound data only through it. Routing settings are enums with `tv`, `controller`, and `both` choices. Only one classifier is registered; a later declaration replaces it. The callback runs on the audio thread and must not block. Share state with hooks through atomics. Direct registration returns -1 for an invalid declaration. The routing enum `rl_pad_route` names TV, pad, and both.

A source may consist only of constructors such as a pad filter or GPU patch; a CPU hook is not required. Use distinct callback names within a mod. Registration functions taking a mod index run only for that enabled mod (or unconditionally for `-1`); the macros pass the generated index and discard errors. The declarations are visible through the shared header, but RomFS, sound classification and NVN GPU constants are backed by the Switch guest, not by every guest that can compile the C.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions romfs rl_romfs_read rl_romfs_list" code=false -->
| C function |
| --- |
| `uint8_t *rl_romfs_read(const char *path, size_t *n)` |
| `void rl_romfs_list(const char *dir, void (*each)(void *user, const char *path), void *user)` |
<!-- /docgen:output -->

### Save data lifecycle

Register with `rl_mod_save_on_commit` from a constructor before guest startup, including when the first CPU hook runs after the game loads. A registration enables read tracking without changing which save the guest loads. Registration returns zero or a positive errno value. The runtime retains the callback and `userdata` for the process; pass `RL_MOD_ID` to dispatch only while the mod is enabled, or `-1` for unconditional dispatch.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions mod_save rl_mod_save_on_commit rl_mod_save_last_read" code=false -->
| C function |
| --- |
| `int rl_mod_save_on_commit(int mod, rl_mod_save_commit_fn fn, void *userdata)` |
| `int rl_mod_save_last_read(const char *mount, const char *const *names, size_t name_count, rl_mod_save_file *out)` |
<!-- /docgen:output -->

`rl_mod_save_last_read` copies the latest matching whole-file read to `out` and returns 1, or returns 0 without writing `out`. Pass an exact `mount` from a previous result, or `NULL` for any mount. `names` is an optional list of exact basenames: to choose the most recently read main or backup file without matching other files the game reads, pass both names together. Pass `NULL, 0` to accept any name. The Switch service records a read only when a successful `IFile::Read` from offset zero delivers all the file's bytes, not when a file is opened or read in separate partial requests. A read can observe the working copy, including not-yet-committed data.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py structs mod_save rl_mod_save_file" code=false -->
| C type | Members |
| --- | --- |
| `rl_mod_save_file` | `uint64_t user_id[2]`; `uint64_t size`; `uint64_t generation`; `uint8_t sha256[32]`; `char mount[4096]`; `char path[4096]`; `char name[4096]` |
<!-- /docgen:output -->

- `user_id` holds the guest's account ID as two words, or `{0, 0}` for a save without an account. On Switch the order is the same as in the save mount request.
- `mount` is the absolute host save directory, not the guest library's mount alias. `path` is the resolved file path in that directory, never a journal working path. `name` is its basename. Use the account and full path to distinguish slots, including backups and saves with the same basename in different directories.
- `size` is the byte count. `sha256` holds 32 raw digest bytes for the content delivered by the read or present after the commit; the read's digest can differ from the committed file at `path`.
- `generation` is zero for reads. Files reported by one successful commit have the same nonzero generation, which increases over commits that produce events in this process. A commit does not replace the read record.

Current publishers are the Switch and Switch 2 save-data filesystem service. A successful commit reports each created or successfully modified file that remains in the save directory once, under its final name. Flush, closing handles, failed commits, deletes and commits without changes do not emit a file event. Other guests return no read records and publish no events until they implement the lifecycle.

The callback runs synchronously on the caller's filesystem commit path with no save tracking lock held, not inside a CPU hook. The pointer is valid only during the call. Keep callbacks to a small copy or queue submission; do file I/O, sidecar serialization and other blocking work elsewhere. Calls from concurrent filesystem requests can overlap; use `generation` if order matters. When a mod registers, whole-file reads hash the bytes already being read, and a commit hashes only the files it reports. If tracking cannot allocate a record or hash a file, it skips that record rather than changing the guest operation's result. No save data is hashed or tracked without a registration.

Browser cartridge saves flush periodically, typically within one or two seconds of a change, and request a flush when the page becomes hidden. A pagehide request is best effort: a tab or browser can terminate before it completes. Abrupt termination can lose changes made since the last confirmed flush, and failed storage writes may delay persistence longer.

This example registers before the guest starts, notes commits for two slot names, and queries the last actual read of either slot. A sidecar worker should copy the metadata it needs, key by account and file, and compare the digest before applying saved state.

<!-- docgen:code file=check/mod-api/switch/save_events.c -->
```c
#include <relift/mod.h>

#include <stdatomic.h>

static _Atomic uint64_t saved_generation;

static void on_save_commit(const rl_mod_save_file *file, void *userdata)
{
    (void)userdata;
    if (strcmp(file->name, "slot.dat") == 0 || strcmp(file->name, "slot.bak") == 0)
        atomic_store(&saved_generation, file->generation);
}

__attribute__((constructor)) static void start_save_tracking(void)
{
    rl_mod_save_on_commit(RL_MOD_ID, on_save_commit, NULL);
}

int example_loaded_slot(rl_mod_save_file *out);

int example_loaded_slot(rl_mod_save_file *out)
{
    const char *names[] = { "slot.dat", "slot.bak" };
    return rl_mod_save_last_read(NULL, names, 2, out);
}
```
<!-- /docgen:code -->

### Atomic mod files

Include `<relift/mod.h>` in a bundled mod. Use `RL_MOD_ID` after the runtime has selected the bundled mods, not from a constructor. These operations are synchronous and can block on storage. Keep them off time-sensitive hooks. The [public header](../../runtime/core/include/relift/mod_file.h) and [compilable Switch example](../../check/mod-api/switch/mod_files.c) cover both scopes.

| Operation | Contract |
| --- | --- |
| `rl_mod_file_scope_open(mod, &scope)` | Open or create a game-wide directory for this bundled mod under the runtime save folder, `mod-data/<id>/global/`. Use for preferences that do not belong to one slot. |
| `rl_mod_file_scope_from_save(mod, &event, &scope)` | Use an exact copy of a published save read or commit. The publisher pins the parent of the save mount. For a mount at `root/user-1`, the mod writes to `root/.relift-mods/<id>/`, **not** inside `user-1`. The ID includes game, bundled mod key, user, mount basename and guest-relative filename, not generation or contents. |
| `rl_mod_file_read(scope, name, data, capacity, &size)` | Read one complete file. On success, `size` is the byte count. Query with `NULL, 0` for the buffer and capacity. An empty file succeeds; `RL_MOD_FILE_TOO_SMALL` reports the required size without copying. A concurrent replacement can change the size before a retry. Discard the buffer on I/O error. |
| `rl_mod_file_write(scope, name, data, size)` | Replace one complete file, including an empty file (`NULL, 0`). The runtime writes and flushes an exclusive stage in the same directory, publishes it by rename and requests a directory flush. Competing publications replace one another; there is no read-modify-write lock. |
| `rl_mod_file_scope_close(scope)` | Release the owned scope once after all its users finish. Passing `NULL` is harmless. Do not copy or free the opaque object. |

Open returns an owned `rl_mod_file_scope *` through its output parameter, or sets it to `NULL` on failure. Acquire a save scope promptly: the runtime retains directory capabilities for the latest 32 publications, not every entry in the read history. An open scope outlives eviction. The runtime does not open paths supplied in a public event. Do not edit an event, construct one by hand, or fall back to a game-wide scope if a save scope is unavailable.

Pass one basename of 1–128 ASCII letters, digits, underscores, dashes or dots. A dot cannot be first or last. No path separators, drive prefixes, spaces or subdirectories are accepted. Avoid names differing only by case. The directory names are private implementation details. Scopes separate files by convention for native mods; they do not sandbox arbitrary native C.

All calls except close return `rl_mod_file_result`:

| Result | Meaning |
| --- | --- |
| `RL_MOD_FILE_OK` | The operation succeeded. |
| `RL_MOD_FILE_INVALID` | Invalid argument, name or bundled mod index. |
| `RL_MOD_FILE_UNAVAILABLE` | No matching retained publication or no usable directory capability. |
| `RL_MOD_FILE_NOT_FOUND` | The requested file does not exist. |
| `RL_MOD_FILE_TOO_SMALL` | Allocate space for the reported size and retry the read. |
| `RL_MOD_FILE_IO` | An allocation, access, I/O or publication operation failed. |
| `RL_MOD_FILE_COMMITTED_UNCERTAIN` | Publication succeeded but directory durability was not confirmed. Retrying the same bytes is safe, but it can replace a newer concurrent write. |

Journal swaps and recovery leave the sibling directory alone. The mod file and the game save are **not one transaction**. If matching a specific save matters, store the save digest with the payload and check it on load. A save rollback or deletion does not roll back or delete mod data. Host support for persistence and directory flushes varies; a successful virtual filesystem operation alone does not guarantee browser storage persistence.

<!-- docgen:code file=check/mod-api/switch/mod_files.c -->
```c
#include <relift/mod.h>

RL_PAD_FILTER(mod_files_registration) {
    (void)player;
    (void)pad;
}

rl_mod_file_result example_mod_files(const rl_mod_save_file *event, int save, uint8_t *value);

rl_mod_file_result example_mod_files(const rl_mod_save_file *event, int save, uint8_t *value)
{
    rl_mod_file_scope *scope;
    rl_mod_file_result result = event ? rl_mod_file_scope_from_save(RL_MOD_ID, event, &scope)
                                      : rl_mod_file_scope_open(RL_MOD_ID, &scope);
    if (result != RL_MOD_FILE_OK)
        return result;
    if (save) {
        result = rl_mod_file_write(scope, "mode.bin", value, 1);
    } else {
        size_t bytes;
        result = rl_mod_file_read(scope, "mode.bin", value, 1, &bytes);
        if (result == RL_MOD_FILE_OK && bytes != 1)
            result = RL_MOD_FILE_INVALID;
    }
    rl_mod_file_scope_close(scope);
    return result;
}
```
<!-- /docgen:code -->

### Host decoding

On Switch, `#include <relift/zstd.h>` to replace a guest zstd decode with the host decoder. The opaque `rl_zstd_dict` and `rl_zstd_stream` types hold a dictionary reference and one streaming decode. Get a dictionary with `rl_zstd_dict_get` from guest bytes and an identity that changes if the game replaces the dictionary. The content is not copied and must remain valid; use `rl_zstd_dict_put` when done. Decode whole frames, including a sequence with skippable frames, with `rl_zstd_decode_frames`. For one frame in pieces, begin a stream, read exactly the byte count returned by `rl_zstd_stream_want`, pass the piece, and repeat until it returns zero, then end the stream. Size results can encode errors; test them with `rl_zstd_is_error` and check output-space failure with `rl_zstd_room_error`. `rl_zstd_frame_info` distinguishes `RL_ZSTD_FRAME_OK`, `RL_ZSTD_FRAME_BAD` and `RL_ZSTD_FRAME_UNKNOWN_SIZE`.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions zstd" code=false -->
| C function |
| --- |
| `bool rl_zstd_is_error(size_t r)` |
| `bool rl_zstd_room_error(size_t r)` |
| `rl_zstd_dict *rl_zstd_dict_get(uint64_t key, const void *content, size_t size, uint32_t id, bool entropy, const void *ident, size_t ident_size)` |
| `void rl_zstd_dict_put(rl_zstd_dict *d)` |
| `size_t rl_zstd_decode_frames(void *dst, size_t room, const void *src, size_t n, rl_zstd_dict *d)` |
| `int rl_zstd_frame_info(const void *src, size_t n, uint64_t *content)` |
| `rl_zstd_stream *rl_zstd_stream_begin(rl_zstd_dict *d)` |
| `size_t rl_zstd_stream_want(rl_zstd_stream *s)` |
| `size_t rl_zstd_stream_piece(rl_zstd_stream *s, void *dst, size_t room, const void *src, size_t n)` |
| `void rl_zstd_stream_end(rl_zstd_stream *s)` |
<!-- /docgen:output -->

This Switch fixture consumes one button while a shoulder button is held, halves a shader constant, and substitutes a fallback file when the original does not start with zstd magic. It has no CPU hooks. The shader key and paths are synthetic; `mods check` compiles the declarations without running the callbacks or looking for these assets.

<!-- docgen:code file=check/mod-api/switch/callbacks.c -->
```c
#include <relift/mod.h>

RL_PAD_FILTER(mask_second_button) {
    if (player == 0 && (pad->buttons & RL_PAD_L))
        pad->buttons &= ~RL_PAD_B;
}

RL_PROGRAM_CONST(scale_light, "01234567", 3, 0) {
    return value * 0.5f;
}

RL_ROMFS_STAND_IN(texture, "textures/old.zs", "textures/fallback.zs", RL_ROMFS_NOT_ZSTD)
```
<!-- /docgen:code -->

## Picture and HUD helpers

These helpers are declared in the common runtime headers. Effects that depend on the current renderer, host picture pipeline, or guest scene detection take effect only where that path is active. The Switch Vulkan guest supplies the scene-upscale and program-watch paths; do not assume they run on a cartridge or AArch64 Linux guest.

- **Picture grade and sides:** `rl_grade_neutral` initializes an `rl_grade` to identity parameters. The type holds display-space exposure, input levels, per-channel lift, gamma and gain, contrast, saturation, vibrance, film-curve mix, and sharpening. `rl_grade_ask` copies a grade for the host picture pipeline and overrides the player's `picture.grade` while renewed at least every 30 guest frames. `rl_post_sides` sets a fraction of width at each edge (at most 0.5) to `RL_SIDES_BLUR` or `RL_SIDES_BLACK`; `RL_SIDES_OFF` or 0 clears it. The setting lasts until changed, including after the hook stops. `rl_post_sides_now` reads the last style and fraction.
- **Temporal upscaling:** `rl_jitter_now` supplies an `rl_jitter` only while the renderer offers a temporal upscaler. `pixels` and `ndc` are x right, y down; invert y when applying to y-up clip space. The returned render size and phase count describe the sequence. `rl_jitter_halton`, `rl_jitter_pixels`, and `rl_jitter_phases` compute the sequence without a running upscaler. `rl_scene_upscale_ask` copies an `rl_scene_upscale` description of the guest's dispatch, bound inputs and output, transfer (`RL_UPSCALE_TRANSFER_*`), and an `rl_scene_camera` with camera offsets. Requests lapse after 30 guest frames. `rl_scene_upscale_asked` reads the current request, `rl_upscale_lod_bias` reads the bias for that scene, and `rl_upscale_lod_bias_for` computes it from a choice and render shares. `rl_upscale_share` reports the selected render share or zero for default game size. `rl_hwprofile_get` copies an `rl_hw` profile when GPU facts are available; unknown facts are zero or false.

### HUD layout

The HUD planner fits 2D layouts to a picture with a different aspect ratio than the game's design. Connect it to three game sites:

1. When a pane finishes its transform, call `rl_hud_parent` with the parent key (0 for none), then `rl_hud_placed` with the pane and its current translation, size, and anchors. Add `dx` and `dy` to the translation. Apply `fit` to a menu root's transform on a narrower picture. A pane drawn without a size query can use `wide` and `tall` in its transform instead.
2. When the game reads the drawn size, call `rl_hud_size` to apply the plan to the width and height.
3. When the game would skip a clean transform, mark it dirty while `rl_hud_force` is nonzero.

Set up the planner with `rl_hud_setup`. Its `rl_hud_game` callbacks classify a new pane, test whether the pane still belongs to its group, and optionally name it for logs. Pass stable pane and layout keys; callbacks run on the calling thread and must not recursively enter the planner. Each frame, `rl_hud_set_shape` takes the current aspect ratio, design canvas, and player's positioning options, and reports whether the shape plan is active. `rl_hud_tick` plans once per presented frame. `rl_hud_scale` gives projection factors; `rl_screen_aspect` gives the display or configured headless aspect, or 0 if unknown.

A placement group uses numbers 1 through `RL_HUD_PLACES`; 0 means none. `RL_HUD_IS_PLACED` lets a non-HUD layout participate without shape planning. `rl_hud_set_place` moves a group by fractions of the picture width and height, right and up positive, and scales it about its center. At the group head, apply `place_scale`, then add `place_x` and `place_y`. If drawn bounds are not visible through the panes, give them in canvas units with `rl_hud_set_place_box`. The group stays on the picture where it fits.

For an extended menu, give `rl_hud_shape.menus` a nonzero value. Classify manually placed pages with `RL_HUD_PAGE` or `RL_HUD_CANVAS` according to whether they have their own canvas. `RL_HUD_STRIP` widens the spacing of a strip (`page_stride` is the original page spacing) and `RL_HUD_PAGES` widens the spacing for pages inside a strip. `RL_HUD_GROW` widens a panel; `RL_HUD_KEEP_WIDE` keeps a list in place while widening its stored width. Use `move.set_width` and, before the first layout, `rl_hud_built` to get its replacement width (zero means unchanged). `RL_HUD_KEEP_TAB` keeps a pane over the marked menu. For `RL_HUD_SPLIT` backgrounds, `rl_hud_split` reports the extra width for splitting up the drawing, or zero when unneeded. Set `rl_hud_pane.clip` when the pane clips its contents. Set `RELIFT_HUD_LOG` to a count to log root layouts and the first changes of the plan after the shape changes.

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py structs hud rl_hud_class rl_hud_game rl_hud_shape rl_hud_pane rl_hud_move" code=false -->
| C type | Members |
| --- | --- |
| `rl_hud_class` | `uint8_t kind`; `uint8_t rule`; `uint8_t flags`; `uint8_t place` |
| `rl_hud_game` | `rl_hud_class (*classify)(uint64_t pane, uint64_t group)`; `int (*alive)(uint64_t pane, uint64_t group)`; `void (*name)(uint64_t pane, uint64_t group, char *buf, size_t n)` |
| `rl_hud_shape` | `float ratio`; `float design`; `float half_w, half_h`; `int edges`; `float reach`; `float surround`; `float full`; `int fill`; `int menus`; `float page_stride` |
| `rl_hud_pane` | `uint64_t key, group`; `float x, y`; `float w, h`; `uint8_t anchor_x, anchor_y`; `uint8_t drawn`; `uint8_t part`; `uint8_t clip`; `uint8_t own_width`; `float stored_w` |
| `rl_hud_move` | `float dx, dy`; `float fit`; `float wide, tall`; `float place_scale, place_x, place_y`; `float set_width` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py enum hud rl_hud_kind" code=false -->
| `rl_hud_kind` | Value |
| --- | --- |
| `RL_HUD_PLAIN` | `0` |
| `RL_HUD_FIXED` | `1` |
| `RL_HUD_WHOLE` | `2` |
| `RL_HUD_HELD` | `3` |
| `RL_HUD_PAGE` | `4` |
| `RL_HUD_CANVAS` | `5` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py enum hud rl_hud_rule" code=false -->
| `rl_hud_rule` | Value |
| --- | --- |
| `RL_HUD_AUTO` | `0` |
| `RL_HUD_KEEP` | `1` |
| `RL_HUD_LOOK` | `2` |
| `RL_HUD_WIDEN` | `3` |
| `RL_HUD_LEFT` | `4` |
| `RL_HUD_RIGHT` | `5` |
| `RL_HUD_SLIDE` | `6` |
| `RL_HUD_MARK` | `7` |
| `RL_HUD_IN_RIGHT` | `8` |
| `RL_HUD_KEEP_WIDE` | `9` |
| `RL_HUD_GROW` | `10` |
| `RL_HUD_STRIP` | `11` |
| `RL_HUD_PAGES` | `12` |
| `RL_HUD_SPLIT` | `13` |
| `RL_HUD_KEEP_TAB` | `14` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py enum hud rl_hud_flag" code=false -->
| `rl_hud_flag` | Value |
| --- | --- |
| `RL_HUD_IS_HUD` | `1` |
| `RL_HUD_IS_FULL` | `2` |
| `RL_HUD_IS_FILL` | `4` |
| `RL_HUD_IS_PLACED` | `8` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions hud rl_hud_setup rl_hud_set_shape rl_hud_set_place rl_hud_set_place_box rl_hud_tick rl_hud_parent rl_hud_placed rl_hud_force rl_hud_size rl_hud_scale rl_screen_aspect rl_hud_split rl_hud_built" code=false -->
| C function |
| --- |
| `void rl_hud_setup(const rl_hud_game *g)` |
| `int rl_hud_set_shape(const rl_hud_shape *s)` |
| `void rl_hud_set_place(int place, float x, float y, float scale)` |
| `void rl_hud_set_place_box(int place, float x0, float x1, float y0, float y1)` |
| `void rl_hud_tick(void)` |
| `void rl_hud_parent(uint64_t parent)` |
| `void rl_hud_placed(const rl_hud_pane *p, rl_hud_move *move)` |
| `uint32_t rl_hud_force(void)` |
| `void rl_hud_size(uint64_t key, float *w, float *h)` |
| `void rl_hud_scale(float *qx, float *qy)` |
| `float rl_screen_aspect(void)` |
| `float rl_hud_split(uint64_t key)` |
| `float rl_hud_built(uint64_t key, uint64_t group, float stored_w)` |
<!-- /docgen:output -->

### Picture and upscale declarations

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py structs grade rl_grade" code=false -->
| C type | Members |
| --- | --- |
| `rl_grade` | `float exposure`; `float levels[2]`; `float lift[3]`; `float gamma[3]`; `float gain[3]`; `float contrast`; `float saturation`; `float vibrance`; `float film`; `float sharpness` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py structs jitter rl_jitter" code=false -->
| C type | Members |
| --- | --- |
| `rl_jitter` | `float pixels[2]`; `float ndc[2]`; `uint32_t width, height`; `uint32_t phases` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py structs scene_upscale rl_scene_camera rl_scene_upscale" code=false -->
| C type | Members |
| --- | --- |
| `rl_scene_camera` | `uint32_t stage, bank`; `uint32_t view_projection`; `uint32_t projection`; `uint32_t target_size` |
| `rl_scene_upscale` | `char program[128]`; `uint32_t color_texture, out_image`; `uint32_t color_transfer`; `rl_scene_camera camera`; `bool clip_y_up, depth_minus_one`; `float game_share`; `char detail_program[17]`; `uint32_t detail_offset, detail_tile` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions post rl_post_sides rl_post_sides_now" code=false -->
| C function |
| --- |
| `void rl_post_sides(float x0, int style)` |
| `int rl_post_sides_now(float *x0)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions grade rl_grade_neutral rl_grade_ask" code=false -->
| C function |
| --- |
| `void rl_grade_neutral(rl_grade *g)` |
| `void rl_grade_ask(const rl_grade *g)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions jitter rl_jitter_now rl_jitter_halton rl_jitter_pixels rl_jitter_phases" code=false -->
| C function |
| --- |
| `bool rl_jitter_now(rl_jitter *out)` |
| `float rl_jitter_halton(uint32_t index, uint32_t base)` |
| `void rl_jitter_pixels(uint64_t frame, uint32_t phases, float out[2])` |
| `uint32_t rl_jitter_phases(uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions scene_upscale rl_scene_upscale_ask rl_scene_upscale_asked rl_upscale_lod_bias rl_upscale_lod_bias_for" code=false -->
| C function |
| --- |
| `void rl_scene_upscale_ask(const rl_scene_upscale *d)` |
| `bool rl_scene_upscale_asked(rl_scene_upscale *out)` |
| `float rl_upscale_lod_bias(void)` |
| `float rl_upscale_lod_bias_for(uint32_t choice, float share, float game_share)` |
<!-- /docgen:output -->

<!-- docgen:output exec="python3 -B scripts/docs/mod-api.py functions hwprofile rl_upscale_share rl_hwprofile_get" code=false -->
| C function |
| --- |
| `float rl_upscale_share(void)` |
| `bool rl_hwprofile_get(rl_hw *out)` |
<!-- /docgen:output -->

## Limits and errors

The source scanner rejects malformed hook declarations, bad `RL_ADDR` forms, unsupported register names or positional indices, misplaced bindings, repeated local names, duplicate hooks of one kind at the same module and offset within a source, and early-return macros in non-entry hooks. `RL_HOOK` must name a discovered instruction; entry and return hooks must name a discovered function entry, and a return hook also needs a recognized return. Such placement errors need the guest image to diagnose. The generated code handles at most 12 bindings per hook. Offline checks also reject unpinned Switch modules or hook offsets not aligned to four bytes, and DS hook offsets not aligned to two bytes. Only Switch `RL_ADDR` references are checked against pinned build modules; DS checks the module name pattern and GB requires `rom`. The C compiler rejects invalid types or unavailable macros, a call with more than the guest's supported arguments, an assignment to a const guest-struct field, and `-Wall` warnings in `relift mods check`. Compiler diagnostics retain the source's file and line.

The [mods reference](mods.md) separates no-dump checks from placement and verification. Offline checks compile for Switch, GB/GBC, and DS, but do not link or execute the hooks. For example, they do not test whether a callback's guest layer actually calls it, whether a memory address is valid, or whether a guest call returns. For other supported guests use a build to check real hook sites.

Each C example on this page is included directly from a [compile-check fixture](../../check/mod-api/README.md). The fixture projects use only synthetic addresses and declare no guest data. The placeholder Switch fingerprints are for checking the fixture source and site list only; they do not verify a dump.
