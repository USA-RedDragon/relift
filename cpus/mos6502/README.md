# cpus/mos6502

The MOS 6502 family frontend (`relift-cpu-mos6502`): the NMOS 6502 (and
6507), the Ricoh RP2A03 of the NES, the 65SC02, the Synertek, Rockwell and
WDC 65C02 and the Hudson HuC6280, with the decoder
that picks an instruction's template and the lifter to `relift-ir`. Every template is
generated from our own Sail model `sail/mos6502.sail` (`gen/README.md`); the
generated file is committed.

All 256 opcodes have a template: the documented ones, the stable
undocumented ones (LAX SAX DCP ISC SLO RLA SRE RRA ANC ALR ARR SBX LAS and
the NOPs) and the unstable ones as SingleStepTests 65x02 records them (ANE
and LXA with the constant 0xEE; SHA SHX SHY TAS store the value AND the
high address byte plus one, which becomes the high address byte on a page
crossing). The twelve JAM opcodes call the intrinsic `JAM` names and jump
to themselves. Decimal ADC and SBC (and ARR) follow the NMOS flags.

The 65C02 family is one template set per member (`Variant::set`; the
65SC02 and the Synertek 65C02 share one): the CMOS instructions (BRA, STZ,
TRB, TSB, PHX PHY PLX PLY, INC A, DEC A, BIT immediate and indexed, the
`(zp)` mode, JMP `(abs,X)`), JMP `(abs)` without the page wrap, decimal
ADC and SBC with valid N and Z and one more cycle, the undefined opcodes
as NOPs of their widths and cycles, and the CMOS dummy accesses (the last
operand byte again on an indexed page crossing, a read in place of the
first write of a read-modify-write). RMB SMB BBR BBS are on Rockwell and
WDC; WAI and STP (intrinsics `WAI`, `STP`) on WDC.

Each bus cycle is an `IoLoad`/`IoStore` placed after the cycles before it:
the dummy reads of implied and stack instructions, of indexing (the read
of the unfixed address) and of taken branches, and both writes of a
read-modify-write. An instruction whose bus cycles depend on a run-time
condition (a taken branch, an indexed read that crosses a page, CMOS
decimal mode) lifts as one block per path through its decisions
(`path_addr`; the first decision taken at the address plus `HALF`); the three
interrupt entries (IRQ, NMI, RESET; BRK shares their sequence) are blocks
at `ENTRY` plus the entry.

```sh
cargo test -p relift-cpu-mos6502
cargo test -p relift-cpu-mos6502 --test huc6280
scripts/ci/mos6502-sst.sh
```

## Reuse

No Sail model of the 6502 under a licence relift can use was found
(2026-12-24, GitHub and web search for "6502 Sail"): the one public model,
nathanaelrogers/SAIL-6502 (a University of Edinburgh degree project), has
no licence, so it is not used or read. The model is our own, written from
the MOS MCS6500 hardware and programming manuals, the 6502.org documents on
decimal mode and the undocumented opcodes, and visual6502 facts; the
unstable opcodes follow the SingleStepTests data.

## Variants

The 65C02 family is in the same model as the NMOS part, the way
`cpus/mips` keeps R3000A, R5900 and Allegrex in one crate:

- The model's `Variant` register is fixed per template set, as `Page` is in
  the Z80 model (a lift-time value, not guest state): 0 NMOS and 6510, 1
  65SC02, 2 Rockwell, 3 WDC, 4 HuC6280, 5 RP2A03, 6 Synertek.
