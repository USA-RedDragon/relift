# PC Engine / TurboGrafx-16

The cartridge image format is read and described by a reader with synthetic tests and an info tool. The HuC6280 lifts through cpus/mos6502. The runtime devices in runtime/guests/pce (HuC6270 VDC, HuC6260 VCE, PSG, timer, interrupt controller, joypad and multitap, HuCard and SF2 mappers, and the SuperGrafx's HuC6202 VPC with its second VDC and 32 KiB work RAM, chosen by pce_system from the formats crate's System) pass register-level C tests; no guest crate drives them yet, so nothing runs.
