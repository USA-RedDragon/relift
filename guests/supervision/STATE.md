# Watara Supervision

The cartridge image format is read and described by a reader with synthetic tests and an info tool. The machine layer (runtime/guests/supervision: memory map and banking, LCD controller with scroll and DMA, timer, frame NMI, sound, joypad, bound to the 6502 layer) is written from Kevin Horton's public hardware notes with synthetic C tests; it has not been compared with an oracle yet. There is no lifted guest yet, so nothing runs.
