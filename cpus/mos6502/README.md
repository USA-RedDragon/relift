# cpus/mos6502

The MOS 6502 (NMOS) frontend (`relift-cpu-mos6502`): the decoder that picks
an instruction's template and the lifter to `relift-ir`. Every template is
generated from our own Sail model `sail/mos6502.sail` (`gen/README.md`); the
generated file is committed.

All 256 opcodes have a template: the documented ones, the stable
undocumented ones (LAX SAX DCP ISC SLO RLA SRE RRA ANC ALR ARR SBX LAS and
the NOPs) and the unstable ones as SingleStepTests 65x02 records them (ANE
and LXA with the constant 0xEE; SHA SHX SHY TAS store the value AND the
high address byte plus one, which becomes the high address byte on a page
crossing). The twelve JAM opcodes call the intrinsic `JAM` names and jump
to themselves. Decimal ADC and SBC (and ARR) follow the NMOS flags.

Each bus cycle is an `IoLoad`/`IoStore` placed after the cycles before it:
the dummy reads of implied and stack instructions, of indexing (the read
of the unfixed address) and of taken branches, and both writes of a
read-modify-write. An instruction whose bus cycles depend on a run-time
condition (a taken branch, an indexed read that crosses a page) lifts as
two blocks, the taken path at the address plus `HALF`; the three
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

## Variants (stage 2)

The 65C02 family and the HuC6280 come into the same model as variants, the
way `cpus/mips` keeps R3000A, R5900 and Allegrex in one crate:

- A `Variant` register of the model, fixed per template set as `Page` is in
  the Z80 model (a lift-time value, not guest state): NMOS, 65SC02 (Lynx),
  WDC 65C02, Rockwell 65C02, Synertek 65C02, HuC6280.
- One decode function per variant group: `__Decode6502` (NMOS) and
  `__Decode65C02`, whose clauses use helpers that test the variant for the
  bit instructions (RMB SMB BBR BBS: Rockwell and WDC), WAI and STP (WDC),
  and the CMOS fixes (decimal flags valid with one more cycle, JMP (ind)
  page wrap fixed with one more cycle, the undefined opcodes as NOPs of
  their documented lengths, the read in place of the first RMW write).
- The HuC6280 adds its own clauses to `__Decode65C02` under the variant
  (the MPR registers TAM TMA, the block transfers, CSL CSH, ST0 ST1 ST2,
  SET and the T flag) and a variant register for the clock speed; the MMU
  is the guest's `IoMap` and the per-CPU layer, not the model.
- The generator writes one generated file per variant (`generated/<v>.rs`)
  and `template(variant, group, code)`; the decoder and frontend take the
  variant from `Options`. SST runs `wdc65c02`, `rockwell65c02` and
  `synertek65c02` from the same 65x02 commit; the HuC6280 is checked
  against our own vectors and ares PCE traces.
