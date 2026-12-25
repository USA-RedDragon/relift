# PC Engine / TurboGrafx-16

The cartridge image format is read and described by a reader with synthetic tests and an info tool. The HuC6280 lifts through cpus/mos6502. The runtime devices in runtime/guests/pce (HuC6270 VDC, HuC6260 VCE, PSG, timer, interrupt controller, joypad and multitap, HuCard and SF2 mappers) pass register-level C tests; no guest crate drives them yet, so nothing runs.
