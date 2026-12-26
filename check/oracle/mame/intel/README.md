# Intel chip oracle (MAME)

Drives the i8259, i8253, i8237 and i8255 of an unmodified MAME (commit
`ccc8b7dcbe95d5ee34cf2a45fa625e6edc1601eb`, BSD-3-Clause; nothing is vendored) from Lua
and logs every read with the emulated time. `runtime/chips/i8253/tests/intel_mame_test.c`
replays the same steps on `runtime/chips/{i8259,i8253,i8237,i8255}` and compares.

Machines: `ibm5160` (8259, 8253, 8237 on the XT board) and `mrflea` (two wired 8255 in
modes 0, 1, 2 plus an 8259). No system ROMs are used: `run.sh` writes zero-filled files of
the names and sizes the drivers list and the Lua script parks the CPU in a RAM loop.

    gen_scenarios.py xt|ppi|irq    scenario text (ops: t, w, r, rc, mw, mr, mfill, mdump, park, cpu, lines, item, kbprog, kbpc)
    intel_oracle.lua           runs a scenario in MAME (ORACLE_SCENARIO, ORACLE_OUT, ORACLE_KIND)
    run.sh                     builds MAME (SDL2_ttf needed), runs both, writes results/intel/
    gen_header.py kind scenario results out.h   makes intel_mame_xt.h / intel_mame_ppi.h

Run from a directory holding `mame-src` at the commit above and `oracle/intel/`:
`bash oracle/intel/run.sh`, then generate the two headers into
`runtime/chips/i8253/tests/`. Only the generated headers are committed.

## Results and departures (each counted and asserted in the replay test)

| Chip | Compared | Equal | Departures | Cause |
|---|---|---|---|---|
| i8259 | 64 | 64 | 0 | none; driven by PIT channel 0 on IR0: non-specific and specific EOI, rotate on non-specific EOI, set priority, special mask mode, poll, AEOI, edge and level (ICW1 LTIM) |
| i8253 | 772 | 772 | 0 | none (592 timed reads, max error 0 ticks) |
| i8237 | 1164 | 1164 | 0 | none |
| i8255 | 293 | 282 | 11 | IBF_A after a mode 2 mode set (below) |
| i8255 INTR bits (PC0, PC3) | 271 | 193 | 78 | INTR timing (below) |
| i8259 IR1, IR3, IR4 (keyboard, COM2, COM1) | 2155 | 2141 | 14 | edge latch kept after the line falls (below) |

Departures, with the Intel data sheet rule:

- i8255 INTR. 8255A data sheet: "INTR is set by the condition: STB is a one, IBF is a one and
  INTE is a one" (mode 1 input) and "INTR is set when ACK is a one, OBF is a one and INTE is a
  one" (mode 1 output). INTR therefore rises when STB/ACK returns high. MAME sets INTR as soon
  as the buffer flag changes, while STB/ACK is still low. The chip follows the data sheet; the 78
  differing bits are reads taken between the pin's falling and rising edge.
- i8255 IBF_A after a mode set. 8255A data sheet: "All of the output registers, including the
  status flip-flops, will be reset whenever the mode is changed." After a mode 2 mode set with
  the port A direction bit clear, MAME sets IBF_A (its source marks this "correct?", added for a
  sampler); the chip leaves IBF_A reset. The 11 reads of PC5 differ by exactly that bit.
- i8237 software requests. 8237A data sheet, Request Register: software requests are serviced
  only if the channel is in block mode. MAME and the chip agree: the request ignores the mask
  and clears at terminal count. The pc98 DMA test that programmed a single-mode channel for a
  software request encoded the opposite and was changed to block mode.
- i8253 load edge. 8254 data sheet: a count written is loaded on the next CLK falling edge
  (after the GATE rising edge in modes 1 and 5) and counts down from the edge after; the older
  tests expected counting one clock early.

- i8259 edge latch. 8259A data sheet: in edge mode a request is latched on the rising edge and
  the line only has to stay high until INTA. MAME's pic8259 clears the IRR bit as soon as the
  line falls. The 14 differing IRR reads are taken after the line fell (modem status read, keyboard
  clear) while the request was masked or not yet acknowledged; the chip keeps the latch.

IR1, IR3 and IR4 are driven by real MAME devices: COM1 and COM2 of the ibm5160 serial card
(INS8250: THRE, received data, modem status in loopback, poll with the CPU masked) and the
keyboard line through port 61h. The keyboard device needs its 8048 ROM, so `kbprog` overwrites
the zero-filled ROM region from Lua with a program that clocks one byte out on the keyboard
data and clock lines; the motherboard shift register and IRQ1 are MAME's. `lines` steps read
`m_irq_lines`, `m_irr` and `m_isr` of `:mb:pic8259` through `emu.item` after every port access
and time step; the replay drives the chip with the same line levels at the same logged times
and compares IRR, ISR, port 20h and 21h reads and the vector counters.

Not exercised: DMA with a real device on the bus, 8253 modes 1 and 5 beyond the scripted gate
writes, serial receive or transmit timing against real baud clocks beyond loopback.
