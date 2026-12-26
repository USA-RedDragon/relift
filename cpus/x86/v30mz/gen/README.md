# V30MZ lifting templates from Sail

`src/lift/generated/v30mz.rs` in `cpus/x86/v30mz` holds one Rust function per
opcode byte (the seven prefix bytes have none: the decoder takes them and
gives what they leave to the opcode's template) and per interrupt entry
(256), generated from the Sail model in `cpus/x86/v30mz/sail`: the 16-bit
x86 base `x86-16.sail` with the V30MZ overlay `v30mz.sail` loaded on it
(our own work, MIT, with ares' ISC notice for the parts ported from its
V30MZ core) by this crate on the shared Sail frontend `core/sail`. Neither
the generator nor Sail is needed to build.

The functions declared in `x86-16.sail` with `val` and no body are the
cut line (`src/cut.rs`); their lift-time side is
`cpus/x86/v30mz/src/lift/rt.rs`. A crate on the same base (`cpus/x86/x16`)
writes its own cut layer and `St` for the same declarations:

| Function | Meaning |
|---|---|
| `MemFetch(sreg, ip, clk)` | an instruction byte at `sreg:ip`, known at lift time (`sreg` is always `SR_CS`) |
| `MemRead(sreg, off, second, clk)`, `MemWrite(sreg, off, byte, second, clk)` | one byte at segment register number `sreg` (`SR_ES` `SR_CS` `SR_SS` `SR_DS` = 0 to 3, 4 and 5 for FS and GS, `SR_ABS` = 7 for no segment) and offset `off`, after `clk` clocks; `second` marks a word's second byte. The cut side makes the address: in real mode the register times 16 plus `off`, modulo 1 MiB |
| `PortRead(port, second, clk)`, `PortWrite(port, byte, second, clk)` | one byte of the port space |
| `SpendIf(cond, n, clk)` | `n` clocks when `cond` holds at run time, outside the model's clock (the repeat prefixes' clocks) |
| `Cycles(n)` | the instruction's clocks in all |
| `BranchAt(cs:ip, kind, clk)` | a control transfer |
| `Decide(cond)` | a run-time condition whose taken path makes bus accesses: two blocks |
| `Again(cond)` | a repeated string instruction runs once more |
| `V30_Halt()` | HLT, for the per-CPU layer |
| `variant()` | the variant the templates are generated for, fixed at lift time |
| `GetR8`, `SetR8`, `GetR16`, `SetR16`, `GetSeg`, `SetSeg` | registers by a number known at lift time |
| `SegOf(sreg)` | the segment register number of the override prefix, or `sreg` without one |

The base also reads the lift-time registers `PC` (the IP of the opcode
byte; in an interrupt entry the return IP, read from the `ret` slot),
`CSB` (the code segment), `PreRep` and `PreReps` (what the repeat prefixes
leave).

The profile functions are the base's places a variant changes, each with
the real-mode 8086/80186 behaviour in the base; an overlay replaces them by
name:

| Function | Base | V30MZ overlay |
|---|---|---|
| `LoadSeg(sreg, value)` | every segment register write (MOV, POP, LES, LDS, far JMP, CALL and RET, IRET, interrupt entry): writes the register | base |
| `IntVector(vector)` | the `(cs, ip)` of an interrupt: the vector table at 0:4n | base |
| `IntFlags()` | the PSW bits an interrupt clears: IE, BRK | also sets MD |
| `PSW_read()`, `PSW_write(v)` | bits 12 to 15 read as 1 | bit 15 is MD |
| `RegAddr(rm)` | a ModRM register form where LEA, LES or LDS need an address: INT 6 | ares' register pairs |
| `ShiftSix(x, n, sz)` | field 6 of the shift group: shift left | writes 0 |
| `Grp3One(m, sz)` | field 1 of F6/F7: TEST | waits |
| `Grp4Byte()`, `Grp4Seven()` | FE fields 2 to 6 and FE/FF field 7: INT 6 | FF's word forms; waits |
| `MulFlags()`, `DaaV(v)`, `AaaFlags(adj)` | the flags the manuals leave undefined: kept | ares' values |
| `Cost_*` lets | the cycle table: 0 | ares' clocks |

### Operand width

The operand helpers (`Tr`, `Sx`, `Msb`, `Msb2`, `SetSZP`, `Add`, `Sub`,
`Logic`, `Alu`, `Inc`, `Dec`, `Neg`, `MulU`, `MulI` (twice the width),
`Shift`, `ShiftSix`, `Grp3One`) are generic in the width of the value
(`forall 'n. bits('n)`, widths from `length(x)`) and take the operand size
`sz` (1, 2 or 4) separately. The base passes 16-bit values and sizes 1 and
2; since `sz` is known at lift time, the size-4 branches generate nothing,
and the V30MZ templates are the same as with 16-bit helpers.

32-bit operands (the 66 prefix of 386-16 code) belong in the overlay of
the crate that has them (`cpus/x86/x16`): it replaces the size-dependent
accessors `Rsz`, `Rsz_write`, `Acc`, `Acc_write`, `Rd`, `Wr`, `GetReg`,
`SetReg`, `GetMem`, `SetMem` and `ImmSz` (and `Push`/`Pop` for 32-bit
stack words) with versions that carry `bits(32)` and handle `sz == 4`,
declares the 32-bit registers and their cut functions, and passes 32-bit
values to the generic helpers above, whose size-4 branches then apply.
32-bit addressing (the 67 prefix) is likewise the overlay's: its ModRM and
offset arithmetic, over the same `MemRead`/`MemWrite` cut by segment
register number. The V30MZ never runs those paths, so the base keeps
16-bit values (widening them to 32 bits added 42% to the V30MZ's IR
operations with no way to fold it back).

## Variants

One base serves every 16-bit x86 CPU (8086, 80186, V30, V30MZ, 286,
386-16), so a CPU is a variant: the base `sail/x86-16.sail`, a list of
overlay files loaded over it in order, and a member of the base's
`Variant` enum.

- `x86-16.sail` declares `enum Variant` (new members go at the end) and
  the cut function `variant()`, which the generator fixes to the variant it
  runs for: a base clause tests it at lift time (`Has186()` gates the
  80186 forms), so no run-time code depends on it.
- The base keeps the 8086/80186 behaviour; every place a CPU departs from
  it is a profile function of the base (the table above) or a decode
  clause, and the cycle table is the base's `Cost_*` lets (0 there).
- An overlay (`Model::load_overlay`) replaces those functions and lets by
  name, adds registers and functions, and puts its `function clause
  __DecodeBase` clauses before the base's, so they win: `v30mz.sail`
  turns the 80186 invalid-opcode traps into no-ops, the ESC opcodes into
  two-byte no-ops and FE into FF's forms, and gives ares' cycle table. A V30
  overlay (`v30.sail`) adds the NEC forms the same way; a crate for 286 and
  386-16 code (`cpus/x86/x16`) loads the base with its own overlays and
  its own cut line.
- `gen --variant NAME SAIL_LIB BASE OVERLAY...` writes one file per variant
  (`src/lift/generated/v30mz.rs`), and `census.tsv` counts the templates of
  that variant.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/x86/v30mz/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`a4`, `f7`, `irq08`) or why
one fails:

    relift-cpu-x86-v30mz-gen try --variant v30mz "$DIR/lib" \
        cpus/x86/v30mz/sail/x86-16.sail cpus/x86/v30mz/sail/v30mz.sail f7 irq08