- The 65SC02 runs the bit instruction opcodes (x7, xF), WAI (0xCB) and STP
  (0xDB) as one-byte, one-cycle NOPs: the G65SC02 data sheet's opcode
  matrix leaves them empty, the 6502.org 65C02 opcode table gives them so
  for the older 65C02s, and an unmodified MAME 65SC02 (the Supervision
  guest's oracle) runs them so. The Synertek set keeps the widths of its
  SingleStepTests data (RMB/SMB two bytes, BBR/BBS three, STP a zp,X read).
- The 6510 (Commodore 64) runs the NMOS set: its I/O port at `$0000` and
  `$0001` (`Variant::io_port`) and the RDY/AEC stalls are the machine's
  bus, served by the guest's `IoMap` and its runtime, so the port's
  accesses are ordinary bus cycles of the NMOS templates. `tests/variant6510.rs`
  checks that every opcode and entry lifts to the NMOS block, so the 6502
  SST result holds for it.
- `Step` decodes with `__Decode6502` (NMOS, 6510 and RP2A03),
  `__DecodeHuC6280` or `__Decode65C02`, whose clauses test the variant for the bit instructions,
  WAI and STP.
- The RP2A03 (and RP2A07) is the NMOS part whose ALU has no decimal mode:
  `NmosDecimal` is false on it, so ADC, SBC and ARR are binary while D is
  still kept in P and pushed; every other template is the NMOS one.
  SST runs `nes6502` (`RELIFT_SST_NES6502`).
- CLI, SEI and PLP change I after the CPU's interrupt poll of that
  instruction: they call the intrinsic `mos6502_poll` with the I from
  before them, which the sync point that ends their block uses, so an IRQ
  pending at CLI is taken after the next instruction and one pending at SEI
  is still taken (with I set in the pushed P). RTI's change counts at once.
  `tests/irq_poll.rs` checks the templates; the runtime keeps the flag in
  `rl_ctx.ipoll`.
- The generator writes every set into `src/lift/generated.rs` with
  `template(set, group, code)`, a template that sets share written once;
  the frontend takes the variant from `Options`.
- SST runs `synertek65c02`, `rockwell65c02` and `wdc65c02` from the same
  65x02 commit (`RELIFT_SST_65C02`); its data has no WDC WAI and STP.
- The HuC6280 (set 4) decodes with `__DecodeHuC6280` and has five
  interrupt entries (`__HuC6280_Accept`: IRQ1 0xFFF8, NMI 0xFFFC, RESET
  0xFFFE, TIMER 0xFFFA, IRQ2 0xFFF6, which BRK shares).

## HuC6280

Written from the Hudson HuC6280 hardware and software manuals and the PC
Engine CPU document's instruction tables; ares (ISC) was read for the
order of bus cycles only. The 65C02 with the Rockwell bit instructions
(no WAI or STP: those opcodes and the other undefined ones are two-cycle
NOPs), and:

- Its bus is the 21-bit physical address after the MMU (`Variant::bus_width`):
  logical bits 15 to 13 pick MPR0 to MPR7 (`regs::MPR`), which give bits 20
  to 13. Zero page is logical 0x2000, the stack 0x2100. The CPU makes no
  dummy reads; its cycle counts are its own (every zero page access 4,
  absolute 5, indirect 7, read-modify-write 6 or 7, JMP 4, JSR RTS RTI 7,
  BRK and the entries 8, a taken branch 4, BBR BBS 6 or 8, RMB SMB 7, no
  page-crossing cycles), and decimal ADC and SBC take one more.
- TAM and TMA (A from the AND of the named MPRs; unchanged when none is
  named), CSL and CSH (`regs::SPD`, which the runtime turns into master
  clocks), SXY SAX SAY, CLA CLX CLY, BSR, the four TST forms, ST0 ST1 ST2
  (stores to physical 0x1FE000, 0x1FE002 and 0x1FE003), TSB TRB and BIT
  immediate with N and V from the operand.
- SET sets T (`regs::FT`, bit 5 of P); every other instruction clears it.
  ORA AND EOR ADC after SET operate on the zero page byte at X in place of
  A, three cycles more (`Begin` moves T into DL; they decide on it).
- TII TDD TIN TIA TAI push Y A X, move one byte per six cycles and pull
  them again: 17 + 6 len cycles, a length of 0 being 65536. They lift as a
  loop of three blocks: the setup, a block that moves one byte and repeats
  itself (the `Loop` cut function) until EA, the count, reaches the length,
  and the pulls. No sync point falls inside, so no interrupt is taken
  during a transfer.

No SingleStepTests suite exists for the HuC6280: `tests/huc6280.rs` has 76
vectors (every HuC6280-only opcode and every opcode whose cycles differ
from the WDC 65C02, each with its source) and a 65536-byte TII, run on the
IR interpreter.
