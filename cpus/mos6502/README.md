# cpus/mos6502

The MOS 6502 family frontend (`relift-cpu-mos6502`): the NMOS 6502 (and
6507), the 65SC02, the Synertek, Rockwell and WDC 65C02, with the decoder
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
  65SC02 and Synertek, 2 Rockwell, 3 WDC, 4 HuC6280.
- The 6510 (Commodore 64) runs the NMOS set: its I/O port at `$0000` and
  `$0001` (`Variant::io_port`) and the RDY/AEC stalls are the machine's
  bus, served by the guest's `IoMap` and its runtime, so the port's
  accesses are ordinary bus cycles of the NMOS templates. `tests/variant6510.rs`
  checks that every opcode and entry lifts to the NMOS block, so the 6502
  SST result holds for it.
- `Step` decodes with `__Decode6502` (NMOS) or `__Decode65C02`, whose
  clauses test the variant for the bit instructions, WAI and STP.
- The generator writes every set into `src/lift/generated.rs` with
  `template(set, group, code)`, a template that sets share written once;
  the frontend takes the variant from `Options`.
- SST runs `synertek65c02`, `rockwell65c02` and `wdc65c02` from the same
  65x02 commit (`RELIFT_SST_65C02`); its data has no WDC WAI and STP.
- The HuC6280 (set 4) has its registers (`regs::FT`, `regs::SPD`,
  `regs::MPR`) but no template set yet (stage 3): lifting for it fails
  with `Unsupported`.
