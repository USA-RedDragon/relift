# Genesis serial and external IRQ probe

This ROM is for a hardware capture, not a record of one. Build it with
`python3 build-serial-irq.py /path/to/serial-irq.md`. Boot it on a flash
cartridge without a Sega CD or controller attached.
Record the console model, board and I/O chip revision, TV mode and ROM SHA-256.

Use a common ground and level-safe equipment for the console's 5 V I/O. Probe
port 1 TX (DE-9 pin 6), RX (pin 9) and TH (pin 7). Drive only RX and TH with
idle high and never drive TX. Port 2 D0–D3 (pins 1–4) carry the phase number;
D4 (pin 6) pulses on each level-2 ISR entry. Logic-analyzer inputs on port 2
must be high impedance. Start capture before reset and log the first falling
TH edge or RX stop-bit center against the ISR pulse. Use repeated fresh runs
with different external pulse offsets to sample different scanline phases.

| Phase | Port 1 stimulus | What to compare |
|---|---|---|
| 1 | No input; capture the attempted TX byte `96` | TX without a prior status read |
| 2 | No input; capture the attempted TX byte `5a` | TX after a status read |
| 3 | One valid `96` frame | Status before RxData |
| 4 | One valid `5a` frame | RxData before status, followed by status and a second RxData read |
| 5 | Valid `96` then `5a`, back-to-back | Overrun flag and which byte survives |
| 6 | `a5` with the stop bit low, then release RX high | Framing error and ready bits before and after RxData |
| 7 | One valid `96` frame | IRQ enabled before arrival; ISR does not read serial status or data |
| 8 | One valid `5a` frame | IRQ disabled on arrival; IE2 enabled after the frame |
| 9 | One TH falling pulse, with RX idle | Parallel IRQ and duplicate delivery after acknowledge |

Send UART frames at 4800 baud, LSB first, 8N1. Start 0.5–2 ms after the phase
marker; for phase 5 make sure both frames finish in the first 15 ms. Hold TH
low briefly and release it before the phase changes. `15` marks completion;
`31` indicates an unexpected vector. An ISR may re-enter up to eight times in
one phase; the eighth ISR sets IPL 2 in the stacked SR to bound the capture.
Dump work RAM with a debugger/cart monitor after completion. `ff0000` and
`ff0001` are the phase-2 pre-write and post-delay status. At
`ff0020 + 8 × (phase − 3)`, byte 0 is the ISR count; offsets 2 through 5 are
the first status, first RxData, subsequent status, and subsequent RxData.
Except for phase 4, the first status precedes the first data read.

The [programming reference](https://plutiedev.com/io-ports) documents the
TH falling edge, the IE2 gate, the serial register fields, and reports that
software must read Serial Control before accessing TxData or RxData. It does
not specify a latch or its lifetime. The [315-5309 register summary](https://md.railgun.works/index.php?title=315-5309&action=raw)
labels the same fields but lists 2800 instead of 2400 for one baud setting;
this probe deliberately uses 4800. The [MAME implementation](https://raw.githubusercontent.com/mamedev/mame/master/src/devices/machine/sega_md_ioport.cpp)
models a holding register separate from the shift register but explicitly
lists that separation and overrun behavior as open questions. The
[mdnet reference](https://raw.githubusercontent.com/elraro/mdnet/main/docs/megadrive-serial.md)
corroborates the DE-9 RX/TX wiring and identifies an error in one older pinout.

Relift's compatibility model currently treats a whole TX frame as busy,
starts TX without an arming read, replaces unread valid RX data, and reports a
low stop bit as an error. RxData consumes ready/error; serial IRQ remains
asserted until the receive-ready source is removed. IRQ acknowledge clears the
parallel TH latch, not receive-ready. None of these lifecycle or latency
assumptions is claimed as measured hardware behavior.
