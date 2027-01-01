# Spec coverage

Every guest's full surface, read from its public spec, with the status of each entry in relift. The surface is the boundary relift replaces: the system call, trap and service tables of OS guests, and every device register and mode of hardware guests. A guest is tested against that list and the public conformance suites below, not only against the programs that happen to break.

The spec side of each table lives in `docs/coverage/<guest>/` (format: [docs/coverage/README.md](../coverage/README.md)). The status of every entry is not written there: `relift-coverage` (`core/coverage`) derives it from relift's own dispatch tables (syscall `switch` cases, the SVC and IPC command tables, register decoders, Rust `match` arms) and from `coverage:` marks next to the handlers no table lists. Only `partial` and `n/a` entries carry a hand-written note. Every block on this page is generated, so adding or removing a handler changes the counts at the next `docgen update`, and `docgen check -diff` in CI fails until the page is regenerated. `relift-coverage entries <guest>` prints every entry with its status, the file that handles it and its note.

## Counts

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="summary" code=false -->
| Guest | Table | Entries | Implemented | Partial | Missing | n/a | Implemented of applicable |
|---|---|---:|---:|---:|---:|---:|---:|
| 3do | formats | 56 | 49 | 3 | 2 | 2 | 90% |
| **3do** | all | **56** | **49** | **3** | **2** | **2** | **90%** |
| 3ds | formats | 68 | 60 | 1 | 7 | 0 | 88% |
| 3ds | gpu | 871 | 387 | 51 | 134 | 299 | 67% |
| 3ds | ipc | 1227 | 197 | 191 | 839 | 0 | 16% |
| 3ds | registers | 63 | 0 | 1 | 62 | 0 | 0% |
| 3ds | svc | 111 | 45 | 27 | 39 | 0 | 40% |
| **3ds** | all | **2340** | **689** | **271** | **1081** | **299** | **33%** |
| a2600 | formats | 20 | 0 | 0 | 20 | 0 | 0% |
| **a2600** | all | **20** | **0** | **0** | **20** | **0** | **0%** |
| a5200 | formats | 6 | 0 | 0 | 6 | 0 | 0% |
| **a5200** | all | **6** | **0** | **0** | **6** | **0** | **0%** |
| a7800 | formats | 10 | 0 | 0 | 10 | 0 | 0% |
| **a7800** | all | **10** | **0** | **0** | **10** | **0** | **0%** |
| a8 | formats | 163 | 42 | 120 | 1 | 0 | 25% |
| a8 | input | 13 | 12 | 0 | 1 | 0 | 92% |
| a8 | mappers | 114 | 39 | 0 | 64 | 11 | 37% |
| a8 | registers | 115 | 110 | 5 | 0 | 0 | 95% |
| a8 | sio | 11 | 5 | 5 | 1 | 0 | 45% |
| **a8** | all | **416** | **208** | **130** | **67** | **11** | **51%** |
| amiga | formats | 27 | 20 | 2 | 5 | 0 | 74% |
| **amiga** | all | **27** | **20** | **2** | **5** | **0** | **74%** |
| android | abis | 4 | 2 | 0 | 2 | 0 | 50% |
| android | dalvik | 227 | 154 | 73 | 0 | 0 | 67% |
| android | dex | 21 | 15 | 1 | 5 | 0 | 71% |
| **android** | all | **252** | **171** | **74** | **7** | **0** | **67%** |
| apple2 | formats | 25 | 22 | 3 | 0 | 0 | 88% |
| apple2 | video | 23 | 21 | 2 | 0 | 0 | 91% |
| **apple2** | all | **48** | **43** | **5** | **0** | **0** | **89%** |
| atarist | formats | 8 | 8 | 0 | 0 | 0 | 100% |
| atarist | hardware | 46 | 32 | 12 | 2 | 0 | 69% |
| atarist | ikbd | 42 | 37 | 3 | 2 | 0 | 88% |
| **atarist** | all | **96** | **77** | **15** | **4** | **0** | **80%** |
| bbc | formats | 23 | 23 | 0 | 0 | 0 | 100% |
| bbc | registers | 34 | 27 | 5 | 2 | 0 | 79% |
| **bbc** | all | **57** | **50** | **5** | **2** | **0** | **87%** |
| c64 | formats | 25 | 21 | 3 | 1 | 0 | 84% |
| c64 | hardware | 12 | 8 | 4 | 0 | 0 | 66% |
| c64 | sid | 28 | 19 | 9 | 0 | 0 | 67% |
| **c64** | all | **65** | **48** | **16** | **1** | **0** | **73%** |
| cdi | formats | 74 | 58 | 14 | 0 | 2 | 80% |
| **cdi** | all | **74** | **58** | **14** | **0** | **2** | **80%** |
| channelf | formats | 6 | 6 | 0 | 0 | 0 | 100% |
| **channelf** | all | **6** | **6** | **0** | **0** | **0** | **100%** |
| dreamcast | modes | 298 | 13 | 4 | 274 | 7 | 4% |
| dreamcast | registers | 1545 | 52 | 7 | 1486 | 0 | 3% |
| **dreamcast** | all | **1843** | **65** | **11** | **1760** | **7** | **3%** |
| enterprise | formats | 22 | 20 | 0 | 2 | 0 | 90% |
| enterprise | modes | 24 | 12 | 9 | 3 | 0 | 50% |
| enterprise | waits | 5 | 0 | 5 | 0 | 0 | 0% |
| **enterprise** | all | **51** | **32** | **14** | **5** | **0** | **62%** |
| esp32 | formats | 52 | 49 | 1 | 2 | 0 | 94% |
| **esp32** | all | **52** | **49** | **1** | **2** | **0** | **94%** |
| flash | avm1 | 100 | 0 | 0 | 100 | 0 | 0% |
| flash | avm2 | 167 | 39 | 128 | 0 | 0 | 23% |
| flash | player | 20 | 0 | 0 | 20 | 0 | 0% |
| flash | tags | 70 | 0 | 0 | 70 | 0 | 0% |
| **flash** | all | **357** | **39** | **128** | **190** | **0** | **10%** |
| fmtowns | formats | 22 | 18 | 0 | 4 | 0 | 81% |
| fmtowns | modes | 54 | 0 | 0 | 54 | 0 | 0% |
| **fmtowns** | all | **76** | **18** | **0** | **58** | **0** | **23%** |
| gb | header | 15 | 15 | 0 | 0 | 0 | 100% |
| gb | modes | 308 | 116 | 58 | 89 | 45 | 44% |
| gb | registers | 217 | 128 | 33 | 7 | 49 | 76% |
| **gb** | all | **540** | **259** | **91** | **96** | **94** | **58%** |
| gba | modes | 140 | 104 | 6 | 27 | 3 | 75% |
| gba | registers | 139 | 95 | 12 | 9 | 23 | 81% |
| **gba** | all | **279** | **199** | **18** | **36** | **26** | **78%** |
| gc | modes | 325 | 255 | 0 | 70 | 0 | 78% |
| gc | registers | 467 | 230 | 0 | 237 | 0 | 49% |
| **gc** | all | **792** | **485** | **0** | **307** | **0** | **61%** |
| genesis | modes | 256 | 203 | 18 | 30 | 5 | 80% |
| genesis | registers | 85 | 74 | 9 | 1 | 1 | 88% |
| genesis | sound | 216 | 215 | 1 | 0 | 0 | 99% |
| **genesis** | all | **557** | **492** | **28** | **31** | **6** | **89%** |
| intv | formats | 22 | 21 | 1 | 0 | 0 | 95% |
| **intv** | all | **22** | **21** | **1** | **0** | **0** | **95%** |
| ios | platforms | 12 | 2 | 0 | 0 | 10 | 100% |
| **ios** | all | **12** | **2** | **0** | **0** | **10** | **100%** |
| jaguar | formats | 6 | 0 | 0 | 6 | 0 | 0% |
| **jaguar** | all | **6** | **0** | **0** | **6** | **0** | **0%** |
| java | api | 153 | 0 | 0 | 153 | 0 | 0% |
| java | classfile | 35 | 23 | 0 | 12 | 0 | 65% |
| java | jad | 22 | 8 | 0 | 9 | 5 | 47% |
| java | keys | 24 | 0 | 0 | 24 | 0 | 0% |
| java | opcodes | 202 | 198 | 0 | 0 | 4 | 100% |
| **java** | all | **436** | **229** | **0** | **198** | **9** | **53%** |
| linux | isa-mips32r2 | 169 | 60 | 58 | 51 | 0 | 35% |
| linux | isa-mips64r2 | 212 | 51 | 51 | 110 | 0 | 24% |
| linux | isa-rv32gc | 153 | 55 | 0 | 98 | 0 | 35% |
| linux | isa-rv64gc | 193 | 72 | 0 | 121 | 0 | 37% |
| linux | syscalls-arm | 433 | 343 | 83 | 2 | 5 | 80% |
| linux | syscalls-arm64 | 325 | 218 | 104 | 1 | 2 | 67% |
| linux | syscalls-i386 | 459 | 312 | 123 | 3 | 21 | 71% |
| linux | syscalls-mips-n32 | 397 | 109 | 206 | 69 | 13 | 28% |
| linux | syscalls-mips-n64 | 372 | 104 | 189 | 66 | 13 | 28% |
| linux | syscalls-mips-o32 | 443 | 115 | 211 | 82 | 35 | 28% |
| linux | syscalls-ppc32 | 450 | 136 | 185 | 100 | 29 | 32% |
| linux | syscalls-riscv32 | 316 | 96 | 140 | 77 | 3 | 30% |
| linux | syscalls-riscv64 | 326 | 99 | 149 | 76 | 2 | 30% |
| linux | syscalls-x86_64 | 383 | 229 | 135 | 1 | 18 | 62% |
| **linux** | all | **4631** | **1999** | **1634** | **857** | **141** | **44%** |
| lynx | formats | 4 | 0 | 0 | 4 | 0 | 0% |
| **lynx** | all | **4** | **0** | **0** | **4** | **0** | **0%** |
| mac68k | formats | 24 | 22 | 1 | 0 | 1 | 95% |
| **mac68k** | all | **24** | **22** | **1** | **0** | **1** | **95%** |
| macos | bsd-syscalls | 558 | 158 | 91 | 205 | 104 | 34% |
| macos | mach-traps | 64 | 45 | 18 | 0 | 1 | 71% |
| macos | mig | 294 | 113 | 130 | 0 | 51 | 46% |
| **macos** | all | **916** | **316** | **239** | **205** | **156** | **41%** |
| macppc | formats | 25 | 23 | 2 | 0 | 0 | 92% |
| **macppc** | all | **25** | **23** | **2** | **0** | **0** | **92%** |
| n64 | disk | 67 | 61 | 6 | 0 | 0 | 91% |
| n64 | header | 18 | 18 | 0 | 0 | 0 | 100% |
| n64 | modes | 295 | 238 | 28 | 3 | 26 | 88% |
| n64 | registers | 171 | 98 | 34 | 4 | 35 | 72% |
| **n64** | all | **551** | **415** | **68** | **7** | **61** | **84%** |
| nds | dsi | 513 | 282 | 160 | 61 | 10 | 56% |
| nds | formats | 35 | 32 | 0 | 3 | 0 | 91% |
| nds | modes | 250 | 226 | 2 | 1 | 21 | 98% |
| nds | registers | 469 | 433 | 23 | 10 | 3 | 92% |
| **nds** | all | **1267** | **973** | **185** | **75** | **34** | **78%** |
| neogeo | formats | 22 | 7 | 1 | 14 | 0 | 31% |
| neogeo | sound | 288 | 288 | 0 | 0 | 0 | 100% |
| **neogeo** | all | **310** | **295** | **1** | **14** | **0** | **95%** |
| nes | mappers | 521 | 0 | 0 | 517 | 4 | 0% |
| nes | modes | 149 | 0 | 0 | 149 | 0 | 0% |
| nes | registers | 69 | 0 | 0 | 67 | 2 | 0% |
| **nes** | all | **739** | **0** | **0** | **733** | **6** | **0%** |
| ngp | formats | 17 | 16 | 0 | 1 | 0 | 94% |
| ngp | sound | 20 | 12 | 0 | 8 | 0 | 60% |
| ngp | video | 37 | 36 | 0 | 1 | 0 | 97% |
| **ngp** | all | **74** | **64** | **0** | **10** | **0** | **86%** |
| odyssey2 | formats | 6 | 6 | 0 | 0 | 0 | 100% |
| **odyssey2** | all | **6** | **6** | **0** | **0** | **0** | **100%** |
| orbis | formats | 22 | 15 | 0 | 7 | 0 | 68% |
| orbis | gpu-isa | 987 | 269 | 229 | 489 | 0 | 27% |
| orbis | syscalls | 536 | 49 | 78 | 407 | 2 | 9% |
| **orbis** | all | **1545** | **333** | **307** | **903** | **2** | **21%** |
| palm | attributes | 18 | 18 | 0 | 0 | 0 | 100% |
| palm | bitmaps | 54 | 48 | 6 | 0 | 0 | 88% |
| palm | fonts | 25 | 24 | 1 | 0 | 0 | 96% |
| palm | formats | 51 | 49 | 1 | 1 | 0 | 96% |
| palm | resources | 12 | 11 | 1 | 0 | 0 | 91% |
| palm | traps | 1132 | 0 | 12 | 1120 | 0 | 0% |
| **palm** | all | **1292** | **150** | **21** | **1121** | **0** | **11%** |
| pc98 | formats | 57 | 57 | 0 | 0 | 0 | 100% |
| pc98 | hardware | 173 | 67 | 3 | 103 | 0 | 38% |
| **pc98** | all | **230** | **124** | **3** | **103** | **0** | **53%** |
| pce | formats | 5 | 0 | 0 | 5 | 0 | 0% |
| pce | modes | 37 | 30 | 7 | 0 | 0 | 81% |
| **pce** | all | **42** | **30** | **7** | **5** | **0** | **71%** |
| pcfx | formats | 16 | 16 | 0 | 0 | 0 | 100% |
| **pcfx** | all | **16** | **16** | **0** | **0** | **0** | **100%** |
| pokemini | formats | 14 | 14 | 0 | 0 | 0 | 100% |
| pokemini | io | 131 | 92 | 31 | 8 | 0 | 70% |
| pokemini | port | 34 | 20 | 14 | 0 | 0 | 58% |
| pokemini | sound | 12 | 8 | 4 | 0 | 0 | 66% |
| pokemini | video | 37 | 26 | 11 | 0 | 0 | 70% |
| **pokemini** | all | **228** | **160** | **60** | **8** | **0** | **70%** |
| ps1 | modes | 434 | 276 | 71 | 78 | 9 | 64% |
| ps1 | registers | 406 | 354 | 31 | 5 | 16 | 90% |
| **ps1** | all | **840** | **630** | **102** | **83** | **25** | **77%** |
| ps2 | modes | 374 | 79 | 40 | 253 | 2 | 21% |
| ps2 | registers | 266 | 20 | 20 | 226 | 0 | 7% |
| **ps2** | all | **640** | **99** | **60** | **479** | **2** | **15%** |
| ps3 | modules | 236 | 30 | 28 | 178 | 0 | 12% |
| ps3 | syscalls | 1023 | 81 | 3 | 550 | 389 | 12% |
| **ps3** | all | **1259** | **111** | **31** | **728** | **389** | **12%** |
| ps5 | audio | 77 | 0 | 6 | 71 | 0 | 0% |
| ps5 | exports | 5405 | 0 | 462 | 4943 | 0 | 0% |
| ps5 | formats | 165 | 53 | 27 | 85 | 0 | 32% |
| ps5 | input | 27 | 11 | 11 | 5 | 0 | 40% |
| ps5 | isa | 1438 | 473 | 436 | 529 | 0 | 32% |
| ps5 | libraries | 245 | 0 | 22 | 223 | 0 | 0% |
| ps5 | syscalls | 725 | 50 | 86 | 349 | 240 | 10% |
| **ps5** | all | **8082** | **587** | **1050** | **6205** | **240** | **7%** |
| psp | imports | 299 | 30 | 12 | 257 | 0 | 10% |
| **psp** | all | **299** | **30** | **12** | **257** | **0** | **10%** |
| ql | formats | 26 | 22 | 2 | 2 | 0 | 84% |
| ql | hardware | 53 | 1 | 1 | 51 | 0 | 1% |
| ql | system | 170 | 0 | 0 | 170 | 0 | 0% |
| **ql** | all | **249** | **23** | **3** | **223** | **0** | **9%** |
| samcoupe | formats | 21 | 15 | 0 | 6 | 0 | 71% |
| samcoupe | modes | 25 | 8 | 12 | 5 | 0 | 32% |
| **samcoupe** | all | **46** | **23** | **12** | **11** | **0** | **50%** |
| saturn | modes | 489 | 0 | 0 | 489 | 0 | 0% |
| saturn | registers | 727 | 0 | 0 | 727 | 0 | 0% |
| **saturn** | all | **1216** | **0** | **0** | **1216** | **0** | **0%** |
| segacd | bios | 188 | 0 | 0 | 188 | 0 | 0% |
| segacd | commands | 35 | 30 | 3 | 2 | 0 | 85% |
| segacd | formats | 24 | 24 | 0 | 0 | 0 | 100% |
| segacd | modes | 86 | 81 | 3 | 0 | 2 | 96% |
| segacd | registers | 104 | 101 | 3 | 0 | 0 | 97% |
| **segacd** | all | **437** | **236** | **9** | **190** | **2** | **54%** |
| sms | header | 11 | 11 | 0 | 0 | 0 | 100% |
| sms | modes | 136 | 107 | 7 | 22 | 0 | 78% |
| sms | registers | 127 | 94 | 7 | 21 | 5 | 77% |
| **sms** | all | **274** | **212** | **14** | **43** | **5** | **78%** |
| snes | apu | 119 | 0 | 0 | 119 | 0 | 0% |
| snes | coprocessors | 303 | 0 | 0 | 303 | 0 | 0% |
| snes | modes | 110 | 6 | 0 | 104 | 0 | 5% |
| snes | registers | 208 | 0 | 0 | 208 | 0 | 0% |
| **snes** | all | **740** | **6** | **0** | **734** | **0** | **<1%** |
| supervision | formats | 4 | 4 | 0 | 0 | 0 | 100% |
| supervision | hardware | 54 | 49 | 5 | 0 | 0 | 90% |
| **supervision** | all | **58** | **53** | **5** | **0** | **0** | **91%** |
| switch | ipc | 2677 | 907 | 188 | 1582 | 0 | 33% |
| switch | svc | 131 | 50 | 5 | 72 | 4 | 39% |
| **switch** | all | **2808** | **957** | **193** | **1654** | **4** | **34%** |
| symbian | drive | 5 | 4 | 1 | 0 | 0 | 80% |
| symbian | e32 | 22 | 20 | 2 | 0 | 0 | 90% |
| symbian | mbm | 23 | 18 | 5 | 0 | 0 | 78% |
| symbian | rsc | 19 | 16 | 3 | 0 | 0 | 84% |
| symbian | sis | 49 | 49 | 0 | 0 | 0 | 100% |
| **symbian** | all | **118** | **107** | **11** | **0** | **0** | **90%** |
| ticalc | ce-registers | 36 | 32 | 0 | 4 | 0 | 88% |
| ticalc | formats | 41 | 41 | 0 | 0 | 0 | 100% |
| ticalc | m68k-registers | 25 | 25 | 0 | 0 | 0 | 100% |
| ticalc | ports | 80 | 44 | 0 | 36 | 0 | 55% |
| **ticalc** | all | **182** | **142** | **0** | **40** | **0** | **78%** |
| trs80 | formats | 31 | 29 | 2 | 0 | 0 | 93% |
| trs80 | modes | 34 | 22 | 11 | 1 | 0 | 64% |
| trs80 | registers | 33 | 17 | 9 | 7 | 0 | 51% |
| **trs80** | all | **98** | **68** | **22** | **8** | **0** | **69%** |
| vb | formats | 20 | 20 | 0 | 0 | 0 | 100% |
| vb | hardware | 14 | 3 | 5 | 6 | 0 | 21% |
| vb | sound | 70 | 65 | 5 | 0 | 0 | 92% |
| vb | timing | 16 | 5 | 11 | 0 | 0 | 31% |
| **vb** | all | **120** | **93** | **21** | **6** | **0** | **77%** |
| vectrex | formats | 7 | 7 | 0 | 0 | 0 | 100% |
| **vectrex** | all | **7** | **7** | **0** | **0** | **0** | **100%** |
| vita | imports | 7006 | 80 | 0 | 6926 | 0 | 1% |
| vita | relocations | 14 | 14 | 0 | 0 | 0 | 100% |
| **vita** | all | **7020** | **94** | **0** | **6926** | **0** | **1%** |
| wasm | sections | 13 | 13 | 0 | 0 | 0 | 100% |
| wasm | wasi | 47 | 47 | 0 | 0 | 0 | 100% |
| **wasm** | all | **60** | **60** | **0** | **0** | **0** | **100%** |
| wiiu | exports | 2424 | 201 | 0 | 2223 | 0 | 8% |
| wiiu | formats | 34 | 20 | 8 | 6 | 0 | 58% |
| wiiu | os | 258 | 0 | 8 | 188 | 62 | 0% |
| wiiu | registers | 273 | 64 | 0 | 209 | 0 | 23% |
| **wiiu** | all | **2989** | **285** | **16** | **2626** | **62** | **9%** |
| win16 | commdlg | 19 | 0 | 0 | 19 | 0 | 0% |
| win16 | ddeml | 27 | 0 | 0 | 27 | 0 | 0% |
| win16 | formats | 88 | 87 | 0 | 1 | 0 | 98% |
| win16 | gdi | 409 | 0 | 0 | 409 | 0 | 0% |
| win16 | kernel | 461 | 0 | 0 | 461 | 0 | 0% |
| win16 | keyboard | 22 | 0 | 0 | 22 | 0 | 0% |
| win16 | lzexpand | 10 | 0 | 0 | 10 | 0 | 0% |
| win16 | mmsystem | 165 | 0 | 0 | 165 | 0 | 0% |
| win16 | resources | 14 | 10 | 4 | 0 | 0 | 71% |
| win16 | shell | 27 | 0 | 0 | 27 | 0 | 0% |
| win16 | sound | 18 | 0 | 0 | 18 | 0 | 0% |
| win16 | system | 11 | 0 | 0 | 11 | 0 | 0% |
| win16 | toolhelp | 37 | 0 | 0 | 37 | 0 | 0% |
| win16 | user | 537 | 0 | 0 | 537 | 0 | 0% |
| win16 | ver | 9 | 0 | 0 | 9 | 0 | 0% |
| win16 | win87em | 4 | 0 | 0 | 4 | 0 | 0% |
| win16 | wing | 10 | 0 | 0 | 10 | 0 | 0% |
| **win16** | all | **1868** | **97** | **4** | **1767** | **0** | **5%** |
| wince | machines | 34 | 33 | 0 | 0 | 1 | 100% |
| wince | resources | 36 | 35 | 0 | 1 | 0 | 97% |
| **wince** | all | **70** | **68** | **0** | **1** | **1** | **98%** |
| windows | ntdll-syscalls | 489 | 474 | 15 | 0 | 0 | 96% |
| windows | runtime | 99 | 58 | 22 | 19 | 0 | 58% |
| **windows** | all | **588** | **532** | **37** | **19** | **0** | **90%** |
| ws | formats | 38 | 35 | 3 | 0 | 0 | 92% |
| ws | io | 24 | 16 | 3 | 5 | 0 | 66% |
| **ws** | all | **62** | **51** | **6** | **5** | **0** | **82%** |
| x68k | formats | 19 | 19 | 0 | 0 | 0 | 100% |
| **x68k** | all | **19** | **19** | **0** | **0** | **0** | **100%** |
| xbox | devices | 384 | 1 | 21 | 362 | 0 | <1% |
| xbox | gpu | 480 | 0 | 0 | 480 | 0 | 0% |
| xbox | kernel | 378 | 195 | 4 | 176 | 3 | 52% |
| **xbox** | all | **1242** | **196** | **25** | **1018** | **3** | **15%** |
| xbox360 | devices | 70 | 0 | 0 | 70 | 0 | 0% |
| xbox360 | gpu | 2662 | 0 | 0 | 2662 | 0 | 0% |
| xbox360 | kernel | 922 | 1 | 0 | 921 | 0 | <1% |
| xbox360 | xam | 1735 | 0 | 0 | 1735 | 0 | 0% |
| **xbox360** | all | **5389** | **1** | **0** | **5388** | **0** | **<1%** |
| xboxone | isa | 1006 | 0 | 0 | 1006 | 0 | 0% |
| **xboxone** | all | **1006** | **0** | **0** | **1006** | **0** | **0%** |
| zx | formats | 124 | 104 | 16 | 0 | 4 | 86% |
| **zx** | all | **124** | **104** | **16** | **0** | **4** | **86%** |
| cpc | no public spec table yet | 0 | 0 | 0 | 0 | 0 | 0% |
| **all** | all | **58306** | **13126** | **5004** | **38572** | **1604** | **23%** |
<!-- /docgen:output -->

"Implemented of applicable" leaves the `n/a` rows out. A `partial` row has a handler that stubs, ignores arguments or covers only some modes; its note in the table says what is missing.

How to read the numbers per guest:

- **Windows** forwards every `Nt*` service to the real ntdll, so the syscall table is nearly all implemented; the boundary relift owns is the runtime table (exceptions, unwind, TLS, threads, loader).
- **GB** routes every register to the device library it builds in; a register is implemented when a wired test ROM passes through it.
- **PS2, PS3, GameCube and Wii U** have no guest on main yet. Their tables are the target list; the few implemented rows are CPU pieces (`cpus/mips` R5900 templates, `cpus/spu`) and the Wii U RPX loader.

## Conformance suites

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="suites" code=false -->
| Guest | Suite | Status | License | How it runs | Note |
|---|---|---|---|---|---|
| 3ds | citra hwtests (citra-emu/hwtests, mirror Normmatt/hwtests) | missing | unclear | Each test is a homebrew 3dsx that prints pass/fail lines on screen; would run lifted and headless with the console text captured from the framebuffer or a debug-output hook and compared with a run on a real 3DS; no harness yet | CPU (ARM11 VFP, integer), FS service, GPU and kernel tests written for Citra; no LICENSE file in the repository |
| 3ds | wwylele ctrhwtest | missing | unclear | ctrulib homebrew programs that print results; same lifted headless run, compared with console output recorded on a real 3DS | cfg, cam, hid (circle pad, accelerometer, gyro, timing), shared page, event/timer reset types, semaphore, WaitSynchronization timeouts, network init, and PICA lighting, fresnel, clip plane, geo factor, texture copy and wrap; no LICENSE file |
| 3ds | wwylele 3DS-FS-Tester | missing | unclear | Homebrew that exercises fs:USER archives and prints results; lifted headless run compared with output from a real 3DS | fs:USER archive, file and directory commands and their error codes; no LICENSE file |
| 3ds | aroulin 3ds-gpu-tests | missing | unclear | Each test runs PICA200 shader programs and reads back results; lifted run with the GPU path compared by output values or frame hash against a real 3DS capture | PICA200 vertex and geometry shader instructions: dph, dphi, ex2, lg2, rcp, rsq, sge, sgei, slt, slti, mova and float behavior; no LICENSE file |
| 3ds | JayFoxRox 3ds-tests | missing | unclear | Homebrew tests that render or compute and print results; frame hash or printed values compared with a real 3DS run | PICA alpha blend, attribute alignment, buffer layout, depth write, fog, mad encoding, float-to-int and the ARM11 FPSCR; no LICENSE file |
| 3ds | yuriks 3ds-gputest | missing | unclear | Visual tests compared by frame hash against a real 3DS capture | LCD framebuffer flipping and tearing (gsp, PDC registers); no LICENSE file |
| 3ds | MerryMage 3ds-audio | missing | unclear | DSP service tests that compare the DSP output buffers with values recorded on a real 3DS | dsp::DSP and the DSP firmware's audio pipeline (biquad filter, mixing) |
| 3ds | 3ds-examples (devkitPro) | missing | unclear | Each example built as 3dsx, run lifted and headless with scripted input, compared with a stored frame hash or log from a reference run; harness not written | libctru and citro3d samples: graphics (citro3d, gpu), audio (ndsp, csnd), input, fs, network, threads, camera, mic, y2r; README says Public Domain Mark 1.0, no LICENSE file |
| 3ds | Azahar unit tests | missing | GPL-3.0-or-later | Catch2 tests of an emulator's own code; not runnable against relift, kept as a list of documented behaviors to write relift tests for (facts only, no code copied) | kernel HLE IPC, memory and VM manager, core timing, FS path parsing, PICA shader and types, DSP HLE/LLE |
| android | dexdump agreement | partial | Apache-2.0 | guests/android/formats/tests/dex.rs with RELIFT_DEXDUMP set; not in CI | fixtures are our own Java |
| android | aapt2 agreement | partial | Apache-2.0 | guests/android/formats/tests/fixture.rs with RELIFT_AAPT2 set; not in CI | fixture app is our own |
| dreamcast | KallistiOS examples | missing | BSD-3-Clause | native homebrew built with the KOS toolchain; no expected output, so the reference is a recorded run of the same binary on flycast (framebuffer hashes and serial/dcload stdout) and, where available, a console capture | PVR TA lists, texture formats, modifier volumes, AICA streaming, Maple controllers and VMU, GD-ROM/ISO9660, SCIF, store queues and DMA; samples, not tests |
| dreamcast | KallistiOS kernel tests | missing | BSD-3-Clause | self-checking programs that print pass/fail to the dcload or SCIF console; run headless by lifting each ELF and diffing stdout against a console run | FPU exceptions, MMU, threads, TMU timers, watchdog, DMA and memory; few touch Holly |
| dreamcast | flycast unit tests | missing | GPL-2.0-only | C++ gtest cases against flycast's own SH-4 interpreter, MMU and AICA ARM; usable only as a source of known answers (facts, no code copied) | SH-4 instruction semantics (Sh4InterpreterTest), MMU/UTLB (MmuTest), div32 sequences, AICA ARM7, translucent sorter |
| dreamcast | 240p Test Suite (Dreamcast) | missing | GPL-2.0-only | on-screen patterns; reference would be framebuffer captures from a console or a recorded flycast run | video modes (240p, 480i, 480p, VGA, PAL), scaler, framebuffer formats, audio sync and controller lag; LICENSE is the GPL v2 text (no or-later grant found) |
| gb | Blargg cpu_instrs | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: blargg/cpu_instrs/cpu_instrs.gb (dmg, dmg, serial); blargg/cpu_instrs/individual/01-special.gb (dmg, dmg, serial) | all 11 sub-tests in the combined ROM and the 01-special single; the other 10 single ROMs are not listed separately but the combined ROM covers them |
| gb | Blargg instr_timing | missing | unclear | would run headless with --case through runtime/guests/gb/devtests/ci_corpus.py, graded by the ROM's serial output (Passed) as the reference | instruction timing of all opcodes; wire instr_timing.gb with the serial protocol |
| gb | Blargg interrupt_time | missing | unclear | would run headless with --case on DMG and CGB, graded by the ROM's result screen against its published reference picture | interrupt dispatch timing against the clock; needs the png protocol on DMG and CGB |
| gb | Blargg mem_timing | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: blargg/mem_timing-2/mem_timing.gb (dmg, dmg, blargg_mem); blargg/mem_timing-2/rom_singles/01-read_timing.gb (dmg, dmg, blargg_mem) | mem_timing-2 combined plus 01-read_timing; 02-write_timing and 03-modify_timing singles and the first mem_timing version are not listed |
| gb | Blargg dmg_sound | missing | unclear | would run headless with --wav and the --case serial protocol; the ROM reports pass or fail over serial and on screen | 12 sound ROMs against the DMG; the APU is the device library's, the headless run has --wav to record it |
| gb | Blargg cgb_sound | missing | unclear | as dmg_sound, with the CGB hardware model | 12 sound ROMs for the CGB; same wiring as dmg_sound with hardware cgb |
| gb | Blargg oam_bug | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: blargg/oam_bug/oam_bug.gb (dmg, dmg, png_fixed) | the combined ROM; its 8 single ROMs are not listed |
| gb | Blargg halt_bug | used | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: blargg/halt_bug.gb (dmg, dmg, png) | HALT bug with IME clear and set; screen compared to the reference picture |
| gb | Mooneye test suite (acceptance, emulator-only, madness) | partial | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: mooneye-test-suite/acceptance/add_sp_e_timing.gb (dmg, dmg, mooneye); mooneye-test-suite/acceptance/reti_intr_timing.gb (cgb, cgb, mooneye); mooneye-test-suite/madness/mgb_oam_dma_halt_sprites.gb (mgb, dmg, png_layout) | 3 of about 200 ROMs; the register-signature pass protocol (marker 0x40) is used; acceptance/timer, ppu, serial, oam_dma, bits, mbc1, mbc2, mbc5 and the boot_* ROMs are not wired. The mbc1/mbc2/mbc5 emulator-only ROMs are the direct test of the mapper tables |
| gb | Mooneye test suite, Wilbert Pol's fork | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: mooneye-test-suite-wilbertpol/acceptance/add_sp_e_timing.gb (dmg, dmg, mooneye_ed); mooneye-test-suite-wilbertpol/acceptance/gpu/ly_lyc_0_write-GS.gb (dmg, dmg, mooneye_ed); mooneye-test-suite-wilbertpol/manual-only/sprite_priority.gb (dmg, dmg, png); mooneye-test-suite-wilbertpol/madness/mgb_oam_dma_halt_sprites.gb (mgb, dmg, png_layout) | 4 ROMs; the fork's gpu/ and timer ROMs with 0xED marker are mostly unwired |
| gb | dmg-acid2 | used | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: dmg-acid2/dmg-acid2.gb (dmg, dmg, png) | DMG PPU: sprites, window, tile maps, BG priority; one reference picture |
| gb | cgb-acid2 | used | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: cgb-acid2/cgb-acid2.gbc (cgb, cgb, png) | CGB PPU: attributes, VRAM banks, palettes, priority |
| gb | cgb-acid-hell | used | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: cgb-acid-hell/cgb-acid-hell.gbc (cgb, cgb, png) | CGB mid-line PPU register changes |
| gb | Mealybug Tearoom Tests | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: mealybug-tearoom-tests/ppu/m2_win_en_toggle.gb (dmg, dmg, png) | 1 of about 30 ROMs; the rest of ppu/ (mid-scanline writes of LCDC, BGP, SCX, WX, window and sprite timing) is unwired; DMG and CGB references both exist |
| gb | SameSuite | partial | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: same-suite/apu/channel_1/channel_1_align_cpu.gb (cgbe, cgb, mooneye); same-suite/dma/gbc_dma_cont.gb (cgb, cgb, mooneye); same-suite/sgb/command_mlt_req.gb (sgb, dmg, mooneye) | 3 ROMs; apu/ (channels, sweep, envelope, wave), dma/ (hdma and gdma), ppu/, interrupt/ and sgb/ directories are mostly unwired |
| gb | gbmicrotest | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: gbmicrotest/000-oam_lock.gb (dmg, dmg, mem); gbmicrotest/oam_read_l1_d.gb (dmg, dmg, mem) | 2 of 500+ ROMs; the memory-byte protocol is used; the full set is the finest-grained PPU, timer and DMA test, and three of its ROMs have no recorded hardware answer |
| gb | AGE test roms | partial | MIT | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: age-test-roms/halt/ei-halt-dmgC-cgbBCE.gb (dmg, dmg, mooneye); age-test-roms/m3-bg-bgp/m3-bg-bgp.gb (dmg, dmg, png) | 2 ROMs; halt, ly, lcd-align, oam, stat, vram, m3 and speed-switch ROMs are unwired |
| gb | Gambatte test ROMs | partial | GPL-2.0-only | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: gambatte/cgbpal_m3/cgbpal_m3end_1_cgb04c_out7.gbc (cgb, cgb, gambatte_hex); gambatte/oamdma/oamdma_src0000_srambankchange_1_dmg08_cgb04c_out4.gbc (dmg, dmg, gambatte_hex); gambatte/bgen/bgoff_bgon_sprite_above_window.gbc (cgb, cgb, gambatte_png); gambatte/scx_during_m3/scx_0363c0/scx_during_m3_4.gbc (cgb, cgb, gambatte_png); gambatte/sound/ch1_duty0_pattern_pos0_dmg08_cgb04c_outaudio0.gbc (cgb, cgb, gambatte_audio); gambatte/sound/ch1_duty0_pattern_pos7_dmg08_cgb04c_outaudio1.gbc (cgb, cgb, gambatte_audio) | 4 of several thousand ROMs; the expected value is read from the picture's hex digits or the reference PNG named by the file suffix |
| gb | Scribbltests | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: scribbltests/lycscx/lycscx.gb (dmg, dmg, png); scribbltests/statcount/statcount-auto.gb (dmg, dmg, png_fixed); scribbltests/scxly/scxly.gb (cgb, cgb, png_layout) | 3 ROMs: lycscx, statcount and scxly; fairylake, palettely and others are unwired |
| gb | Bully | used | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: bully/bully.gb (dmg, dmg, png) | general CPU, memory, timer and PPU checks in one ROM |
| gb | Turtle tests | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: turtle-tests/window_y_trigger/window_y_trigger.gb (dmg, dmg, png) | window_y_trigger only |
| gb | Strikethrough | used | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: strikethrough/strikethrough.gb (cgb, cgb, png) | CGB sprite and OAM behaviors |
| gb | little-things-gb | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: little-things-gb/tellinglys.gb (cgb, cgb, png); little-things-gb/firstwhite.gb (dmg, dmg, png_fixed) | firstwhite (LCD on) and tellinglys with a scripted joypad; the other ROMs are unwired |
| gb | mbc3-tester | used | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: mbc3-tester/mbc3-tester.gb (dmg, dmg, png); mbc3-tester/mbc3-tester.gb (cgb, cgb, png_layout) | MBC3 ROM and RAM banking on DMG and CGB |
| gb | rtc3test | partial | unclear | relift builds each ROM and runs it headless with --case, graded by the pass protocol named in parentheses against the c-sp release's own expected result (scripts/ci/gb-corpus.sh, runtime/guests/gb/devtests/ci_corpus.py); scripts/ci/gb-cdev.sh runs the same ROMs in lockstep against the rustyboi oracle (runtime/guests/gb/devtests/devcmp_corpus.py). ROMs: rtc3test/rtc3test.gb (cgb, cgb, png) | the basic tests page; the sub-second writes and the period test pages are unwired |
| gb | AntonioND gbc-hw-tests | missing | unclear | would run headless with --png, compared with the real-hardware captures the suite ships | CGB DMA, PPU, speed switch and OAM echo tests with real-hardware captures; the device library passes them in its own runner |
| gb | Mooneye emulator-only mapper ROMs (MBC1, MBC2, MBC5) | missing | MIT | would run headless with --case through ci_corpus.py, graded by the Mooneye register signature (Fibonacci registers) as the other Mooneye cases are | bits_bank1/bank2/mode/ramg, ram_64kb, ram_256kb, rom_512kb to rom_16Mb for MBC1; MBC2 and MBC5 equivalents; direct checks of the device library's mappers through lifted code |
| gb | Mapper test ROMs for MBC6, MBC7, HuC1, HuC3, TAMA5, Camera, MMM01 | missing | unclear | no suite exists: synthetic cartridges built at test time, graded against the register maps of Pan Docs | no suite is wired; GAPS.md asks for synthetic cartridges for the register maps |
| gb | Pocket Camera and printer tests | missing | unclear | no suite exists: needs a sensor image input and a printer capture; graded by the printed image against Pan Docs' format | needs a sensor image input and a printer attachment first |
| gba | jsmolka gba-tests | partial | MIT | Prebuilt ROMs sit in the local corpus ~/.cache/relift/gba-corpus/jsmolka (MANIFEST.txt there pins the commit) for hand runs; each ROM shows its own pass or fail screen, with the oracle (check/oracle/nba) for pictures. No CI job | ARM and Thumb instruction sets, BIOS calls, memory, PPU, NES-style demo, SRAM, Flash 64 and 128, unsafe cases. Not wired: no script in scripts/ci and no test in relift/tests/e2e_gba.rs |
| gba | mGBA test suite | missing | MIT | Not run. It needs devkitARM to build (MANIFEST.txt notes no prebuilt ROM); the ROM prints pass counts per group on screen, so a headless run reads the final frame; the oracle is check/oracle/nba | Shifter, carry, multiply long, DMA, timers and timer IRQ, memory, I/O reads, SIO reads and timing, BIOS math, edge cases, video. Needs a toolchain step and a frame-reading harness |
| gba | alyosha-tas gba-tests | partial | MIT | Prebuilt ROMs in the local corpus ~/.cache/relift/gba-corpus/alyosha for hand runs; pass or fail from the ROM's own screen. No CI job | Bus, DMA, sound-FIFO DMA, interrupts, LDM and STM, memory, prefetcher, PSR, saves, serial, timers, timing. Not wired; the serial group cannot pass until SIO exists |
| gba | NanoBoyAdvance hw-test | partial | BSD-3-Clause | ROMs in the local corpus ~/.cache/relift/gba-corpus/nba-hw-test, compared against the oracle (relift-check --oracle nba, check/oracle/nba). No CI job | DMA start delay and latch, IRQ delay and cancel, HALTCNT, PPU timing and mirror, timers, bus 128 KiB boundary. Not wired; CI would need the oracle binary |
| gba | FuzzARM | partial | unclear | Generated ROMs kept locally in ~/Projects/gba (FuzzARM.gba and the data-processing ROMs) for hand runs against the oracle's final register state. No CI job | Random ARM and Thumb data-processing results with flags. Not wired |
| gba | ARMWrestler | partial | unclear | Local ROM for hand runs; it prints OK or FAIL per instruction group on screen. No CI job | ARM and Thumb data processing, load and store, multiple transfers, conditions. Not wired |
| gba | AGS aging cartridge | missing | unclear | Not available; a run would compare the cartridge's own pass screen | Console aging test, not a software conformance suite; kept as a row so the gap is explicit |
| gba | tonc demos | missing | unclear | Not run. Demos are interactive; a headless run would script input and compare frame hashes against the oracle | BG modes 0-5, affine, windows, blending, mosaic, sprites, DMA, timers, sound, serial. Frame hashes cover the PPU demos; sound and serial demos stay blocked on those units |
| gba | relift synthetic ROMs and device tests | used | MIT | relift/tests/e2e_gba.rs builds a synthetic ROM with synth and runs it; runtime/guests/gba/tests holds the console-timing, I/O, PPU, DMA, IRQ, save and BIOS vectors, run by scripts/ci/runtime-tests.sh | Not a public suite; listed because it is the only GBA check in CI today |
| gc | Dolphin hwtests | missing | unclear (check repository LICENSE per test) | Build with devkitPPC, run on a real console (or the recorded console log in the repository), compare relift output line by line; no harness yet. | Per-subsystem tests: FPU and paired singles, cache and DMA, MI, PI, EXI, DSP, GX bounding box, CP FIFO behavior. |
| gc | libogc examples | missing | unclear (libogc is zlib-style; examples vary) | Build with devkitPPC; hello world and console examples print text compared with the recorded console text; branch gc-wii reaches hello on the IR interpreter only. | Smallest first target: hello world; then video, pad and audio examples. |
| gc | gc-forever tests (YAGCD documentation corpus) | missing | unclear | By hand against real console output posted with each test; nothing is wired. | Documentation, not a harness; pick programs that print results. |
| gc | devkitPro gamecube-examples | missing | unclear (per example) | Build with devkitPPC; graphics examples compared by frame hash against a console capture or an oracle emulator run; audio by sample hash. | GX (triangles, textures, lighting, TEV), audio, pad and memory card examples. |
| gc | Wii homebrew tests (wii-examples) | missing | unclear (per example) | Build with devkitPPC; IOS-dependent examples run only after a Hollywood and IPC layer exists. | Wiimote, network, USB, SD and IPC behavior; start only after the GameCube core runs. |
| gc | Gekko instruction tests (own set) | missing | n/a | Run the same ELF on the oracle emulator and on lifted code, compare register dumps; no harness. | Integer, FP rounding and estimates, paired singles, quantization, cache, SPR access. |
| genesis | VDPFIFOTesting | missing | unclear | self-judging: run headless until the result screen and read the per-test pass flags (122 tests) from VRAM; reference is the ROM's own expectations measured on a Mega Drive | VDP ports, FIFO, read buffer, DMA, status bits, H/V counter, interrupts |
| genesis | r57shell smd_emu_tests | missing | MIT | frame hashes of each result screen against an oracle emulator; the BCD and opcode size tests print their own verdict | 68000 BCD and opcode sizes, VDP behaviors, 6-button pad response, Team Player and 4-Way Play reading |
| genesis | 240p Test Suite (Mega Drive) | missing | GPL-3.0-only | frame hashes of each pattern against an oracle emulator; no self-check | H32/H40, interlace, scroll, sprites, sound tests |
| genesis | SingleStepTests m68000 | missing | MIT | per-instruction JSON cases run on the lifted instruction bodies like scripts/ci/z80-sst.sh; expected state is the cases' own (MAME microcoded core) | 68000 registers, flags, memory and bus cycles per instruction; needs a 68000 CPU crate |
| genesis | SingleStepTests 680x0 | missing | unclear | per-instruction JSON cases (about one million) on the lifted bodies; expected state is the cases' own | 68000 instruction set including address error frames |
| genesis | SingleStepTests z80 | missing | MIT | per-instruction cases on the lifted bodies (scripts/ci/z80-sst.sh, already run for the sms guest's Z80) | the sound CPU's instruction set; the Mega Drive bus wiring is not covered |
| java | javap agreement | partial | GPL-2.0-only WITH Classpath-exception-2.0 | guests/java/formats/tests/javap.rs with RELIFT_JAVAP set; not in CI | every method of the fixture JARs (versions 45, 48 and 49) agrees on version, descriptor, flags, stack and locals, exception table and line count; fixtures are our own Java |
| linux | relift Linux corpus | used | MIT | Each program is built static (and static-PIE, glibc and dynamic variants) with the pinned zig, run natively on arm64 hardware, x86-64 and i386 (this PC's kernel runs both) to record expected.stdout and exit code, then lifted and run again and compared byte for byte; guests/linux/guest/corpus/check.sh, CI jobs tests-i386-corpus-1 to -24 (scripts/ci/tests-i386-corpus.sh) and tests-relift-e2e-linux (scripts/ci/tests-relift-e2e.sh linux) | Covers the common libc paths: file I/O, signals, threads, sockets, epoll, processes, Go and C++ runtimes. No x86-64 CI job yet (GAPS.md); hosted i386 job runs the static non-C++ programs in auto mode only. |
| linux | LTP syscalls | missing | GPL-2.0-or-later | Each test is a standalone binary that prints TPASS, TFAIL, TBROK or TCONF and exits with a status; build the tests statically with the pinned zig for each guest architecture, run each natively on a Linux host as the reference, then lift and run the same binary and compare the per-test result lines and exit status. A harness would sit beside the corpus (guests/linux/guest/corpus) and run in parts of under 15 minutes | About 1,400 tests, one or a few per system call, named by the call (read01, mmap12). Tests that need root, mount, a loop device, the network stack or kernel modules report TCONF natively and are skipped on both sides. Best suite to turn missing rows into implemented ones, since each missing call has its own tests. |
| linux | LTP open posix testsuite | missing | GPL-2.0-or-later and others | Each test is a standalone binary that exits 0 for pass; build static, run natively as the reference, then lifted, and compare exit status and output | POSIX conformance of the libc and kernel interface: threads, semaphores, message queues, timers, signals. Overlaps the corpus on signals and threads; the mq_ and timer_ groups need system calls relift does not handle yet. |
| linux | kselftest | missing | GPL-2.0 | Build a chosen subset statically (the TAP output of each program is the result); run natively as the reference, then lifted, and compare the TAP lines. Subsets that apply: futex, timers, signal, mincore, mm (mmap, mremap), x86 (ldt_gdt, sigreturn, syscall_numbering on x86), arm64 (signal and tags subsets), clone3, close_range, openat2, pidfd, memfd, filesystems (dnotify, epoll, statmount), size, exec, rlimits | Targets kernel behavior, so many programs need root, a recent kernel or a feature relift lacks and skip natively. The x86 and arm64 subsets test the architecture entry paths (signal frames, ldt, syscall numbering) that the system call tables here do not show. |
| linux | libc-test | missing | MIT | Each test is a standalone program built static with the pinned zig, run natively as the reference, then lifted, and the exit status and output compared | Tests a libc through its public interface: functional (stdio, string, math, malloc, pthread), regression and math tests. Exercises relift's guest through musl, which relift's own corpus already uses; a good cheap second check of the libc-level system calls. |
| macos | xnu tests (darwintests) | missing | unclear (APSL 2.0 in the file headers; GitHub reports no standard SPDX id) | Not wired. Reference: a native run of the same binary on the Mac (ssh mac, Apple M2, macOS 26.4.1): each test is a self-contained Mach-O that prints T_PASS/T_FAIL lines and exits with a status, so the harness runs it natively and lifted and compares the exit status and the test lines. No harness or CI job exists in the repository. | Covers the syscall, trap and MIG surface of the three tables (mach_port*, mach_timebase_info, mach_continuous_time, gettimeofday, fcntl, posix_sem, sysctl*, vm_*, kqueue*, pipe*, ipc/*). Needs the darwintest header and libdarwintest_utils, which are not in the public XNU tree and not on the Mac (only Xcode's command line tools), so the tests do not build as they are. Many need entitlements, root or private SPI and cannot run lifted; the unit folder runs inside the kernel and is out of scope. |
| macos | Libc tests | missing | unclear | Not wired. Same method: the test binary run natively on the Mac and lifted, exit status and printed lines compared. | User-space C library behavior on top of the BSD calls (stat, time, string, stdio, pthread). Exercises the syscall layer indirectly; the same darwintest dependency as the xnu tests. |
| macos | libpthread tests | missing | unclear | Not wired. Same method as the xnu tests. | bsdthread_register, workqueue and pthread_kill paths. Depends on the workqueue and signal delivery the layer does not have yet (bsdthread_register is answered but records nothing). |
| macos | relift macos_tests (own C tests) | partial | MIT | make -C runtime test builds macos_tests (runtime/Makefile); it runs in the runtime-tests CI jobs on Linux and macOS. The expected values come from captures on the Mac (runtime/tools/macos/*cap.c, recorded in the file comments), not from a live comparison run. | Covers the semaphore traps, restartable ranges, getfsstat, getattrlist, getdirentries64, getattrlistbulk, chdir, csrctl, the trap table names against xnu's table, and the fixed-mapping refusal. Not a third-party suite; listed because it is the only wired check of this surface today. |
| macppc | qemu-ppc differential (G3, G4) | partial | GPL-2.0 (QEMU, external program only) | cargo test -p relift-cpu-ppc --test program | Integer, FP and VMX programs match QEMU word for word. QEMU is not hardware: the G4's fres and frsqrte estimates (the 750's tables reused; the 7400 manual gives only an error bound), the mffs high word and non-IEEE mode follow the 750 model and are unverified on a real 750 or 7400. |
| n64 | n64-systemtest (lemmy-64) | partial | MIT | The console's own expected values, copied from the suite's RSP tests and replayed on the IR interpreter by cpus/rsp/tests/cop2/systemtest.rs, run by cargo test in the cpus part of scripts/ci/tests-workspace-part.sh. The ROM itself is not run. | Only the RSP vector unit known answers are wired. Not wired: the CPU, COP0, TLB, exception, FPU, MI, RDP, SP memory, PIF memory and cartridge memory tests |
| n64 | nemu64-test (lemmy-64's successor) | missing | MIT | Self-judging ROM: it prints Done! Tests: N. Failed: F on screen and to the ISViewer buffer, so a headless run needs only the frame count and the screen text; the console is the reference (no oracle needed). A CI job would build it with Rust and nust64, run game --headless --frames N --png, and read the count from the picture or a test-only hook on the ISViewer address. | Same tests as n64-systemtest with newer ones (cycle, timing and cop0hazard feature sets); covers CPU, COP0, TLB, exceptions, FPU, MI, RDP basics, RSP, PIF and cartridge access |
| n64 | PeterLemon N64: CPUTest and CP1 (Krom) | partial | Unlicense | Run by hand; GAPS.md records public ROMs matching the ares oracle (check/oracle/ares) in test runs, with no CI job. The reference is the ares frame or RDRAM hash at a fixed frame; the ROMs draw their results on screen. | VR4300 integer, 64-bit, branch and FPU instruction tests. Not wired: a fixed-frame hash list and a job in scripts/ci |
| n64 | PeterLemon N64: RSPTest and RSP (Krom) | partial | Unlicense | Run by hand against the ares oracle; no CI job. The ROMs run RSP programs and draw the result, so the check is the picture hash at a fixed frame. | RSP scalar and vector instruction tests and the RSP DMA tests. Not wired: the hash list and a job |
| n64 | PeterLemon N64: RDPTest, RDP, RCP and Video (Krom) | partial | Unlicense | Run by hand: runtime/guests/n64/tests/test_n64.c replays the video setup these ROMs write and checks the command stream; the picture is compared with the ares oracle by hand. No CI job. | One ROM per RDP command or mode (triangles, rectangles, textures, combiner, blender, fill, copy) and the VI modes. This is the widest RDP coverage available; the pictures can be hashed per ROM |
| n64 | PeterLemon N64: Input, Interrupt, Sound, RDRAMTest and the rest | missing | Unlicense | Same harness as the other PeterLemon rows once a hash list exists; Input needs scripted pad input (the p1 port) and Sound needs the AI wav capture (--wav) | Controller, MI interrupt, AI audio and RDRAM tests |
| n64 | Dillon's n64-tests | missing | unclear | ROMs built with bass and chksum64; a mature emulator is expected to pass by booting, and the result protocol per ROM has to be read before wiring. Reference would be the ares oracle or the ROM's own pass screen. | CPU instruction tests (addiu, addu, and, andi, daddiu, dsll, nor, or, sll and others) and a basic boot test; no license file in the repository, so only fetch by hash and do not vendor |
| n64 | Dillon's rsp-ruination | missing | unclear | RSP torture test; read its pass protocol first, then run headless and compare against the ares oracle's output | RSP stress; no license file in the repository |
| n64 | rsp_inval_instrs (sauraen) | missing | Unlicense | Records the behavior of invalid RSP instructions measured on a console; compare its result words against cpus/rsp decode of those words | Covers the rsp.invalid-instr row in modes.tsv |
| n64 | libdragon tests (Rasky) | missing | Unlicense | tests/testrom.c runs each test and prints PASS or the failure to the debug log (ISViewer or USB) and the screen; the console is the reference. A job would build the ROM with the libdragon toolchain and read the log through a test-only hook on the ISViewer address. | test_cache, test_cop1, test_dma, test_exception, test_irq, test_rdpq*, test_rspq, test_timer and file system tests; covers CACHE ops, FPU, PI DMA, interrupts and the RSP queue |
| n64 | ares N64 core (oracle) | partial | ISC | check/oracle/ares builds a headless oracle that runs VR4300 instruction units from JSON state, compared by relift-check --oracle ares lift; RSP and device timing ported from it are checked in runtime/guests/n64/tests. Whole-ROM runs against it are by hand. | VR4300 lifting is covered; whole-system frame, RDRAM and audio comparisons are not wired |
| n64 | relift synthetic N64 tests | used | MIT | C unit tests through scripts/ci/runtime-tests.sh, Rust tests through the workspace jobs, and e2e_n64 in the n64 part of scripts/ci/tests-relift-e2e.sh (a synthetic ROM built, run and checked); scripts/ci/gdb-n64.sh runs a synthetic cart under gdb | Machine registers, SP and DP, SI, AI, saves, picture, the VR4300 layer and the lifters; no public ROM |
| nds | check/nds-timing (hwtest timing ROMs) | used | own | The ROM built with devkitPro runs through relift and is compared with the consoles' own measurements: scripts/ci/nds-timing-sdk.sh (jobs nds-timing-build and nds-timing-sdk in .github/workflows/ci.yaml) and relift/tests/e2e_nds_timing.rs; the clang-built rom/timing.nds and rom/calls.nds are the headless copies (compare.py against hw.csv) | 578 ARM9 and 474 ARM7 timing cases, BIOS call, cartridge transfer, wake and bus contention cases. Covers CPU, cache, TCM, MPU, main RAM arbitration, DMA-free bus timing and BIOS call cost. open.csv lists cases relift does not match yet |
| nds | relift NDS runtime unit tests | used | own | Each test drives the device model directly and compares with values from the oracle emulator and the GBATEK rules, as the file headers say | backup, bios, cart, code, disp, 3D display and GX scenes, dma, gameid, input, ipc, lcd, map, sound, spi, sys, timer, timing and vram. No Wi-Fi, no DSi |
| nds | relift NDS end to end (synthetic cartridge) | used | own | A two-CPU cartridge built at test time with clang and ld.lld goes through import, build and a headless run; the test checks words in main RAM and the power-off. gdb-nds.sh runs a real gdb against the built program | FIFO, DIV, timers, SPI power management, halt and wake; the lifted-code path, not the register surface |
| nds | armwrestler (DS version) | missing | unclear | Reference: the console's expected results for ARM and Thumb data processing, multiplies, loads and stores; the ROM draws its result pages in LCDC display mode, so a headless harness reads VRAM bank A or the frame after each page. Compared against the pass state the ROM reports on screen | ARM and Thumb instruction groups on the ARM9 (the ARM7 build is armwrestler-arm7.asm in the same repository). Not wired: needs a fetch-by-hash step in a new scripts/ci/nds-corpus.sh and a page-advance script on the key input |
| nds | rockwrestler | missing | unclear (no license file found: runner use only, fetch by hash, never commit) | Reference: pass or fail digits on screen per test; drive it headless with scripted key input and read the frame, as for armwrestler | ARMv5 instructions, condition codes, IPCSYNC, IPC FIFO, DS MATH, memory control and interrupts. Not wired |
| nds | Community NDS test ROMs (unpinned) | missing | unclear | Reference: the pass marks the ROMs print, or the oracle emulator's frame hashes. Not wired | GPU, DMA timing, IPC and card probes written for an emulator's regressions; coverage per ROM unknown until fetched |
| nds | Jakly's and hcs's DS tests | missing | unclear | Reference: each ROM's own pass marks, headless through the frame log. Not wired | Hardware-register and 3D probes; coverage unknown until fetched |
| nds | DSi test ROMs | missing | unclear | Would run against a DSi console capture; not applicable until DSi mode exists (GAPS.md, DSi mode) | SCFG, NDMA, SD, AES, I2C and camera registers; all rows in the DSi group of registers.tsv and modes.tsv |
| nds | AGS-style aging cartridge for the DS | missing | n/a | No public suite; the nearest are the test ROMs above and check/nds-timing's own cases | Listed to say there is no public equivalent of the GBA aging cartridge for DS |
| nds | libnds examples | missing | unclear | Reference: the ROMs' own output through the no$gba debug port (supported by io.c) or frame hashes against the oracle emulator | Graphics 2D and 3D, sound, input, card and FIFO examples built with devkitPro; a wide smoke corpus, not a conformance suite |
| nds | Public DS homebrew with oracle comparison (relift-check) | partial | own | Run by hand: frame and audio hashes of relift against the oracle emulator for chosen ROMs (the unit tests quote the oracle); no CI job | Used to settle values in vram.c, gpu3d_render.c, spi.c and others; not a standing check |
| neogeo | SingleStepTests m68000 | missing | MIT | per-instruction JSON cases (MAME microcoded core) on the lifted instruction bodies | 68000 registers, flags, memory and bus cycles; relift runs the 680x0 set below instead |
| neogeo | SingleStepTests 680x0 | partial | unclear | cpus/m68k/tests/sst.rs on the IR interpreter, by hand with RELIFT_M68K_SST pointing at the cases; not in CI | 1,000,060 cases: state 996,320 and clocks all pass; the rest are listed in cpus/m68k/README.md |
| nes | blargg CPU tests (instr_test-v5, instr_timing, instr_misc, cpu_interrupts_v2, cpu_dummy_reads, branch_timing_tests, cpu_reset, cpu_timing_test6) | missing | unclear | headless; blargg's ROMs write a status byte at $6000 and text from $6004 (signature DE B0 61 at $6001); pass when $6000 is 0; per-ROM result lines | official and unofficial instructions, timing, dummy reads, interrupts, reset state |
| nes | blargg PPU tests (ppu_vbl_nmi, ppu_sprite_hit, ppu_sprite_overflow, ppu_open_bus, oam_read, oam_stress, blargg_ppu_tests_2005.09.15b, vbl_nmi_timing) | missing | unclear | headless; blargg's ROMs write a status byte at $6000 and text from $6004 (signature DE B0 61 at $6001); pass when $6000 is 0; the older 2005 ROMs only show the result on screen, so they need a frame hash recorded from a reference emulator | vblank and NMI timing, sprite 0 hit, sprite overflow, OAM, open bus, palette RAM |
| nes | blargg APU tests (apu_test, apu_reset, blargg_apu_2005.07.30, pal_apu_tests, dmc_dma_during_read4, sprdma_and_dmc_dma, apu_mixer) | missing | unclear | headless; blargg's ROMs write a status byte at $6000 and text from $6004 (signature DE B0 61 at $6001); pass when $6000 is 0; apu_mixer needs audio compared with the hardware recordings it ships | length counters, frame counter and IRQ, DMC, DMA cycle stealing, mixer |
| nes | blargg mmc3_test_2 | missing | unclear | headless; blargg's ROMs write a status byte at $6000 and text from $6004 (signature DE B0 61 at $6001); pass when $6000 is 0 | MMC3 scanline counter and IRQ |
| nes | nestest (kevtris) | missing | unclear | headless automation mode: start at $C000 and compare each instruction's registers and cycle count with the published nestest.log; errors land in $02 and $03 | every official and unofficial opcode and addressing mode; the first CPU test to wire |
| nes | AccuracyCoin | missing | MIT | headless with the ROM's automatic run of all tests; read the per-test result table from RAM after it finishes (no reference emulator needed) | over a hundred CPU, PPU, APU, DMA and open-bus accuracy tests on one NROM cartridge |
| nes | SingleStepTests 65x02 (nes6502) | used | MIT | scripts/ci/mos6502-sst.sh runs the 256 nes6502 files against the lifted instruction bodies of the RP2A03 template set (cpus/mos6502/tests/sst.rs, JAM excluded); expected state and bus cycles are the cases' own | all 256 opcodes of the 2A03 core (no decimal mode), registers, memory and cycles |
| nes | bisqwit tests (cpu_dummy_writes, cpu_exec_space, ppu_read_buffer) | missing | unclear | headless; blargg-style status at $6000 | dummy writes, executing from I/O space, the $2007 read buffer |
| nes | Holy Mapperel | missing | Zlib | headless per mapper build; frame hash of the result screen against a reference emulator (Mesen) capture | PRG and CHR bank reachability, PRG RAM, CHR RAM and mirroring for over a dozen mappers |
| nes | nesdev mapper tests (mmc3irqtest, mmc5test_v2, vrc24test, fme7acktest, serom, mmc1atest, 31_test, submapper tests 2/3/7/34, test28, FdsIrqTests) | missing | unclear | headless; on-screen results hashed against a reference emulator | board-specific IRQ counters, banking and FDS IRQ |
| nes | nes-audio-tests | missing | unclear | headless audio capture compared with the hardware recordings in the repository | APU and expansion audio (VRC6, VRC7, FDS, MMC5, N163, 5B), NSF behavior |
| nes | 240p Test Suite (240pee) | missing | GPL-2.0-or-later | headless with scripted input; frame hashes against a reference emulator | video timing, overscan, palette, MDFourier tones |
| nes | allpads | missing | Zlib | headless with scripted controller input; screen hash against a reference emulator | standard controller, Four Score, Zapper, Arkanoid, SNES mouse and other input devices |
| ngp | SingleStepTests tlcs900h | missing | unclear | per-instruction cases on the lifted bodies, not wired; the expected state is ares-generated, so it checks the lifter against ares only | the CPU instruction set; no bus wiring |
| orbis | none known | missing |  | no public suite | the crate's tests build synthetic Sony ELFs in both table layouts and parse them, with truncation and byte-flip fuzzing; a local check (not committed) unwraps OpenOrbis-built homebrew fake SELFs (an eboot.bin, libc.prx, libSceFios2.prx) and matches create-fself's own ELF output byte for byte, run with RELIFT_ORBIS_FSELF_DIR |
| orbis | PS4 homebrew test programs (OpenOrbis toolchain samples) | missing | GPL-3.0 | build the samples with the OpenOrbis toolchain, lift the resulting ELF and compare its output with a run on a console; the samples print or draw, they carry no expected-output files | homebrew demos of libkernel, video out, pad and audio; not a conformance suite: no known-answer files, so a console run gives the answers |
| orbis | AMD GCN ISA conformance | missing |  | no public suite | no public known-answer test set for GCN shader instructions is known |
| ps1 | ps1-tests (JaCzekanski) | used | MIT | scripts/ci/ps1-suites.sh lifts and runs the programs headlessly in eight CI shards; check/ps1-tests/compare.py grades TTY and mode-matched VRAM against the captured results | No BIOS or archive is shipped; the table separates passing, known failing, captureless and explicitly skipped programs. |
| ps1 | Amidog psxtest_cpu and psxtest_gte | missing | unclear | Would run as PS-EXEs on the lifted program with the TTY text compared against the recorded console output; no harness exists | cpus/mips/README.md names psxtest_cpu as the source of a console-recorded load-delay result that is not wired; covers every MIPS I instruction, delay slots and exceptions (cpu) and every GTE command with checksums (gte) |
| ps1 | PeterLemon PSX tests | missing | unclear | Would run as PS-EXEs headless: the GPU tests compare VRAM against the repository's reference images, the CPU and GTE tests print or draw results | covers CPU instructions, GTE, GPU primitives, SPU and MDEC demos; none is wired |
| ps1 | relift C unit tests for the PlayStation devices | used | MIT | make -C runtime test through scripts/ci/runtime-tests.sh in .github/workflows/runtime.yaml; the expected values come from psx-spx and from console captures where the device is in ps1-tests | values worked from psx-spx where no console capture exists, so they check relift against its reading of the spec |
| ps1 | relift ps1exe programs against the Mednafen oracle | partial | MIT | Each program runs in relift and in the Mednafen oracle built by check/oracle/mednafen/build.sh; the compare scripts diff the logs or samples | Run by hand: not a CI job. SIO0 (12 cases), SPU voices and reverb sample for sample, MDEC word counts and DMA1 offsets; no GPU or CD-ROM compare yet |
| ps1 | relift lifted PS-EXE on the IR interpreter | used | MIT | cargo test -p relift-cpu-mips: the program lifted block by block and run on the IR interpreter; its I/O writes are compared with fixed values | linked-list walk with load delays, a GTE SQR and I/O stores; a smoke test, not a conformance suite |
| ps1 | PSn00bSDK pad driver (hardware-proven software) | partial | MPL-2.0 | Run by hand against the SIO model to check /ACK handling; not committed and not in CI | checks the pad exchange only |
| ps1 | psx-spx test notes (hardware timing tables) | partial | unclear | Rates and bit layouts are taken as written into the device sources; no program is run against them | listed because relift's values of record for DMA rates, CD-ROM timing and SPU transfers come from here and are marked inferred where psx-spx hedges |
| ps2 | ps2autotests | missing | ISC | the console's own output: each test prints to stdout and its .expected file holds a PS2's output; run headless by lifting each ELF (55 EE programs) and IRX (23 IOP modules) and diffing stdout line by line against .expected | EE integer, FPU, MMI, COP0, VU0 macro and micro mode, DMA, VIF, scratchpad, GS SIGNAL and LABEL, memory, kernel threads, interrupt order, and IOP CPU and kernel tests; ELFs are prebuilt in the repository or built with ps2sdk; no harness in relift |
| ps2 | relift R5900 known answers | used | MIT | hand-worked from the EE Core Instruction Set Manual and run on the IR interpreter by the CI job tests-workspace-cpus (scripts/ci/tests-workspace.sh) | integer and MMI templates only; not a public suite, listed because it is the only PS2 check that runs today |
| ps2 | ps2sdk samples | missing | unclear | native EE programs built with the ps2sdk toolchain; no console output to compare, so the reference would be the program's own checks and a recorded run from another implementation of the same ELF | GS, VIF, DMA, pad, memory card and SIF RPC use; the licence is AFL-style and must be read before pinning |
| ps2 | PS2 hardware testers (homebrew) | missing | unclear | repair-bench programs that need pads and memory cards and report on screen; no headless reference | controller ports and memory cards only; low value for the lifter, kept as a list entry for the SIO2 and PADMAN/MCMAN modules |
| ps3 | ps3autotests (RPCS3) | missing | unclear | the console's TTY output: each ELF prints through sys_tty_write and its .expected file is preferably from a real PS3; run headless by lifting the PPU and SPU code and diffing the output against .expected; tests/cpu/ppu_fpu has a very large expected file | PPU integer, floating point and AltiVec, SPU, syscalls and libraries; the expected files are not all from a console; read the licence before pinning |
| ps3 | ps3autotests (original, AlexAltea) | missing | unclear | same layout (file.elf, file.expected, file.c); the older source of the RPCS3 suite | kept for comparison; prefer the RPCS3 copy |
| ps3 | PSL1GHT samples | missing | MIT | native PPU and SPU programs built with the ps3dev toolchain; no console output to compare, so a run would compare against recorded output from the same program | audio, graphics (RSX), input, SPU and network samples; the licence is stated in the repository as MIT |
| ps3 | SPU instruction known answers | used | MIT | the ISA's register transfer language written as a reference in the test, run on the IR interpreter by the CI job tests-workspace-cpus | all 116 register-form encodings, 4,000 random operand sets per floating point instruction; not a public suite |
| ps3 | SPU console probe replay | used | MIT | records measured on a PS3 (22,246 records) replayed through the lifted instructions in tests-workspace-cpus | floating point estimates, interpolation, double precision and conversions; the one place relift compares against a console |
| ps3 | SPU program kat.elf | used | MIT | an SPU program built with the PS3 toolchain, lifted one instruction at a time and checked against the same C built for the host, in tests-workspace-cpus | integer work over 70 mnemonics; no floating point, no channels, no DMA |
| ps5 | none known | missing |  | no public suite | no public known-answer tests for the PS5 kernel, libraries or AGC; RDNA 2 shader instructions have none either |
| psp | pspautotests | missing | unclear | each test PRX lifted, built and run headless, its stdout diffed against the repository's .expected file (recorded from a PSP) | kernel, io, threads, CPU, FPU and VFPU; most tests need services the runtime does not serve yet |
| saturn | libyaul-examples | missing | unclear | would be built with the libyaul toolchain and run headless with frame and audio hashes compared against Mednafen or Ymir | example programs per subsystem: SH-2 DIVU, DMAC, FRT, WDT, dual CPU, SCU DSP and timers, SMPC RTC, SCSP, CD block, VDP1 and VDP2 features; demonstrations, not self-checking |
| saturn | libyaul | missing | MIT | the SDK whose drivers the examples use; its programs would be lifted and compared against an emulator trace | the register-level drivers of every chip; no test ROM of its own |
| saturn | YabauseUT | missing | GPL-2.0-only | built to a disc image and run headless; the ROM prints pass or fail per test on screen, read from VDP2 text or RAM | self-checking unit tests for SH-2, slave SH-2, SCU and SCU DSP, SMPC, CD block, MPEG, SCSP, 68000, VDP1, VDP2 and cartridges |
| saturn | celeriyacon test ROMs (sh2test, scutest, scsptest, smpctest, cdbtest, vdp2test) | missing | unclear | self-checking on hardware-verified results; would run headless with the result screen read from VDP2 VRAM | SH-2 edge cases and on-chip module timing, SCU DMA, DSP and interrupts, SCSP, SMPC, CD block and VDP2 register and counter timing |
| saturn | saturn-examples | missing | MIT | bare-metal programs; would run headless with frame hashes compared against Mednafen | VDP1, VDP2, SCSP, SCU DSP, SMPC and CD block fixtures; not self-checking |
| segacd | 240p Test Suite (Sega CD) | missing | unclear | frame hashes of each pattern against an oracle emulator; no self-check; needs a built disc image | VDP patterns and sound tests on the Mega-CD; the repository's license file is not recognized by GitHub (NOASSERTION) |
| segacd | megadev examples | missing | MIT | built Mega-CD programs run headless with frame and audio hashes against an oracle emulator; no self-check | backup RAM, graphics, PCM playback and the ASIC's stamp transforms: the closest public programs to the registers and ASIC tables |
| segacd | SingleStepTests m68000 | missing | MIT | per-instruction JSON cases run on the lifted instruction bodies; expected state is the cases' own (MAME microcoded core) | the sub CPU's 68000 instruction set; needs a 68000 CPU crate; the Mega-CD bus wiring is not covered |
| sms | ZEXDOC | used | GPL-2.0-only | scripts/ci/z80-zexdoc.sh lifts zexdoc.com with the Z80 frontend, emits C, runs it natively and requires all 67 groups OK (relift/tests/z80_zexdoc.rs); the expected output is the exerciser's own CRC table | the Z80 instruction set without flag bits X and Y; runs as a CP/M program, not through the Master System machine |
| sms | ZEXALL | partial | GPL-2.0-only | run by hand in the Sega spike against the ares oracle (guests/sms/README.md); stops at RAM code whose opcode bytes change; not in CI | documented and undocumented flags |
| sms | SingleStepTests z80 | used | MIT | scripts/ci/z80-sst.sh runs 1604 files of 1000 cases each against the lifted instruction bodies; expected state is the cases' own | per-instruction registers, flags, memory and bus cycles |
| sms | relift SG-1000 test ROM | used | MIT | built through relift import and build with an ares exec trace (RELIFT_SMS_TRACE) and run headless; five frame CRCs and four RAM hashes are those the ares SG-1000 core gives | TMS9918A graphics 1, 2, text and multicolor with random VRAM, sprites, frame IRQ, pad, PSG |
| sms | relift synthetic SMS ROM | used | MIT | lifts a hand-assembled ROM per bank and slot and RAM code, runs headless 60 frames and checks the interrupt counters in work RAM | banking through the Sega mapper, RAM code, interrupts |
| sms | Sega 8-bit oracle corpus (26 test and homebrew ROMs) | partial | ISC | run by hand: frame CRCs, VRAM and CRAM hashes against sega-oracle for 3000 frames; 23 of 26 match, zexall and zexdoc stop at RAM code; not in CI | VDP, ports, mappers, PSG as a whole |
| sms | Commercial ROM sample (60 titles) | partial | unclear | by hand against sega-oracle for 3000 frames: 59 of 60 match; not in CI | real-game coverage of mappers and VDP use |
| sms | PSG script comparison | partial | MIT | random write scripts run on psg-step (ares) and sms_psg_script; per-sample outputs must be identical; by hand | SN76489 on SMS and Game Gear |
| sms | YM2413 script comparison | partial | MIT | random write scripts against ares ym2413-step; by hand | YM2413 registers except the test register |
| sms | VDPTEST | missing | unclear | would run headless against the ares oracle frame CRCs (sega-oracle) with a scripted pad; one ROM, a few frames | VDP flags, counters, mode 4 timing, sprite overflow and collision |
| sms | Flubba's VDP test | missing | unclear | would run headless against sega-oracle frame CRCs; one ROM | VDP interrupt and status timing |
| sms | SMS Power test and demo ROMs (SMS Power coding competitions, Maxim's tests) | missing | unclear | each ROM against sega-oracle for N frames by the scripts in check/oracle/ares/sega; compare per-frame CRCs | display, PSG, I/O port and mapper tests written by the community |
| sms | Mapper tests (Codemasters, Korean, MSX, 4 Pak) | missing | unclear | synthetic ROMs as relift/tests/sms_run.rs does, one per mapper, against sega-oracle for the mappers it implements | bank registers and RAM select; the Korean variants have no model yet |
| sms | Game Gear port and link tests | missing | unclear | synthetic ROM against sega-oracle for ports 0x00-0x06 | EXT port and serial registers |
| snes | blargg SPC700/DSP tests | missing | unclear | each ROM reports pass or a failing case on screen; run headless by lifting the ROM and reading the result from VRAM (or the frame) after a fixed frame count, compared with a console's result | SPC700 instructions and timing, S-DSP registers, envelopes and BRR output, APU timers and memory access timing |
| snes | PeterLemon SNES tests | missing | unclear | CPUTest ROMs (23 65C816 groups: ADC, AND, ASL, BIT, BRA, CMP, ..., TRN; 7 SPC700 groups: ADC, AND, DEC, EOR, INC, ORA, SBC) draw PASS/FAIL per case on screen; run headless by lifting each .sfc and diffing the frame (or the BG map in VRAM) against a capture from a console or a cycle-accurate reference (ares, bsnes) | 65C816 and SPC700 instruction results and flags (self-checking); the rest are demos without a self-check: PPU (BG maps, HDMA, mode 7, mosaic, windows, blend, interlace), SPC700 sound (BRR, noise, pitch modulation), 58 GSU (Super FX) programs, LoROM/HiROM FastROM/SlowROM banking, MSU-1; no LICENSE file in the repository |
| snes | undisbeliever snes-test-roms | missing | Zlib | small ROMs for single hardware behaviours, most visual or printed to a text buffer; run headless against a frame or WRAM capture from a console | hardware-tests: HDMA timing and HDMAEN latch, INIDISP brightness and mid-frame enable, VRAM mid-scanline writes, WRMPYB in flight, auto-joypad and joypad reads, OBJ dropout, audio; hardware-glitch-tests: DMA ending at HDMA start, S-CPU-A DMA bug, INIDISP/SETINI early-read glitches; VMAIN address remapping |
| snes | SingleStepTests 65816 | missing | MIT | JSON per opcode (emulation and native mode): initial CPU state and RAM, final state, and every bus cycle; run headless by lifting each test's instruction and comparing registers, flags, memory and cycle count | every 65C816 opcode in E=1 and E=0 with M/X variations, 10,000 cases per opcode, bus activity per cycle |
| snes | SingleStepTests SPC700 | missing | MIT | JSON per opcode: initial and final SPC700 state, RAM and bus cycles; run headless by lifting each instruction and comparing state and cycle count | all 256 SPC700 opcodes; no I/O-port or DSP side effects |
| snes | gilyon snes-tests | missing | MIT | cputest and spctest ROMs run every case and show the failures on screen; run headless by lifting the ROM and reading the pass/fail result from WRAM after it finishes; the release zip's tests.txt lists each case's inputs and expected outputs | 65C816: all opcodes but STP and WAI in every addressing mode, flags and wrapping in emulation and native mode (cputest-full, cputest-basic); SPC700 instruction results (spctest); no cycle counts, interrupts or MMIO |
| snes | TASVideos SNES accuracy tests | missing | unclear | a catalogue of test ROMs and known-difficult games with the expected console behaviour; each entry needs its own capture-based check | timing-sensitive titles and tests (open bus, DMA, HDMA, IRQ timing, mid-frame PPU writes); used as a checklist, not a runnable suite |
| switch | relift Switch runtime C tests | used | MIT | Native: each test calls rl_svc, the IPC path or a service handler directly on the host and checks against values written from the spec; make -C runtime test, CI job c-tests in .github/workflows/runtime.yaml (linux and macos) | Covers sync SVCs (test_sync.c), scheduling (test_sched.c), memory (test_mem.c), IPC encoding (test_ipc.c) and one test_srv_*.c per service; no lifted guest code runs, so it checks the runtime half only |
| switch | relift tiny A64 programs | used | MIT | Lifted: hand-assembled A64 programs (eh, fiber, ret, spin, pac, cpuexact) packed as NSOs, lifted, built and run natively on the host, compared with the output the program is written to produce; relift/tests/e2e*.rs in CI jobs tests-relift-e2e-* | Covers CPU semantics, exceptions (also thrown in a fiber resumed by a guest stack switch), return handling, the scheduler under a spin wait and PAC; touches only a handful of SVCs (exit, sleep, thread, break) |
| switch | relift own libnx test programs | partial | unclear | Lifted: built with libnx on a developer machine, lifted and run natively, output compared with the program source expectations; run by hand, not in CI. spin_flag and llsc_stress are recorded as passing recompiled | Needs the test sources committed under a tests folder and a CI job that builds them with a pinned libnx and zig or aarch64 clang; covers SVCs of the libnx runtime (heap, threads, mutex, condvar, tick, sleep, exit) |
| switch | libnx | partial | ISC | Lifted: libnx is linked into every test program above, and relift also reads its message layout for the IPC tests (runtime/guests/switch/tests/test_ipc.c); no libnx-owned test suite is run | libnx ships no unit-test suite for SVCs; its value is the real startup, heap, thread, TLS and IPC code paths a program uses |
| switch | switch-examples (libnx examples) | missing | unclear | Would run lifted and headless: each example built as NRO or NSO, run with a scripted input and no display, compared with a stored log or frame hash from a native run on a reference build; harness not written | Covers threads, mutex, IPC to services, memory mapping, graphics and audio samples; most need services relift handles (hid, vi, nvdrv, audout); license varies per example so check each before copying anything |
| switch | deko3d examples | missing | unclear | Would run lifted with the Vulkan forwarding path on lavapipe, compared by frame hash against a reference run; harness not written | Covers the deko3d GPU API on the Switch 1 path; not SVC coverage |
| switch | SVC and IPC hardware test programs | missing | unclear | Nothing to run today; a console is not available. Expected outputs would have to come from the Switchbrew wiki and a console run, so relift writes its own (see the libnx test row) | A public conformance suite for SVC return codes and edge cases (bad handles, bad alignment, timeouts) was not found; the rows marked missing and partial in svc.tsv are the places such tests are needed |
| symbian | e32image.py agreement | partial | MIT | guests/symbian/formats/tests/oracle.rs with RELIFT_NGAGE_TOOLCHAIN set; not in CI | every header field, the import blocks and both relocation lists of a synthetic image agree, and the dumper's own checks pass |
| symbian | png2mbm.py agreement | partial | MIT | guests/symbian/formats/tests/oracle.rs with RELIFT_NGAGE_TOOLCHAIN set; not in CI | a synthetic 37x23 image and its mask, written with 24-bit and byte RLE and uncompressed, decode to the same RGBA pixels |
| symbian | rcomp agreement | missing | MIT front end, Symbian Example Source Code licence compiler | not run: the compiler is built only from legacy source tarballs that ngage-setup downloads, which this lane cannot install | guests/symbian/formats/tests/rsc.rs checks hand-built files of every layout instead |
| ticalc | TI link file corpus (ticalc.org archives) | missing | unclear | not run: no harness | Third-party programs of mixed licenses; would need a licence check per file before any is used |
| ticalc | SingleStepTests z80 | missing | MIT | not run: no machine to compare against | Z80 instruction oracle for the 83 and 84 Plus CPU; not wired to this guest yet |
| ticalc | SingleStepTests m68000 | missing | MIT | not run: no machine to compare against | 68000 instruction oracle for the 89, 92 Plus and Voyage 200; not wired to this guest yet |
| ticalc | KnightOS test programs | missing | MIT | not run: no build or machine | Open OS for the 83 Plus family that would drive the Z80 machine; not built yet |
| vb | relift VSU cases against the Mednafen oracle | partial | MIT | cargo test -p relift-vb --test run the_vsu_cases_lift_and_play leaves the cartridge; vsu-compare.py runs it in the Mednafen oracle and in relift | Run by hand: not a CI job. Whole-program differences come from where the CPU reaches each write (open, CPU and bus timing) |
| wasm | WebAssembly core testsuite | partial | Apache-2.0 | Convert selected wast files with wast2json, then run guests/wasm/guest/tests/spec.rs against the expected results. | Runs selected spec files manually, including arithmetic, conversions, calls and control flow. |
| wasm | WebAssembly fixed-width SIMD tests | partial | Apache-2.0 | Run guests/wasm/guest/tests/spec.rs on the simd_*.wast files with RELIFT_WASM_SIMD_COVERAGE=1. | Manual suite verifies lifted C execution; text-format validation is outside this runtime suite. |
| wasm | relift command tests | partial | MIT | cargo test -p relift --test e2e_wasm | Command I/O, threads and optional offscreen WebGPU; cross builds need separate toolchains. |
| wasm | relift reference-table tests | partial | MIT | cargo test -p relift-wasm --test externref --test ref_func | Lifted table.fill for function and external references, including bounds and zero-length behavior; ref.func stores a non-null function reference and calls the selected function through a table. |
| wasm | relift WASI TCP tests | partial | MIT | cargo test -p relift-wasm --test socket_args --test socket_roundtrip and make -C runtime test-wasi-sockets | Explicit TCP capabilities, scatter receive, peek, wait-all, EOF, and concurrent descriptor operations. Native loopback only. |
| wiiu | wut samples | missing | unclear (check per sample: mostly ISC/MIT, wut itself ZLIB-style) | Build each sample with wut and devkitPPC, run on a native Wii U to record the console log; compared against the lifted run once a CPU and coreinit layer exist. No harness yet. | Small programs: console output, threads, memory, GX2 triangle, vpad input, filesystem. First wiring target after a PowerPC CPU: hello and the thread samples. |
| wiiu | wut tests (libwhb and wut test apps) | missing | unclear | Same as above; console text output compared by lines. | Covers coreinit threading, mutex, message queue, event and alarm behavior. |
| wiiu | Wii U homebrew hello (guests/wiiu/formats fixture) | partial | unclear | cargo test -p relift-wiiu-formats parses, loads and checks the fixture RPX; nothing runs it. | Covers the RPX container and relocations only, no instruction runs. |
| wiiu | PowerPC instruction tests (Espresso) | missing | n/a | Run the same ELF on the oracle emulator and on lifted code, compare register dumps. | Needed before any commercial title: integer, FP, paired singles, atomics (lwarx/stwcx.), SPRs. |
| wince | llvm-readobj and gcab agreement | partial | Apache-2.0 WITH LLVM-exception; LGPL-2.1-or-later | guests/wince/formats/tests/formats/oracle.rs with RELIFT_WINCE_ORACLE=1; not in CI | fixtures are our own bytes |
| wince | llvm-rc and llvm-readobj resource agreement | partial | Apache-2.0 WITH LLVM-exception | guests/wince/formats/tests/formats/oracle.rs with RELIFT_WINCE_ORACLE=1; not in CI | fixtures are our own bytes |
| windows | relift Windows corpus | used | MIT | Native run of the same program (Windows 11 VM, guests/windows/guest/corpus/vm-run.sh) against the lifted run under Wine on Xvfb; CI: scripts/ci/windows-corpus.sh in two parts, each output must equal expected/<name>.out with no call through the safety net. | Covers SEH, C++ exceptions, threads and TLS, callbacks and a few system DLL loads. Nothing for fibers, delay loads, DLL notifications, VEH, hardware faults or direct syscalls. ARM64: the corpus builds for aarch64-windows-gnu (corpus/programs.sh), with <name>_a64.c in place of the six x64-only programs (jitfault, jitregions, jitrewrite, jitthreads, ownseh, vehorder); every ARM64 program lifts with no unlifted instruction. The six <name>_a64 outputs in expected/ are recorded from a native run on Windows 11 Professional ARM64 (build 26100) in qemu-system-aarch64; the lifted ARM64 programs do not run yet (no ARM64 runtime host), so the ARM64 side stays partial. |
| windows | Wine ntdll conformance tests (exception.c, unwind.c, thread.c, sync.c, virtual.c, rtl.c, info.c, file.c, threadpool.c) | missing | LGPL-2.1-or-later | Each test is a PE program that reports ok and failure counts and exits non-zero on failure, so it needs no console: build the test exe with zig for x86-64 Windows, run it natively in the Windows 11 VM as the reference, then lift it with relift and run the lifted image under Wine and in the VM; the two result lines must match, with the same todo and skip counts. Not wired: no job, no harness, and the tests are LGPL, so they run as separate programs and are never copied into the repository. | The best fit for the table: exception.c (SEH dispatch, VEH, unwinding, hardware faults, context contents; 574 KB) and unwind.c (RtlVirtualUnwind and unwind codes) test exactly what runtime.tsv lists. Many tests assume Wine's or the native ntdll's internals and fail natively on some builds; the reference run decides which cases count. Direct syscalls (generated.c, info.c) would stop on the missing syscall trap. |
| windows | Wine kernel32 conformance tests (loader.c, module.c, thread.c, fiber.c, sync.c, actctx.c, process.c) | missing | LGPL-2.1-or-later | Same as the ntdll tests: native run in the Windows 11 VM against the lifted run, compared by result line. Not wired. | loader.c covers DLL loading, DllMain and TLS callbacks, forwarders and the PE header checks; fiber.c covers fibers; thread.c and sync.c cover thread creation, APCs and TLS slots; actctx.c covers manifests. |
| windows | Wine kernelbase and ucrtbase tests (kernelbase.c, ucrtbase.c) | missing | LGPL-2.1-or-later | As above. Not wired. | Small; the C runtime's setjmp, longjmp and exception translation (_set_se_translator) tests touch the unwind path. |
| windows | ReactOS rostests (apitests for ntdll and kernel32) | missing | GPL-2.0-or-later | Would run as above, as separate programs against the native reference. Not wired. | Overlaps the Wine tests; a second opinion for loader and TLS behavior. Considered only if the Wine tests leave gaps. |
| ws | WSCPUTest | missing | unclear | not wired; final screen against ares | V30MZ instruction results and flags |
| ws | WSTimingTest | missing | unclear | not wired; final screen against ares | V30MZ instruction timing |
| ws | WSHWTest | missing | unclear | not wired; final screen against ares | interrupts, timers and I/O ports of the SoC |
| ws | ws-test-suite | missing | MIT | not wired | assorted CPU, interrupt, display and sound tests, mono and Color |
| ws | rtctest | missing | MIT | not wired | the Bandai 2003 mapper's S-3511A RTC |
| xbox | nxdk_pgraph_tests | missing | MIT | Build the XBE with nxdk, lift and run headless; each test saves a framebuffer image, compared with the hardware captures in abaire/nxdk_pgraph_tests_golden_results (CC0-1.0, HEAD f804e4725c55); abaire/nxdk-pgraph-test-runner (MIT) drives an emulator and survives crashes | NV2A PGRAPH: Kelvin methods for surfaces, textures and formats, combiners, fog, lighting, vertex arrays and inline data, clears, z/stencil, point/line/polygon modes; the first gpu.tsv suite |
| xbox | nxdk_vsh_tests | missing | Unlicense | Built with nxdk; results compared with abaire/nxdk_vsh_tests_golden_results (CC0-1.0, HEAD b14defa4b215) from a real Xbox | NV2A vertex shader (transform program) instructions and their precision |
| xbox | nxdk_low_level_nv2a_tests | missing | Unlicense | Built with nxdk; prints pass/fail of register-level checks, compared with the same program on a real Xbox | NV2A MMIO behavior below pbkit: PFIFO, PGRAPH and PMC registers and interrupts |
| xbox | nxdk_low_level_cpu_tests | missing | Unlicense | Built with nxdk; each test prints its results; compare them with the same program run on a real Xbox | Pentium III CPU and x87/SSE edge cases that differ between emulators and the console; for the x86 lifter rather than the devices |
| xbox | xbox_kernel_test_suite (Cxbx-Reloaded) | missing | GPL-3.0-only | Built with nxdk; writes a log of each kernel API test; run lifted and compare the log with one from a real Xbox (the suite's own expectations decide pass/fail) | kernel.tsv exports by ordinal: Ke, Mm, Nt, Ob, Rtl, Ex, Hal, Xc and the exported variables; read only, never copied (GPL) |
| xbox | xemu-test | missing | unclear | Python harness that boots test XBEs (test-xbe) in xemu, captures screenshots and compares them with reference images under failure filters; reuse its XBEs and references with relift's headless runner | Smoke tests of boot, video output and audio; no licence file in the repository |
| xbox | nxdk samples | missing | unclear | Build each sample with nxdk, run on a real Xbox to record debug output and frames, then lifted; compare text and frames | hello, mesh, triangle, SDL, sockets (NVNet), USB input, file I/O; the repository has no top-level licence file (files are under various licences) |
| xbox360 | xenia PPC instruction tests | missing | BSD-3-Clause | each .s file states input registers and expected output registers in #_ REGISTER_IN / REGISTER_OUT comments; assemble with a PowerPC toolchain, lift, run headless and compare the registers; xenia loads each binary at 0x82010000, runs to blr and checks REGISTER_OUT (its xenia-test app; a native PowerPC runner also exists in the same folder). Expected values are hand-written | Xenon PowerPC integer, floating point and VMX128 instructions; the CPU side only, no kernel or GPU |
| xbox360 | Xbox 360 kernel and GPU conformance | missing | unclear | no public suite | No public test set exists for xboxkrnl/xam exports or Xenos register behavior; xenia records GPU traces (xenia-gpu-trace-viewer) but publishes no trace corpus with expected output |
| xbox360 | libxenon homebrew samples | missing | unclear | bare-metal programs (no xboxkrnl); would need the device layer of devices.tsv and a console capture as the reference; no harness | Exercises SMC, UART, SATA, USB, audio DMA and Xenos registers directly; not what retail titles use, so low priority |
| xboxone | none known | missing |  | no public suite | no public known-answer tests for the Xbox One OS or GPU; the x86-64 side can use the generic x86-64 test material relift picks for PC guests |
<!-- /docgen:output -->

## Plan per guest

Which suite to wire next and how big the work is. Sizes follow [GAPS.md](../../GAPS.md): small is under about 300 changed lines, medium up to about 1,500, large more. The counts the plan rests on are generated below it.

| Guest | Wire next | How it runs headless, against what | Size |
|---|---|---|---|
| Switch | relift's own libnx test programs, committed with a CI job | Build against a pinned libnx, lift, run on the e2e harness; each program's own expected output is the reference | small (6 programs, 1 job) |
| Linux | LTP `testcases/kernel/syscalls` | Build each test static with the pinned zig for arm64, x86-64 and i386; run natively as the reference, then lifted; compare TPASS/TFAIL/TCONF lines and exit status | medium (harness), then per-syscall fixes |
| macOS | xnu `tests/` darwintests, a self-contained subset (mach time, ports, sem, fcntl, sysctl, vm, pipe) | A small header that supplies the darwintest macros; run natively on the Mac over ssh and lifted; compare exit status and the pass/fail lines | medium (shim, script, 30 to 60 tests) |
| Windows | Wine `dlls/ntdll/tests` `exception.c` and `unwind.c` | Built with zig as separate programs (never copied into the repository), run natively in the Windows VM as the reference, then lifted; compare ok/failure/todo/skip counts | medium (300 to 500 lines of script, split jobs) |
| GB/GBC | Mooneye emulator-only mapper ROMs, then Blargg `instr_timing` and `interrupt_time` | `--case` through `runtime/guests/gb/devtests/ci_corpus.py`, graded by each ROM's own pass protocol | small |
| SMS/GG/SG-1000 | VDPTEST and the VDP test ROM | Frame CRCs per frame against the oracle in `check/oracle/ares/sega`, like `e2e_sg` | small (blocked on discovery: still needs an exec trace) |
| GBA | jsmolka gba-tests (13 pinned ROMs) | New `scripts/ci/gba-corpus.sh` like `gb-corpus.sh`: import, build, `--headless --frames N --png`; the result screen hashed against a golden frame made once with the NBA oracle | small to medium |
| NDS | rockwrestler, then armwrestler | Fetched by hash into the CI work dir; a key script pages the result screens; the frame (VRAM bank A) is read and compared with the ROM's own pass state | small to medium |
| N64 | n64-systemtest's successor, nemu64-test (self-judging) | Build the ROM from the pinned commit, run `--headless`, read "Tests: N. Failed: F" from the screen or the ISViewer buffer | medium (build plus `scripts/ci/n64-corpus.sh`) |
| PS1 | ps1-tests (MIT), pinned, as a CI job | Lift each PS-EXE, run headless, compare TTY and VRAM with the suite's console captures; start with CPU, DMA and GPU tests that need no new device | medium |
| PS2 | ps2autotests, CPU tests first (`cpu/ee/alu`) | Lift each ELF, diff stdout with the `.expected` console output | large: needs R5900 loads, stores, branches, COP0/COP1, the EE map, kernel syscalls and the IOP first |
| PS3 | ps3autotests | Compare the `sys_tty_write` output with `.expected`; until a PPU lifter exists, the in-tree SPU tests are the only check | large: needs a PPU lifter and LV2 |
| GameCube/Wii | libogc console examples, then the FPU and paired-single hwtests | Build with devkitPPC, compare printed text with recorded console output | large: a PowerPC CPU crate, a DOL loader and a runtime for PI, DSP mailbox, DI |
| Wii U | wut hello and thread samples | Build with wut, compare the console log line by line | large: the PowerPC CPU, coreinit, the RPL loader |

The inputs of the plan, derived from the code: the entries that apply, how many each status has, the suites by status, and the table groups with the most missing entries.

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="plan" code=false -->
| Guest | Applicable | Implemented | Partial | Missing | Suites used / partial / not wired | Most missing (group: entries) |
|---|---:|---:|---:|---:|---|---|
| 3do | 54 | 49 | 3 | 2 | 0 / 0 / 0 | formats AIF header: 2 |
| 3ds | 2041 | 689 | 271 | 1081 | 0 / 0 / 9 | ipc fs:USER: 106, ipc http:C: 65, ipc APT (APT:U, APT:A and APT:S share this table): 61 |
| a2600 | 20 | 0 | 0 | 20 | 0 / 0 / 0 | formats Formats: 20 |
| a5200 | 6 | 0 | 0 | 6 | 0 / 0 / 0 | formats Formats: 6 |
| a7800 | 10 | 0 | 0 | 10 | 0 / 0 / 0 | formats Formats: 10 |
| a8 | 405 | 208 | 130 | 67 | 0 / 0 / 0 | mappers Computer cartridges: 64, formats ATX disks: 1, input Light pen: 1 |
| amiga | 27 | 20 | 2 | 5 | 0 / 0 / 0 | formats Floppy images: 2, formats Discs: 1, formats Executables: 1 |
| android | 252 | 171 | 74 | 7 | 0 / 2 / 0 | dex data items: 5, abis 32-bit: 2 |
| apple2 | 48 | 43 | 5 | 0 | 0 / 0 / 0 |  |
| atarist | 96 | 77 | 15 | 4 | 0 / 0 / 0 | ikbd Commands: 2, hardware Input: 1, hardware System software: 1 |
| bbc | 57 | 50 | 5 | 2 | 0 / 0 / 0 | registers Disc and tape: 1, registers SHEILA: 1 |
| c64 | 65 | 48 | 16 | 1 | 0 / 0 / 0 | formats Disk: 1 |
| cdi | 72 | 58 | 14 | 0 | 0 / 0 / 0 |  |
| channelf | 6 | 6 | 0 | 0 | 0 / 0 / 0 |  |
| dreamcast | 1836 | 65 | 11 | 1760 | 0 / 0 / 4 | registers aica.channel: 1152, registers holly.sb.g2: 50, registers aica.common: 25 |
| enterprise | 51 | 32 | 14 | 5 | 0 / 0 / 0 | modes System software: 2, formats EXDOS disks: 1, formats Tape: 1 |
| esp32 | 52 | 49 | 1 | 2 | 0 / 0 / 0 | formats App description: 2 |
| flash | 357 | 39 | 128 | 190 | 0 / 0 / 0 | avm1 Arithmetic, strings and comparison: 40, avm1 Objects and variables: 29, avm1 Timeline and player: 20 |
| fmtowns | 76 | 18 | 0 | 58 | 0 / 0 / 0 | modes Graphics: 14, modes Hardware: 13, modes CPU: 11 |
| gb | 446 | 259 | 91 | 96 | 7 / 14 / 8 | modes serial: 27, modes boot: 14, modes ppu: 14 |
| gba | 253 | 199 | 18 | 36 | 1 / 5 / 3 | modes BIOS: 13, registers Cartridge: 9, modes Cartridge: 7 |
| gc | 792 | 485 | 0 | 307 | 0 / 0 / 6 | registers Hollywood (Wii only): 123, registers IOS resources (Wii only): 28, registers MI memory interface: 23 |
| genesis | 551 | 492 | 28 | 31 | 0 / 0 / 6 | modes Hardware issues: 10, modes Kabuto hardware notes: 8, modes Cartridge slot: 7 |
| intv | 22 | 21 | 1 | 0 | 0 / 0 / 0 |  |
| ios | 2 | 2 | 0 | 0 | 0 / 0 / 0 |  |
| jaguar | 6 | 0 | 0 | 6 | 0 / 0 / 0 | formats Formats: 6 |
| java | 427 | 229 | 0 | 198 | 0 / 1 / 0 | api java.lang: 42, api javax.microedition.lcdui: 27, api javax.microedition.io: 19 |
| linux | 4490 | 1999 | 1634 | 857 | 1 / 0 / 4 | syscalls-ppc32 process: 43, syscalls-riscv64 process: 37, syscalls-riscv32 process: 34 |
| lynx | 4 | 0 | 0 | 4 | 0 / 0 / 0 | formats Formats: 4 |
| mac68k | 23 | 22 | 1 | 0 | 0 / 0 / 0 |  |
| macos | 760 | 316 | 239 | 205 | 0 / 1 / 3 | bsd-syscalls AUE_NULL: 60, bsd-syscalls AUE_NEXUS: 7, bsd-syscalls AUE_CHANNEL: 5 |
| macppc | 25 | 23 | 2 | 0 | 0 / 1 / 0 |  |
| n64 | 490 | 415 | 68 | 7 | 1 / 5 / 6 | modes VR4300 exception: 2, registers Joybus command: 2, modes VR4300 quirks: 1 |
| nds | 1233 | 973 | 185 | 75 | 3 / 1 / 7 | dsi aes: 10, registers dsi: 10, dsi dsiware: 8 |
| neogeo | 310 | 295 | 1 | 14 | 0 / 1 / 1 | formats File types: 11, formats Disc structure: 2, formats IPL file: 1 |
| nes | 733 | 0 | 0 | 733 | 1 / 0 / 12 | mappers plane 1: bootleg boards (not MMC3): 70, mappers plane 0: bootleg boards (not MMC3): 41, modes Input and I/O devices: 39 |
| ngp | 74 | 64 | 0 | 10 | 0 / 0 / 1 | sound Z80 map: 5, sound TLCS-900H I/O: 3, formats Header: 1 |
| odyssey2 | 6 | 6 | 0 | 0 | 0 / 0 / 0 |  |
| orbis | 1543 | 333 | 307 | 903 | 0 / 0 / 3 | syscalls freebsd: 265, syscalls sony: 142, gpu-isa ds: 139 |
| palm | 1292 | 150 | 21 | 1121 | 0 / 0 / 0 | traps Win: 105, traps Sys: 101, traps Dm: 75 |
| pc98 | 230 | 124 | 3 | 103 | 0 / 0 / 0 | hardware FM sound board: 14, hardware Floppy controller: 14, hardware GDC text: 9 |
| pce | 42 | 30 | 7 | 5 | 0 / 0 / 0 | formats Formats: 5 |
| pcfx | 16 | 16 | 0 | 0 | 0 / 0 / 0 |  |
| pokemini | 228 | 160 | 60 | 8 | 0 / 0 / 0 | io Unknown registers: 8 |
| ps1 | 815 | 630 | 102 | 83 | 3 / 3 / 2 | modes BIOS A0 functions: 24, modes BIOS C0 functions: 19, modes BIOS B0 functions: 15 |
| ps2 | 638 | 99 | 60 | 479 | 1 / 0 / 3 | modes gs.general: 54, modes ee.kernel.syscalls: 38, modes iop.modules.boot: 28 |
| ps3 | 870 | 111 | 31 | 728 | 3 / 0 / 3 | modules ppu.libraries: 128, syscalls dbg: 64, syscalls fs: 42 |
| ps5 | 7842 | 587 | 1050 | 6205 | 0 / 0 / 1 | exports libkernel: 1315, exports libSceUserService: 637, exports libSceNpManager: 525 |
| psp | 299 | 30 | 12 | 257 | 0 / 0 / 1 | imports ThreadManForUser: 125, imports IoFileMgrForUser: 35, imports UtilsForUser: 26 |
| ql | 249 | 23 | 3 | 223 | 0 / 0 / 0 | system Trap #3 I/O: 68, system Vectored utilities: 62, system Trap #1 manager: 36 |
| samcoupe | 46 | 23 | 12 | 11 | 0 / 0 / 0 | formats Files: 2, formats Tape: 2, modes Hardware: 2 |
| saturn | 1216 | 0 | 0 | 1216 | 0 / 0 / 5 | registers VDP2: 142, modes CD block commands: 48, registers SMPC: 48 |
| segacd | 435 | 236 | 9 | 190 | 0 / 0 / 3 | bios Community Main CPU utilities: 49, bios CD-BIOS selectors: 42, bios Sub CPU vector stubs: 32 |
| sms | 269 | 212 | 14 | 43 | 4 / 5 / 5 | registers SG-1000 ports: 8, modes VDP modes: 6, modes VDP register bits: 4 |
| snes | 740 | 6 | 0 | 734 | 0 / 0 / 7 | coprocessors sa1.write: 69, registers ppu.write: 52, coprocessors spc7110.io: 44 |
| supervision | 58 | 53 | 5 | 0 | 0 / 0 / 0 |  |
| switch | 2804 | 957 | 193 | 1654 | 2 / 2 / 3 | ipc set:sys: 150, ipc fsp-srv: 134, ipc pctl IParentalControlService: 129 |
| symbian | 118 | 107 | 11 | 0 | 0 / 2 / 1 |  |
| ticalc | 182 | 142 | 0 | 40 | 0 / 0 / 4 | ports USB: 33, ce-registers System: 3, ports System: 3 |
| trs80 | 98 | 68 | 22 | 8 | 0 / 0 / 0 | registers Serial: 4, modes Interrupts: 1, registers Cassette: 1 |
| vb | 120 | 93 | 21 | 6 | 0 / 1 / 0 | hardware Link port: 5, hardware Game pad: 1 |
| vectrex | 7 | 7 | 0 | 0 | 0 / 0 / 0 |  |
| vita | 7020 | 94 | 0 | 6926 | 0 / 0 / 0 | imports SceLibstdcxx: 521, imports SceLibc: 352, imports SceLibMonoBridge: 293 |
| wasm | 60 | 60 | 0 | 0 | 0 / 5 / 0 |  |
| wiiu | 2927 | 285 | 16 | 2626 | 0 / 1 / 3 | exports coreinit: 1117, exports gx2: 318, exports sndcore2: 269 |
| win16 | 1868 | 97 | 4 | 1767 | 0 / 0 / 0 | user Windows: 202, kernel Misc: 107, kernel Tasks and modules: 96 |
| wince | 69 | 68 | 0 | 1 | 0 / 2 / 0 | resources Resource types: 1 |
| windows | 588 | 532 | 37 | 19 | 1 / 0 / 4 | runtime Exceptions: 9, runtime Loader: 8, runtime Threads and the TEB: 2 |
| ws | 62 | 51 | 6 | 5 | 0 / 0 / 5 | io Keypad and serial: 2, io DMA: 1, io Internal EEPROM: 1 |
| x68k | 19 | 19 | 0 | 0 | 0 / 0 / 0 |  |
| xbox | 1239 | 196 | 25 | 1018 | 0 / 0 / 7 | gpu nv2a.pgraph: 139, gpu kelvin.state: 52, devices apu.vp.pio: 47 |
| xbox360 | 5389 | 1 | 0 | 5388 | 0 / 0 / 3 | gpu shader.float_constants: 2048, xam Xui: 204, gpu shader.fetch_constants: 192 |
| xboxone | 1006 | 0 | 0 | 1006 | 0 / 0 / 1 | isa gcn.vopc: 196, isa gcn.vop3: 163, isa gcn.ds: 140 |
| zx | 120 | 104 | 16 | 0 | 0 / 0 / 0 |  |
<!-- /docgen:output -->

## Per guest

### GameCube and Wii

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest gc" code=false -->
#### gc `modes`

GameCube and Wii: GX, TEV, textures, VI, DSP, DI, EXI, SI and Gekko modes. Source: YAGCD (https://www.gc-forever.com/yagcd/), libogc gx.h (https://github.com/devkitPro/libogc), WiiBrew (https://wiibrew.org), retrieved 2026-12-06. Scope: In: GX command opcodes, CP, XF and BP register sets at register or contiguous-range granularity, TEV as a group, one row per texture format, EFB copy, VI modes, DSP microcode classes, DI commands, EXI and SI devices, Paired Singles and CPU modes, program formats. relift has no PowerPC CPU on main, so all rows are missing.

Status read from: 44 `coverage:` marks.

325 entries: 255 implemented, 0 partial, 70 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Audio interface | 5 | 4 | 0 | 1 | 0 |
| BP registers | 73 | 58 | 0 | 15 | 0 |
| CP registers (via LOAD_CP_REG) | 19 | 17 | 0 | 2 | 0 |
| DI commands | 13 | 11 | 0 | 2 | 0 |
| DSP microcode | 11 | 5 | 0 | 6 | 0 |
| EFB | 6 | 6 | 0 | 0 | 0 |
| EXI devices | 27 | 12 | 0 | 15 | 0 |
| GX command stream | 18 | 18 | 0 | 0 | 0 |
| GX vertex attributes | 22 | 22 | 0 | 0 | 0 |
| Gekko Paired Singles and CPU | 16 | 14 | 0 | 2 | 0 |
| Pixel engine | 9 | 8 | 0 | 1 | 0 |
| Program formats | 6 | 3 | 0 | 3 | 0 |
| SI devices | 15 | 7 | 0 | 8 | 0 |
| TEV | 10 | 10 | 0 | 0 | 0 |
| Texture formats | 20 | 18 | 0 | 2 | 0 |
| VI modes | 12 | 5 | 0 | 7 | 0 |
| XF functions | 3 | 3 | 0 | 0 | 0 |
| XF memory | 4 | 4 | 0 | 0 | 0 |
| XF registers | 36 | 30 | 0 | 6 | 0 |

#### gc `registers`

GameCube and Wii: hardware registers, memory map, Gekko SPRs, Hollywood and IOS. Source: YAGCD chapter 5 (https://www.gc-forever.com/yagcd/chap5.html), libogc headers (https://github.com/devkitPro/libogc, gc/ogc), WiiBrew Hollywood Registers and IOS pages (https://wiibrew.org), retrieved 2026-12-06. Scope: In: every hardware register block at register granularity (CP, PE, VI, PI, MI, DSP and ARAM and audio DMA, DI, SI, EXI, AI), the memory map regions, Gekko SPRs, the Hollywood register list (Wii), the IOS device resources and IPC commands. Out: the video encoder and DVD firmware internals. relift has no PowerPC CPU on main, so all rows are missing.

Status read from: 18 `coverage:` marks.

467 entries: 230 implemented, 0 partial, 237 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| AI audio DMA | 4 | 4 | 0 | 0 | 0 |
| AI audio interface | 4 | 4 | 0 | 0 | 0 |
| ARAM interface | 9 | 9 | 0 | 0 | 0 |
| CP command processor | 42 | 20 | 0 | 22 | 0 |
| DI disc interface | 10 | 9 | 0 | 1 | 0 |
| DSP interface | 5 | 5 | 0 | 0 | 0 |
| EXI external interface | 15 | 15 | 0 | 0 | 0 |
| Gekko SPR/HID/GQR | 91 | 80 | 0 | 11 | 0 |
| Gekko memory map | 7 | 6 | 0 | 1 | 0 |
| Hollywood (Wii only) | 136 | 13 | 0 | 123 | 0 |
| IOS resources (Wii only) | 36 | 8 | 0 | 28 | 0 |
| IPC commands (Wii only) | 8 | 8 | 0 | 0 | 0 |
| MI memory interface | 23 | 0 | 0 | 23 | 0 |
| PE pixel engine | 15 | 15 | 0 | 0 | 0 |
| PI processor interface | 10 | 5 | 0 | 5 | 0 |
| SI serial interface | 17 | 17 | 0 | 0 | 0 |
| VI video interface | 35 | 12 | 0 | 23 | 0 |
<!-- /docgen:output -->

### Game Boy and Game Boy Color

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest gb" code=false -->
#### gb `header`

Game Boy cartridge header, 0100h-014Fh. Source: Pan Docs, The Cartridge Header, https://gbdev.io/pandocs/The_Cartridge_Header.html, the page as served on 2026-12-23. Scope: In: each field of the header at 0100h-014Fh. Out: the mapper registers and save RAM, which the registers table lists

Status read from: 2 `coverage:` marks.

15 entries: 15 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| header | 15 | 15 | 0 | 0 | 0 |

#### gb `modes`

Game Boy and Game Boy Color modes and behaviors: PPU, DMA, speed, STOP and HALT, timer, serial, APU, interrupts, boot, models, SGB commands and mapper types. Source: Pan Docs, https://gbdev.io/pandocs/ , markdown source of github.com/gbdev/pandocs at commit ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b (committed 2026-12-06T22:20:28Z, retrieved 2026-12-07); pages: https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Accessing_VRAM_and_OAM.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Audio.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Audio_Registers.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Audio_details.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/CGB_Registers.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/CPU_Registers_and_Flags.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Four_Player_Adapter.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Gameboy_Camera.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Gameboy_Printer.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Graphics.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/HuC1.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/HuC3.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/IR.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Interrupt_Sources.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Interrupts.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Joypad_Input.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/LCDC.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/M161.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC1.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC2.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC3.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC5.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC6.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC7.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBCs.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MMM01.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Memory_Map.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/OAM.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/OAM_Corruption_Bug.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/OAM_DMA_Transfer.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Palettes.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Power_Up_Sequence.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Reducing_Power_Consumption.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Rendering.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Color_Palettes.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Command_Multiplayer.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Command_Packet.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Command_Summary.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Command_Undocumented.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Functions.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_Unlocking.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/SGB_VRAM_Transfer.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/STAT.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Scrolling.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Serial_Data_Transfer_(Link_Cable).md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Shark_Cheats.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Tile_Data.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Tile_Maps.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Timer_Obscure_Behaviour.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Timer_and_Divider_Registers.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/VDMA.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Window.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/halt.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/nombc.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/othermbc.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/pixel_fifo.md. Scope: one row per level 1-3 heading of the listed pages (the page title is the overview row), plus the PPU mode table rows (Rendering) and the SGB command table rows (SGB_Command_Summary). Left out: level 4+ headings and prose that has no heading; headings that are one register (FFxx, rows of registers.tsv) except FF4D speed switch; OAM byte headings; pages that are reference listings, not behavior (CPU_Instruction_Set, CPU_Comparison_with_Z80, External_Connectors, The_Cartridge_Header, Specifications, History, Authors, About, GBC_Approval_Process, Hardware_Reg_List, Tools, Developer pages), the SGB per-command pages (each command is a row of the command table), and Gekkio's Game Boy: Complete Technical Reference (gbctr, PDF only, not fetched). Mapper rows are the MBC page titles plus MBC30 and MBC1M sections and the Other_MBCs sections

Status read from: 106 `coverage:` marks.

308 entries: 116 implemented, 58 partial, 89 missing, 45 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| apu | 27 | 11 | 9 | 2 | 5 |
| boot | 18 | 0 | 2 | 14 | 2 |
| cartridge | 2 | 0 | 1 | 1 | 0 |
| cgb | 14 | 6 | 2 | 2 | 4 |
| cpu | 14 | 10 | 0 | 2 | 2 |
| dma | 10 | 1 | 6 | 2 | 1 |
| input | 2 | 1 | 0 | 1 | 0 |
| interrupts | 13 | 10 | 1 | 0 | 2 |
| mapper | 25 | 10 | 10 | 1 | 4 |
| memory map | 8 | 3 | 1 | 2 | 2 |
| ppu | 79 | 36 | 15 | 14 | 14 |
| serial | 30 | 1 | 1 | 27 | 1 |
| sgb | 35 | 10 | 8 | 10 | 7 |
| sgb commands | 26 | 16 | 2 | 8 | 0 |
| timer | 5 | 1 | 0 | 3 | 1 |

#### gb `registers`

Game Boy and Game Boy Color I/O registers, address map regions and cartridge mapper registers. Source: Pan Docs, https://gbdev.io/pandocs/ , markdown source of github.com/gbdev/pandocs at commit ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b (committed 2026-12-06T22:20:28Z, retrieved 2026-12-07); pages: https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/CGB_Registers.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Gameboy_Camera.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Hardware_Reg_List.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/HuC1.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/HuC3.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/M161.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC1.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC2.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC3.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC5.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC6.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MBC7.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/MMM01.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Memory_Map.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/nombc.md, https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/othermbc.md. Scope: every address listed in Hardware_Reg_List (Wave RAM FF30-FF3F one row per byte), the FF72-FF75 undocumented CGB range of Memory_Map, the Memory_Map regions (FF00 and FFFF are the I/O and IE rows), the unlisted 0xFF00-0xFF7F addresses that Memory_Map says read $FF (rows named unlisted), and per mapper the heading-level register ranges and A000-BFFF RAM windows of the MBC1, MBC2, MBC3, MBC5, MBC6, MBC7, MMM01, M161, HuC1, HuC3 and Camera pages, the EMS register list and the Wisdom Tree latch of Other_MBCs, ROM only (nombc) and MBC1M (MBC1 page). Left out: TAMA5 and MBC30 registers (Pan Docs has no register section: TAMA5 is absent, MBC30 is stated as identical to MBC3), bit-level subheadings below the register headings, ROM-area read-only memory headings of the mapper pages, cartridge header fields (The_Cartridge_Header), Bung and other mappers Pan Docs only names. SGB packets are rows of modes.tsv

Status read from: 121 `coverage:` marks.

217 entries: 128 implemented, 33 partial, 7 missing, 49 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Audio | 21 | 15 | 6 | 0 | 0 |
| BG / OBJ palettes>) | 4 | 0 | 4 | 0 | 0 |
| Boot ROM mapping control | 1 | 1 | 0 | 0 | 0 |
| EMS | 3 | 3 | 0 | 0 | 0 |
| HuC1 | 5 | 5 | 0 | 0 | 0 |
| HuC3 | 9 | 8 | 1 | 0 | 0 |
| IR port: Infrared communications port>) | 1 | 1 | 0 | 0 | 0 |
| Interrupts | 4 | 3 | 1 | 0 | 0 |
| Joypad input | 1 | 1 | 0 | 0 | 0 |
| LCD control, status, scrolling>), window, and DMG palettes | 11 | 7 | 4 | 0 | 0 |
| M161 | 1 | 1 | 0 | 0 | 0 |
| MBC1 | 5 | 5 | 0 | 0 | 0 |
| MBC1M | 2 | 2 | 0 | 0 | 0 |
| MBC2 | 4 | 3 | 1 | 0 | 0 |
| MBC3 | 6 | 4 | 2 | 0 | 0 |
| MBC5 | 5 | 5 | 0 | 0 | 0 |
| MBC6 | 11 | 11 | 0 | 0 | 0 |
| MBC7 | 11 | 5 | 4 | 2 | 0 |
| MMM01 | 5 | 5 | 0 | 0 | 0 |
| No MBC | 1 | 1 | 0 | 0 | 0 |
| OAM DMA transfer | 1 | 0 | 1 | 0 | 0 |
| Object priority mode: Object priority mode>) | 1 | 0 | 1 | 0 | 0 |
| Pocket Camera | 9 | 3 | 1 | 5 | 0 |
| SYS: CPU mode select>) and SPD: Prepare speed switch>) | 2 | 0 | 2 | 0 | 0 |
| Serial transfer>) | 2 | 1 | 1 | 0 | 0 |
| Timer and divider | 4 | 4 | 0 | 0 | 0 |
| Undocumented registers | 4 | 4 | 0 | 0 | 0 |
| VRAM DMA | 5 | 3 | 2 | 0 | 0 |
| VRAM bank select: VRAM bank>) | 1 | 1 | 0 | 0 | 0 |
| WRAM bank select: WRAM bank>) | 1 | 1 | 0 | 0 | 0 |
| Wave pattern | 16 | 16 | 0 | 0 | 0 |
| Wisdom Tree | 1 | 0 | 1 | 0 | 0 |
| memory map | 10 | 9 | 1 | 0 | 0 |
| unlisted | 49 | 0 | 0 | 0 | 49 |
<!-- /docgen:output -->

### Game Boy Advance

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest gba" code=false -->
#### gba `modes`

Game Boy Advance modes, functions and save types. Source: GBATEK, https://problemkaputt.de/gbatek.htm, retrieved 2026-12-07. Scope: BG modes and sprite modes, windows, blending, mosaic, DMA timing, timers, sound channels, serial modes, BIOS functions 0x00-0x2A (the BIOS is high-level in relift), backup chips and cartridge devices. Bit-level register fields stay in registers.tsv

Status read from: 94 `coverage:` marks.

140 entries: 104 implemented, 6 partial, 27 missing, 3 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| BIOS | 44 | 30 | 1 | 13 | 0 |
| Backup | 13 | 12 | 0 | 1 | 0 |
| Cartridge | 8 | 1 | 0 | 7 | 0 |
| DMA | 12 | 11 | 1 | 0 | 0 |
| LCD | 34 | 30 | 1 | 0 | 3 |
| Serial | 8 | 0 | 2 | 6 | 0 |
| Sound | 8 | 8 | 0 | 0 | 0 |
| System | 8 | 7 | 1 | 0 | 0 |
| Timer | 5 | 5 | 0 | 0 | 0 |

#### gba `registers`

Game Boy Advance I/O registers and cartridge-mapped registers. Source: GBATEK GBA I/O Map and Game Pak sections, https://problemkaputt.de/gbatek.htm, retrieved 2026-12-07. Scope: Every I/O register from 0x04000000 up (LCD, sound, DMA, timers, serial, keypad, system), the cartridge bus entries (ROM, EEPROM, SRAM, Flash commands), the GPIO port and the tilt sensor registers. Unused addresses the spec lists get an n/a row. Memory areas (RAM, PRAM, VRAM, OAM) are not registers and are left out; their behavior is in modes.tsv

Status read from: 50 `coverage:` marks.

139 entries: 95 implemented, 12 partial, 9 missing, 23 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Cartridge | 16 | 7 | 0 | 9 | 0 |
| DMA | 16 | 16 | 0 | 0 | 0 |
| Keypad | 2 | 2 | 0 | 0 | 0 |
| LCD | 38 | 37 | 1 | 0 | 0 |
| Serial | 12 | 0 | 11 | 0 | 1 |
| Sound | 17 | 17 | 0 | 0 | 0 |
| System | 10 | 8 | 0 | 0 | 2 |
| Timer | 8 | 8 | 0 | 0 | 0 |
| Unused | 20 | 0 | 0 | 0 | 20 |
<!-- /docgen:output -->

### Linux

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest linux" code=false -->
#### linux `isa-mips32r2`

MIPS32 Release 2 user-mode instructions (what the MIPS o32 Linux guest lifts), by the manual's instruction tables. Source: MIPS Architecture For Programmers Volume II-A: The MIPS32 Instruction Set, MD00086 revision 5.04 (2013-12-11), section 3.2 tables 3.1 to 3.17, https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00086-2B-MIPS32BIS-AFP-05.04.pdf, sha256 9a5038e58ef695253bc3eddf971e9db2f89f348c70b5ad9eaf28377c40e81c92. Scope: Every mnemonic of the CPU and FPU tables (3.1 to 3.17) that Release 2 user code can run, the 64-bit FPU (FR=1) and paired-single forms included; a .fmt mnemonic stands for each of its formats. Left out: the Release 3.03 EVA forms, the Release 2.6 PAUSE, JALX (microMIPS and MIPS16e only), the coprocessor 2 tables (no COP2 on a Linux user CPU), the privileged and EJTAG tables (the kernel's). Status is read from relift's code: a mark in the CPU profile that lifts the mnemonic.

Status read from: 3 `coverage:` marks.

169 entries: 60 implemented, 58 partial, 51 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CPU Arithmetic Instructions | 23 | 14 | 5 | 4 | 0 |
| CPU Branch and Jump Instructions | 16 | 0 | 12 | 4 | 0 |
| CPU Insert/Extract Instructions | 3 | 3 | 0 | 0 | 0 |
| CPU Instruction Control Instructions | 3 | 0 | 0 | 3 | 0 |
| CPU Load, Store, and Memory Control Instructions | 17 | 12 | 3 | 2 | 0 |
| CPU Logical Instructions | 8 | 8 | 0 | 0 | 0 |
| CPU Move Instructions | 9 | 6 | 3 | 0 | 0 |
| CPU Shift Instructions | 8 | 8 | 0 | 0 | 0 |
| CPU Trap Instructions | 14 | 1 | 12 | 1 | 0 |
| FPU Arithmetic Instructions | 13 | 0 | 6 | 7 | 0 |
| FPU Branch Instructions | 2 | 0 | 2 | 0 | 0 |
| FPU Compare Instructions | 1 | 0 | 1 | 0 | 0 |
| FPU Convert Instructions | 20 | 0 | 5 | 15 | 0 |
| FPU Load, Store, and Memory Control Instructions | 11 | 0 | 0 | 11 | 0 |
| FPU Move Instructions | 11 | 0 | 7 | 4 | 0 |
| Obsolete CPU Branch Instructions | 8 | 8 | 0 | 0 | 0 |
| Obsolete FPU Branch Instructions | 2 | 0 | 2 | 0 | 0 |

#### linux `isa-mips64r2`

MIPS64 Release 2 user-mode instructions (what the MIPS n32 and n64 Linux guests lift), by the manual's instruction tables. Source: MIPS Architecture For Programmers Volume II-A: The MIPS64 Instruction Set, MD00087 revision 5.04 (2013-12-11), section 3.2 tables 3.1 to 3.17, https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00087-2B-MIPS64BIS-AFP-05.04.pdf, sha256 a20b00c06530e9f03e045963ddd304d0e850d0be33882061ae55b7d77eb8e3c3. Scope: Every mnemonic of the CPU and FPU tables (3.1 to 3.17) that Release 2 user code can run, the 64-bit FPU (FR=1) and paired-single forms included; a .fmt mnemonic stands for each of its formats. Left out: the Release 3.03 EVA forms, the Release 2.6 PAUSE, JALX (microMIPS and MIPS16e only), the coprocessor 2 tables (no COP2 on a Linux user CPU), the privileged and EJTAG tables (the kernel's). Status is read from relift's code: a mark in the CPU profile that lifts the mnemonic.

Status read from: 12 `coverage:` marks.

212 entries: 51 implemented, 51 partial, 110 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CPU Arithmetic Instructions | 35 | 10 | 6 | 19 | 0 |
| CPU Branch and Jump Instructions | 16 | 0 | 10 | 6 | 0 |
| CPU Insert/Extract Instructions | 11 | 0 | 0 | 11 | 0 |
| CPU Instruction Control Instructions | 3 | 0 | 0 | 3 | 0 |
| CPU Load, Store, and Memory Control Instructions | 26 | 11 | 8 | 7 | 0 |
| CPU Logical Instructions | 8 | 8 | 0 | 0 | 0 |
| CPU Move Instructions | 9 | 2 | 3 | 4 | 0 |
| CPU Shift Instructions | 20 | 20 | 0 | 0 | 0 |
| CPU Trap Instructions | 14 | 0 | 1 | 13 | 0 |
| FPU Arithmetic Instructions | 13 | 0 | 6 | 7 | 0 |
| FPU Branch Instructions | 2 | 0 | 2 | 0 | 0 |
| FPU Compare Instructions | 1 | 0 | 1 | 0 | 0 |
| FPU Convert Instructions | 20 | 0 | 5 | 15 | 0 |
| FPU Load, Store, and Memory Control Instructions | 11 | 0 | 0 | 11 | 0 |
| FPU Move Instructions | 13 | 0 | 7 | 6 | 0 |
| Obsolete CPU Branch Instructions | 8 | 0 | 0 | 8 | 0 |
| Obsolete FPU Branch Instructions | 2 | 0 | 2 | 0 | 0 |

#### linux `isa-rv32gc`

RV32GC instructions (RV32IMAFDC with Zicsr and Zifencei), what the riscv32 Linux guest lifts. Source: riscv/riscv-opcodes (BSD-3-Clause), https://github.com/riscv/riscv-opcodes/tree/a97ddb2afb310d34f681ef0e41845a4130b5decb/extensions, commit a97ddb2afb310d34f681ef0e41845a4130b5decb, the files rv_i, rv32_i, rv_m, rv_a, rv_f, rv_d, rv_c, rv32_c, rv32_c_f, rv_c_d, rv_zicsr, rv_zifencei. Scope: Every instruction (not pseudo-instruction; the RV32 shifts by immediate, which the source lists as the RV64 encodings with a 5-bit shift, are counted) of the extensions G and C give an RV32 user program. Left out: the privileged instructions (MRET, SRET, WFI, SFENCE.VMA: the kernel's), and extensions past GC (B, V, Zfa, Zicond and the rest), which a program built for rv32gc does not use. Status is read from relift's code: a mark in cpus/riscv for each instruction it lifts.

Status read from: 6 `coverage:` marks.

153 entries: 55 implemented, 0 partial, 98 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| A | 11 | 0 | 0 | 11 | 0 |
| C | 27 | 0 | 0 | 27 | 0 |
| C with D | 4 | 0 | 0 | 4 | 0 |
| C with F | 4 | 0 | 0 | 4 | 0 |
| D | 26 | 0 | 0 | 26 | 0 |
| F | 26 | 0 | 0 | 26 | 0 |
| I base | 40 | 40 | 0 | 0 | 0 |
| M | 8 | 8 | 0 | 0 | 0 |
| Zicsr | 6 | 6 | 0 | 0 | 0 |
| Zifencei | 1 | 1 | 0 | 0 | 0 |

#### linux `isa-rv64gc`

RV64GC instructions (RV64IMAFDC with Zicsr and Zifencei), what the riscv64 Linux guest lifts. Source: riscv/riscv-opcodes (BSD-3-Clause), https://github.com/riscv/riscv-opcodes/tree/a97ddb2afb310d34f681ef0e41845a4130b5decb/extensions, commit a97ddb2afb310d34f681ef0e41845a4130b5decb, the files rv_i, rv64_i, rv_m, rv64_m, rv_a, rv64_a, rv_f, rv64_f, rv_d, rv64_d, rv_c, rv64_c, rv_c_d, rv_zicsr, rv_zifencei. Scope: Every instruction (not pseudo-instruction) of the extensions G and C give an RV64 user program. Left out: the privileged instructions (MRET, SRET, WFI, SFENCE.VMA: the kernel's), and extensions past GC (B, V, Zfa, Zicond and the rest), which a program built for rv64gc does not use. Status is read from relift's code: a mark in cpus/riscv for each instruction it lifts.

Status read from: 6 `coverage:` marks.

193 entries: 72 implemented, 0 partial, 121 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| A | 22 | 0 | 0 | 22 | 0 |
| C | 33 | 0 | 0 | 33 | 0 |
| C with D | 4 | 0 | 0 | 4 | 0 |
| D | 32 | 0 | 0 | 32 | 0 |
| F | 30 | 0 | 0 | 30 | 0 |
| I base | 52 | 52 | 0 | 0 | 0 |
| M | 13 | 13 | 0 | 0 | 0 |
| Zicsr | 6 | 6 | 0 | 0 | 0 |
| Zifencei | 1 | 1 | 0 | 0 | 0 |

#### linux `syscalls-arm`

Linux system calls of the 32-bit Arm EABI (armel and armhf). Source: Linux kernel arch/arm/tools/syscall.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/arm/tools/syscall.tbl (abis common and eabi), and the private calls of arch/arm/include/uapi/asm/unistd.h (https://github.com/torvalds/linux/blob/v6.18/arch/arm/include/uapi/asm/unistd.h), tag v6.18. Scope: Every number the table gives the EABI, plus the Arm private calls (0xf0001 to 0xf0006: breakpoint, cacheflush, usr26, usr32, set_tls, get_tls) and the kernel user helpers of arch/arm/kernel/entry-armv.S (__kuser_cmpxchg64, __kuser_memory_barrier, __kuser_cmpxchg, __kuser_get_tls and the helper version word, by their fixed address). The OABI-only entries are left out: relift runs EABI programs only. Status is read from the EABI map in runtime/guests/linux/arch_arm.c and the shared handlers behind it. Numbers the kernel marks as not implemented are n/a.

Status read from: the dispatch table in `runtime/guests/linux/arch_arm.c`; 1 `coverage:` marks.

433 entries: 343 implemented, 83 partial, 2 missing, 5 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 182 | 144 | 35 | 0 | 3 |
| ipc | 21 | 21 | 0 | 0 | 0 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 31 | 30 | 1 | 0 | 0 |
| net | 21 | 0 | 21 | 0 | 0 |
| process | 122 | 100 | 18 | 2 | 2 |
| signals | 21 | 21 | 0 | 0 | 0 |
| time | 32 | 27 | 5 | 0 | 0 |

#### linux `syscalls-arm64`

Linux system calls of the arm64 ABI (the generic table). Source: Linux kernel scripts/syscall.tbl, https://github.com/torvalds/linux/blob/v6.18/scripts/syscall.tbl (abis common, 64, renameat, rlimit and memfd_secret, as arch/arm64/kernel/Makefile.syscalls selects them), tag v6.18. Scope: Every number the generic table gives the arm64 native ABI. The 32-bit compat entries (abis 32, time32, stat64) are left out: relift does not run AArch32 programs. Status is read from the handler tables in runtime/guests/linux (the arm64 numbers are the neutral ids every architecture maps to). The ni_syscall numbers are n/a.

Status read from: the dispatch table in `runtime/guests/linux/event.c`, the dispatch table in `runtime/guests/linux/fs.c`, the dispatch table in `runtime/guests/linux/fsx.c`, the dispatch table in `runtime/guests/linux/net.c`, the dispatch table in `runtime/guests/linux/proc.c`, the dispatch table in `runtime/guests/linux/process.c`, the dispatch table in `runtime/guests/linux/signal.c`, the dispatch table in `runtime/guests/linux/start.c`, the dispatch table in `runtime/guests/linux/sys_clone.c`, the dispatch table in `runtime/guests/linux/sys_cred.c`, the dispatch table in `runtime/guests/linux/sys_ipc.c`, the dispatch table in `runtime/guests/linux/sys_keys.c`, 2 dispatch tables in `runtime/guests/linux/sys_mem.c`, 2 dispatch tables in `runtime/guests/linux/sys_mq.c`, the dispatch table in `runtime/guests/linux/sys_net.c`, the dispatch table in `runtime/guests/linux/sys_ns.c`, the dispatch table in `runtime/guests/linux/sys_prctl.c`, the dispatch table in `runtime/guests/linux/sys_priv.c`, the dispatch table in `runtime/guests/linux/sys_ptimer.c`, the dispatch table in `runtime/guests/linux/sys_sched.c`, the dispatch table in `runtime/guests/linux/sys_sig.c`, the dispatch table in `runtime/guests/linux/sys_time.c`, the dispatch table in `runtime/guests/linux/sys_wait.c`, the dispatch table in `runtime/guests/linux/timers.c`.

325 entries: 218 implemented, 104 partial, 1 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 134 | 71 | 61 | 0 | 2 |
| ipc | 18 | 15 | 3 | 0 | 0 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 31 | 31 | 0 | 0 | 0 |
| net | 18 | 0 | 18 | 0 | 0 |
| process | 87 | 70 | 16 | 1 | 0 |
| signals | 13 | 13 | 0 | 0 | 0 |
| time | 21 | 18 | 3 | 0 | 0 |

#### linux `syscalls-i386`

Linux system calls of the i386 (IA-32) ABI (syscall_32.tbl). Source: Linux kernel arch/x86/entry/syscalls/syscall_32.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/x86/entry/syscalls/syscall_32.tbl, tag v6.18. Scope: Every number the table lists for the i386 ABI. Status is read from the i386 map in runtime/guests/linux/arch_i386.c (int 0x80, sysenter and the vDSO entry share it) and the shared handlers behind it. A number with no case label there gets ENOSYS with a named report. Numbers the kernel marks as not implemented are n/a.

Status read from: the dispatch table in `runtime/guests/linux/arch_i386.c`.

459 entries: 312 implemented, 123 partial, 3 missing, 21 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 191 | 112 | 74 | 0 | 5 |
| ipc | 22 | 16 | 4 | 0 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 32 | 32 | 0 | 0 | 0 |
| net | 19 | 0 | 19 | 0 | 0 |
| process | 134 | 100 | 18 | 3 | 13 |
| signals | 21 | 21 | 0 | 0 | 0 |
| time | 37 | 31 | 5 | 0 | 1 |

#### linux `syscalls-mips-n32`

Linux system calls of the MIPS n32 ABI (64-bit MIPS, 32-bit pointers, both endians). Source: Linux kernel arch/mips/kernel/syscalls/syscall_n32.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/mips/kernel/syscalls/syscall_n32.tbl, tag v6.18 (numbers as user space sees them: the table plus the ABI offset 6000, arch/mips/kernel/syscalls/Makefile). Scope: Every number the n32 table lists (6000 and up). Coverage marks refer to the n32 dispatch in runtime/guests/linux/mips64/arch_mips64.c and the shared handlers behind it. Numbers the kernel marks as not implemented are n/a.

Status read from: 36 `coverage:` marks.

397 entries: 109 implemented, 206 partial, 69 missing, 13 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 171 | 57 | 81 | 28 | 5 |
| ipc | 23 | 6 | 15 | 0 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 33 | 8 | 8 | 17 | 0 |
| net | 19 | 0 | 18 | 1 | 0 |
| process | 98 | 24 | 50 | 19 | 5 |
| signals | 15 | 1 | 13 | 1 | 0 |
| time | 35 | 13 | 18 | 3 | 1 |

#### linux `syscalls-mips-n64`

Linux system calls of the MIPS n64 ABI (64-bit MIPS, both endians). Source: Linux kernel arch/mips/kernel/syscalls/syscall_n64.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/mips/kernel/syscalls/syscall_n64.tbl, tag v6.18 (numbers as user space sees them: the table plus the ABI offset 5000, arch/mips/kernel/syscalls/Makefile). Scope: Every number the n64 table lists (5000 and up). Coverage marks refer to the n64 dispatch in runtime/guests/linux/mips64/arch_mips64.c and the shared handlers behind it. Numbers the kernel marks as not implemented are n/a.

Status read from: 36 `coverage:` marks.

372 entries: 104 implemented, 189 partial, 66 missing, 13 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 164 | 57 | 74 | 28 | 5 |
| ipc | 20 | 4 | 14 | 0 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 32 | 8 | 8 | 16 | 0 |
| net | 18 | 0 | 18 | 0 | 0 |
| process | 96 | 24 | 48 | 19 | 5 |
| signals | 14 | 1 | 12 | 1 | 0 |
| time | 25 | 10 | 12 | 2 | 1 |

#### linux `syscalls-mips-o32`

Linux system calls of the MIPS o32 ABI (32-bit MIPS, both endians). Source: Linux kernel arch/mips/kernel/syscalls/syscall_o32.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/mips/kernel/syscalls/syscall_o32.tbl, tag v6.18 (numbers as user space sees them: the table plus the ABI offset 4000, arch/mips/kernel/syscalls/Makefile). Scope: Every number the o32 table lists (4000 and up). Status is read from the o32 map in runtime/guests/linux/arch_mips.c and the shared handlers behind it. Numbers the kernel marks as not implemented (sys_ni_syscall, reserved and unused slots) are n/a.

Status read from: 39 `coverage:` marks.

443 entries: 115 implemented, 211 partial, 82 missing, 35 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 180 | 63 | 82 | 30 | 5 |
| ipc | 22 | 6 | 13 | 1 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 34 | 8 | 9 | 17 | 0 |
| net | 22 | 0 | 21 | 1 | 0 |
| process | 123 | 24 | 51 | 23 | 25 |
| signals | 21 | 1 | 13 | 6 | 1 |
| time | 38 | 13 | 19 | 4 | 2 |

#### linux `syscalls-ppc32`

Linux system calls of the 32-bit PowerPC ABI. Source: Linux kernel arch/powerpc/kernel/syscalls/syscall.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/powerpc/kernel/syscalls/syscall.tbl (abis common, nospu and 32), tag v6.18. Scope: Every number named for the 32-bit PowerPC ABI. Reviewed selectors have explicit coverage marks; named calls remain missing absent a mark, except numbers that always return ENOSYS.

Status read from: 35 `coverage:` marks.

450 entries: 136 implemented, 185 partial, 100 missing, 29 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 185 | 64 | 90 | 26 | 5 |
| ipc | 22 | 15 | 3 | 2 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 34 | 16 | 10 | 6 | 2 |
| net | 22 | 0 | 16 | 6 | 0 |
| process | 126 | 31 | 33 | 43 | 19 |
| signals | 21 | 5 | 8 | 8 | 0 |
| time | 37 | 5 | 22 | 9 | 1 |

#### linux `syscalls-riscv32`

Linux system calls of the RISC-V 32-bit ABI (ilp32, the generic table). Source: Linux kernel scripts/syscall.tbl, https://github.com/torvalds/linux/blob/v6.18/scripts/syscall.tbl (abis common, 32, riscv and memfd_secret, as arch/riscv/kernel/Makefile.syscalls selects them), tag v6.18. Scope: Every number the generic table gives rv32. The time32 entries are left out: the kernel does not build them for rv32, which has 64-bit time only. Status is read from the rv32 map in runtime/guests/linux/arch_riscv.c and the shared handlers behind it. The ni_syscall numbers are n/a.

Status read from: 42 `coverage:` marks.

316 entries: 96 implemented, 140 partial, 77 missing, 3 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 130 | 38 | 62 | 28 | 2 |
| ipc | 18 | 15 | 3 | 0 | 0 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 32 | 1 | 23 | 7 | 1 |
| net | 18 | 0 | 18 | 0 | 0 |
| process | 85 | 33 | 18 | 34 | 0 |
| signals | 13 | 4 | 5 | 4 | 0 |
| time | 17 | 5 | 8 | 4 | 0 |

#### linux `syscalls-riscv64`

Linux system calls of the RISC-V 64-bit ABI (lp64, the generic table). Source: Linux kernel scripts/syscall.tbl, https://github.com/torvalds/linux/blob/v6.18/scripts/syscall.tbl (abis common, 64, riscv, rlimit and memfd_secret, as arch/riscv/kernel/Makefile.syscalls selects them), tag v6.18. Scope: Every number the generic table gives rv64. Status is read from the rv64 map in runtime/guests/linux/arch_riscv.c and the shared handlers behind it. The ni_syscall numbers are n/a.

Status read from: 44 `coverage:` marks.

326 entries: 99 implemented, 149 partial, 76 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 133 | 38 | 70 | 23 | 2 |
| ipc | 18 | 15 | 3 | 0 | 0 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 32 | 1 | 24 | 7 | 0 |
| net | 18 | 0 | 18 | 0 | 0 |
| process | 88 | 33 | 18 | 37 | 0 |
| signals | 13 | 4 | 5 | 4 | 0 |
| time | 21 | 8 | 8 | 5 | 0 |

#### linux `syscalls-x86_64`

Linux system calls of the x86-64 ABI (common and 64 entries of syscall_64.tbl). Source: Linux kernel arch/x86/entry/syscalls/syscall_64.tbl, https://github.com/torvalds/linux/blob/v6.18/arch/x86/entry/syscalls/syscall_64.tbl, tag v6.18. Scope: Every number the table lists for the x86-64 ABI (abi common and 64). The x32 entries are left out: relift runs x86-64 and i386 programs, not x32. Status is read from the x86-64 map in runtime/guests/linux/arch_x64.c and the shared handlers behind it. A number with no case label there reaches the dispatcher unmapped and gets ENOSYS with a named report.

Status read from: the dispatch table in `runtime/guests/linux/arch_x64.c`.

383 entries: 229 implemented, 135 partial, 1 missing, 18 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| file system | 170 | 83 | 77 | 0 | 10 |
| ipc | 20 | 15 | 3 | 0 | 2 |
| keys | 3 | 0 | 3 | 0 | 0 |
| memory | 31 | 30 | 1 | 0 | 0 |
| net | 18 | 0 | 18 | 0 | 0 |
| process | 102 | 68 | 27 | 1 | 6 |
| signals | 14 | 13 | 1 | 0 | 0 |
| time | 25 | 20 | 5 | 0 | 0 |
<!-- /docgen:output -->

### macOS

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest macos" code=false -->
#### macos `bsd-syscalls`

macOS (XNU) BSD system call numbers, the Unix syscall class (0x2000000 on x86-64, positive x16 on arm64). Source: XNU bsd/kern/syscalls.master, https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/kern/syscalls.master, tag xnu-12377.121.6 (commit of the tag listing, retrieved 2026-12-06). Scope: Every number 0 to 557 of syscalls.master with the usual kernel options on (sockets, SysV IPC, NFS server, personas, coalitions) and the embedded and PGO options off. Slots the table fills with enosys or nosys are n/a. The nocancel and 64-bit variants have their own rows. Machine-dependent traps and the platform call (x16 = 0x80000000) are not in this table. The group column is the audit event.

Status read from: the dispatch table in `runtime/guests/macos/sys_a.c`, the dispatch table in `runtime/guests/macos/sys_b_at.c`, the dispatch table in `runtime/guests/macos/sys_b_kevent.c`, the dispatch table in `runtime/guests/macos/sys_b_kworkloop.c`, the dispatch table in `runtime/guests/macos/sys_b_proc.c`, the dispatch table in `runtime/guests/macos/sys_b_psynch.c`, the dispatch table in `runtime/guests/macos/sys_b_thread.c`, the dispatch table in `runtime/guests/macos/sys_b_ulock.c`, the dispatch table in `runtime/guests/macos/sys_b_workq.c`; 61 `coverage:` marks.

558 entries: 158 implemented, 91 partial, 205 missing, 104 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| AUE_ACCEPT | 2 | 1 | 0 | 1 | 0 |
| AUE_ACCESS | 1 | 1 | 0 | 0 | 0 |
| AUE_ACCESS_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_ACCT | 1 | 0 | 1 | 0 | 0 |
| AUE_ADJTIME | 1 | 0 | 1 | 0 | 0 |
| AUE_AUDIT | 1 | 0 | 0 | 1 | 0 |
| AUE_AUDITCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_AUDITON | 1 | 0 | 0 | 1 | 0 |
| AUE_BIND | 1 | 1 | 0 | 0 | 0 |
| AUE_CHANNEL | 5 | 0 | 0 | 5 | 0 |
| AUE_CHDIR | 1 | 1 | 0 | 0 | 0 |
| AUE_CHFLAGS | 1 | 0 | 1 | 0 | 0 |
| AUE_CHMOD | 1 | 1 | 0 | 0 | 0 |
| AUE_CHMOD_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_CHOWN | 1 | 1 | 0 | 0 | 0 |
| AUE_CHROOT | 1 | 0 | 1 | 0 | 0 |
| AUE_CLONEFILEAT | 1 | 0 | 0 | 1 | 0 |
| AUE_CLOSE | 3 | 2 | 0 | 1 | 0 |
| AUE_CONNECT | 3 | 1 | 0 | 2 | 0 |
| AUE_COPYFILE | 1 | 0 | 0 | 1 | 0 |
| AUE_CSOPS | 2 | 0 | 2 | 0 | 0 |
| AUE_DEBUG_SYSCALL_REJECT | 1 | 0 | 0 | 1 | 0 |
| AUE_DEBUG_SYSCALL_REJECT_CONFIG | 1 | 0 | 0 | 1 | 0 |
| AUE_DELETE | 1 | 0 | 0 | 1 | 0 |
| AUE_DUP | 1 | 1 | 0 | 0 | 0 |
| AUE_DUP2 | 1 | 1 | 0 | 0 | 0 |
| AUE_EXCHANGEDATA | 1 | 0 | 0 | 1 | 0 |
| AUE_EXECVE | 1 | 0 | 0 | 1 | 0 |
| AUE_EXIT | 2 | 2 | 0 | 0 | 0 |
| AUE_FACCESSAT | 1 | 1 | 0 | 0 | 0 |
| AUE_FCHDIR | 1 | 1 | 0 | 0 | 0 |
| AUE_FCHFLAGS | 1 | 0 | 1 | 0 | 0 |
| AUE_FCHMOD | 1 | 1 | 0 | 0 | 0 |
| AUE_FCHMODAT | 1 | 0 | 1 | 0 | 0 |
| AUE_FCHMOD_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_FCHOWN | 1 | 1 | 0 | 0 | 0 |
| AUE_FCHOWNAT | 1 | 0 | 1 | 0 | 0 |
| AUE_FCLONEFILEAT | 1 | 0 | 0 | 1 | 0 |
| AUE_FCNTL | 2 | 0 | 2 | 0 | 0 |
| AUE_FDATASYNC | 1 | 1 | 0 | 0 | 0 |
| AUE_FFSCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_FGETATTRLIST | 1 | 1 | 0 | 0 | 0 |
| AUE_FGETXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_FHOPEN | 1 | 0 | 1 | 0 | 0 |
| AUE_FLISTXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_FLOCK | 1 | 1 | 0 | 0 | 0 |
| AUE_FMOUNT | 1 | 0 | 0 | 1 | 0 |
| AUE_FORK | 1 | 0 | 0 | 1 | 0 |
| AUE_FPATHCONF | 1 | 0 | 1 | 0 | 0 |
| AUE_FREADLINK | 1 | 0 | 0 | 1 | 0 |
| AUE_FREMOVEXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_FSCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_FSETATTRLIST | 1 | 0 | 0 | 1 | 0 |
| AUE_FSETXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_FSGETPATH | 1 | 0 | 1 | 0 | 0 |
| AUE_FSGETPATH_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_FSTAT | 1 | 1 | 0 | 0 | 0 |
| AUE_FSTAT64 | 1 | 1 | 0 | 0 | 0 |
| AUE_FSTAT64_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_FSTATAT | 2 | 2 | 0 | 0 | 0 |
| AUE_FSTATFS | 1 | 1 | 0 | 0 | 0 |
| AUE_FSTATFS64 | 1 | 1 | 0 | 0 | 0 |
| AUE_FSTAT_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_FSYNC | 2 | 1 | 0 | 1 | 0 |
| AUE_FTRUNCATE | 1 | 1 | 0 | 0 | 0 |
| AUE_FUNMOUNT | 1 | 0 | 1 | 0 | 0 |
| AUE_FUTIMES | 1 | 1 | 0 | 0 | 0 |
| AUE_GETATTRLIST | 1 | 1 | 0 | 0 | 0 |
| AUE_GETATTRLISTAT | 1 | 0 | 0 | 1 | 0 |
| AUE_GETATTRLISTBULK | 1 | 1 | 0 | 0 | 0 |
| AUE_GETAUDIT_ADDR | 1 | 0 | 0 | 1 | 0 |
| AUE_GETAUID | 1 | 0 | 0 | 1 | 0 |
| AUE_GETDIRENTRIES | 1 | 1 | 0 | 0 | 0 |
| AUE_GETDIRENTRIES64 | 1 | 1 | 0 | 0 | 0 |
| AUE_GETDIRENTRIESATTR | 1 | 0 | 0 | 1 | 0 |
| AUE_GETDTABLESIZE | 1 | 1 | 0 | 0 | 0 |
| AUE_GETEGID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETEUID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETFSSTAT | 1 | 1 | 0 | 0 | 0 |
| AUE_GETFSSTAT64 | 1 | 1 | 0 | 0 | 0 |
| AUE_GETGID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETGROUPS | 1 | 1 | 0 | 0 | 0 |
| AUE_GETITIMER | 1 | 0 | 1 | 0 | 0 |
| AUE_GETLOGIN | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPEERNAME | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPGID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPGRP | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPPID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETPRIORITY | 1 | 1 | 0 | 0 | 0 |
| AUE_GETRLIMIT | 1 | 1 | 0 | 0 | 0 |
| AUE_GETRUSAGE | 1 | 1 | 0 | 0 | 0 |
| AUE_GETSGROUPS | 1 | 1 | 0 | 0 | 0 |
| AUE_GETSID | 1 | 0 | 1 | 0 | 0 |
| AUE_GETSOCKNAME | 1 | 1 | 0 | 0 | 0 |
| AUE_GETSOCKOPT | 1 | 0 | 1 | 0 | 0 |
| AUE_GETTID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETTIMEOFDAY | 1 | 1 | 0 | 0 | 0 |
| AUE_GETUID | 1 | 1 | 0 | 0 | 0 |
| AUE_GETWGROUPS | 1 | 1 | 0 | 0 | 0 |
| AUE_GETXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_IDENTITYSVC | 1 | 1 | 0 | 0 | 0 |
| AUE_INITGROUPS | 1 | 0 | 1 | 0 | 0 |
| AUE_IOCTL | 1 | 0 | 1 | 0 | 0 |
| AUE_IOPOLICYSYS | 1 | 0 | 0 | 1 | 0 |
| AUE_ISSETUGID | 1 | 1 | 0 | 0 | 0 |
| AUE_KILL | 2 | 1 | 1 | 0 | 0 |
| AUE_KQUEUE | 2 | 1 | 1 | 0 | 0 |
| AUE_LCHOWN | 1 | 0 | 1 | 0 | 0 |
| AUE_LEDGER | 1 | 0 | 0 | 1 | 0 |
| AUE_LINK | 1 | 1 | 0 | 0 | 0 |
| AUE_LINKAT | 1 | 1 | 0 | 0 | 0 |
| AUE_LIOLISTIO | 1 | 0 | 0 | 1 | 0 |
| AUE_LISTEN | 1 | 1 | 0 | 0 | 0 |
| AUE_LISTXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_LSEEK | 1 | 1 | 0 | 0 | 0 |
| AUE_LSTAT | 1 | 0 | 1 | 0 | 0 |
| AUE_LSTAT64 | 1 | 1 | 0 | 0 | 0 |
| AUE_LSTAT64_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_LSTAT_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_EXECVE | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GETFSSTAT | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_FD | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_FILE | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_LINK | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_MOUNT | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_PID | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_GET_PROC | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_MOUNT | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_SET_FD | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_SET_FILE | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_SET_LINK | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_SET_PROC | 1 | 0 | 0 | 1 | 0 |
| AUE_MAC_SYSCALL | 1 | 1 | 0 | 0 | 0 |
| AUE_MADVISE | 1 | 1 | 0 | 0 | 0 |
| AUE_MINCORE | 1 | 0 | 1 | 0 | 0 |
| AUE_MINHERIT | 1 | 0 | 0 | 1 | 0 |
| AUE_MKDIR | 1 | 1 | 0 | 0 | 0 |
| AUE_MKDIRAT | 1 | 1 | 0 | 0 | 0 |
| AUE_MKDIR_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_MKFIFO | 1 | 1 | 0 | 0 | 0 |
| AUE_MKFIFOAT | 1 | 0 | 1 | 0 | 0 |
| AUE_MKFIFO_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_MKNOD | 1 | 1 | 0 | 0 | 0 |
| AUE_MKNODAT | 1 | 0 | 1 | 0 | 0 |
| AUE_MLOCK | 1 | 1 | 0 | 0 | 0 |
| AUE_MLOCKALL | 1 | 1 | 0 | 0 | 0 |
| AUE_MMAP | 1 | 0 | 1 | 0 | 0 |
| AUE_MOUNT | 1 | 0 | 1 | 0 | 0 |
| AUE_MPROTECT | 2 | 1 | 0 | 1 | 0 |
| AUE_MSGCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_MSGGET | 1 | 0 | 0 | 1 | 0 |
| AUE_MSGRCV | 2 | 0 | 0 | 2 | 0 |
| AUE_MSGSND | 2 | 0 | 0 | 2 | 0 |
| AUE_MSGSYS | 1 | 0 | 0 | 1 | 0 |
| AUE_MSYNC | 2 | 1 | 0 | 1 | 0 |
| AUE_MUNLOCK | 1 | 1 | 0 | 0 | 0 |
| AUE_MUNLOCKALL | 1 | 1 | 0 | 0 | 0 |
| AUE_MUNMAP | 1 | 1 | 0 | 0 | 0 |
| AUE_NECP | 5 | 0 | 0 | 5 | 0 |
| AUE_NET | 1 | 0 | 0 | 1 | 0 |
| AUE_NETAGENT | 1 | 0 | 0 | 1 | 0 |
| AUE_NEXUS | 7 | 0 | 0 | 7 | 0 |
| AUE_NFS_GETFH | 1 | 0 | 1 | 0 | 0 |
| AUE_NFS_SVC | 1 | 0 | 1 | 0 | 0 |
| AUE_NULL | 111 | 28 | 23 | 60 | 0 |
| AUE_OPENAT_RWTC | 2 | 2 | 0 | 0 | 0 |
| AUE_OPENBYID_RWT | 1 | 0 | 0 | 1 | 0 |
| AUE_OPEN_EXTENDED_RWTC | 1 | 0 | 0 | 1 | 0 |
| AUE_OPEN_RWTC | 3 | 2 | 0 | 1 | 0 |
| AUE_PATHCONF | 1 | 0 | 1 | 0 | 0 |
| AUE_PERSONA | 1 | 0 | 0 | 1 | 0 |
| AUE_PIPE | 1 | 1 | 0 | 0 | 0 |
| AUE_POLL | 2 | 0 | 1 | 1 | 0 |
| AUE_POSIX_SPAWN | 1 | 0 | 0 | 1 | 0 |
| AUE_PREAD | 2 | 2 | 0 | 0 | 0 |
| AUE_PREADV | 2 | 2 | 0 | 0 | 0 |
| AUE_PROCINFO | 2 | 0 | 1 | 1 | 0 |
| AUE_PTHREADKILL | 1 | 0 | 0 | 1 | 0 |
| AUE_PTHREADSIGMASK | 1 | 0 | 1 | 0 | 0 |
| AUE_PTRACE | 1 | 0 | 1 | 0 | 0 |
| AUE_PWRITE | 3 | 1 | 0 | 2 | 0 |
| AUE_PWRITEV | 2 | 2 | 0 | 0 | 0 |
| AUE_QUOTACTL | 1 | 1 | 0 | 0 | 0 |
| AUE_READLINK | 1 | 1 | 0 | 0 | 0 |
| AUE_READLINKAT | 1 | 0 | 1 | 0 | 0 |
| AUE_READV | 2 | 1 | 0 | 1 | 0 |
| AUE_REBOOT | 1 | 0 | 1 | 0 | 0 |
| AUE_RECVFROM | 2 | 1 | 0 | 1 | 0 |
| AUE_RECVMSG | 2 | 0 | 1 | 1 | 0 |
| AUE_REMOVEXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_RENAME | 1 | 1 | 0 | 0 | 0 |
| AUE_RENAMEAT | 2 | 1 | 1 | 0 | 0 |
| AUE_REVOKE | 1 | 0 | 1 | 0 | 0 |
| AUE_RMDIR | 1 | 1 | 0 | 0 | 0 |
| AUE_SEARCHFS | 1 | 0 | 0 | 1 | 0 |
| AUE_SELECT | 4 | 0 | 1 | 3 | 0 |
| AUE_SEMCLOSE | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMGET | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMOP | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMOPEN | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMPOST | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMSYS | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMTRYWAIT | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMUNLINK | 1 | 0 | 0 | 1 | 0 |
| AUE_SEMWAIT | 2 | 0 | 0 | 2 | 0 |
| AUE_SEMWAITSIGNAL | 2 | 0 | 0 | 2 | 0 |
| AUE_SENDFILE | 1 | 0 | 0 | 1 | 0 |
| AUE_SENDMSG | 2 | 0 | 1 | 1 | 0 |
| AUE_SENDTO | 2 | 1 | 0 | 1 | 0 |
| AUE_SETATTRLIST | 1 | 0 | 0 | 1 | 0 |
| AUE_SETATTRLISTAT | 1 | 0 | 0 | 1 | 0 |
| AUE_SETAUDIT_ADDR | 1 | 0 | 0 | 1 | 0 |
| AUE_SETAUID | 1 | 0 | 0 | 1 | 0 |
| AUE_SETEGID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETEUID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETGID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETGROUPS | 1 | 0 | 1 | 0 | 0 |
| AUE_SETITIMER | 1 | 0 | 1 | 0 | 0 |
| AUE_SETLOGIN | 1 | 0 | 1 | 0 | 0 |
| AUE_SETPGRP | 1 | 1 | 0 | 0 | 0 |
| AUE_SETPRIORITY | 1 | 1 | 0 | 0 | 0 |
| AUE_SETPRIVEXEC | 1 | 1 | 0 | 0 | 0 |
| AUE_SETREGID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETREUID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETRLIMIT | 1 | 1 | 0 | 0 | 0 |
| AUE_SETSGROUPS | 1 | 1 | 0 | 0 | 0 |
| AUE_SETSID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETSOCKOPT | 1 | 0 | 1 | 0 | 0 |
| AUE_SETTID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETTIDWITHPID | 1 | 0 | 1 | 0 | 0 |
| AUE_SETTIMEOFDAY | 1 | 0 | 1 | 0 | 0 |
| AUE_SETUID | 1 | 1 | 0 | 0 | 0 |
| AUE_SETWGROUPS | 1 | 1 | 0 | 0 | 0 |
| AUE_SETXATTR | 1 | 0 | 1 | 0 | 0 |
| AUE_SHMAT | 1 | 0 | 0 | 1 | 0 |
| AUE_SHMCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_SHMDT | 1 | 0 | 0 | 1 | 0 |
| AUE_SHMGET | 1 | 0 | 0 | 1 | 0 |
| AUE_SHMOPEN | 1 | 1 | 0 | 0 | 0 |
| AUE_SHMSYS | 1 | 0 | 0 | 1 | 0 |
| AUE_SHMUNLINK | 1 | 0 | 0 | 1 | 0 |
| AUE_SHUTDOWN | 1 | 1 | 0 | 0 | 0 |
| AUE_SIGACTION | 1 | 0 | 1 | 0 | 0 |
| AUE_SIGALTSTACK | 1 | 0 | 1 | 0 | 0 |
| AUE_SIGPENDING | 1 | 0 | 1 | 0 | 0 |
| AUE_SIGPROCMASK | 1 | 0 | 1 | 0 | 0 |
| AUE_SIGRETURN | 1 | 0 | 0 | 1 | 0 |
| AUE_SIGWAIT | 2 | 0 | 0 | 2 | 0 |
| AUE_SOCKET | 2 | 0 | 1 | 1 | 0 |
| AUE_SOCKETPAIR | 1 | 0 | 1 | 0 | 0 |
| AUE_STACKSNAPSHOT | 2 | 0 | 0 | 2 | 0 |
| AUE_STAT | 1 | 1 | 0 | 0 | 0 |
| AUE_STAT64 | 1 | 1 | 0 | 0 | 0 |
| AUE_STAT64_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_STATFS | 1 | 1 | 0 | 0 | 0 |
| AUE_STATFS64 | 1 | 0 | 0 | 1 | 0 |
| AUE_STAT_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_SWAPON | 1 | 1 | 0 | 0 | 0 |
| AUE_SYMLINK | 1 | 1 | 0 | 0 | 0 |
| AUE_SYMLINKAT | 1 | 0 | 1 | 0 | 0 |
| AUE_SYNC | 1 | 1 | 0 | 0 | 0 |
| AUE_SYSCTL | 3 | 3 | 0 | 0 | 0 |
| AUE_TASKINSPECTFORPID | 1 | 0 | 0 | 1 | 0 |
| AUE_TASKREADFORPID | 1 | 0 | 0 | 1 | 0 |
| AUE_TRACKERACTION | 1 | 0 | 0 | 1 | 0 |
| AUE_TRUNCATE | 1 | 1 | 0 | 0 | 0 |
| AUE_UMASK | 1 | 1 | 0 | 0 | 0 |
| AUE_UMASK_EXTENDED | 1 | 0 | 0 | 1 | 0 |
| AUE_UNDELETE | 1 | 1 | 0 | 0 | 0 |
| AUE_UNLINK | 1 | 1 | 0 | 0 | 0 |
| AUE_UNLINKAT | 1 | 1 | 0 | 0 | 0 |
| AUE_UNMOUNT | 1 | 0 | 1 | 0 | 0 |
| AUE_USRCTL | 1 | 0 | 0 | 1 | 0 |
| AUE_UTIMES | 1 | 1 | 0 | 0 | 0 |
| AUE_VFORK | 1 | 0 | 0 | 1 | 0 |
| AUE_WAIT4 | 2 | 0 | 0 | 2 | 0 |
| AUE_WAITID | 2 | 0 | 0 | 2 | 0 |
| AUE_WORKLOOPCTL | 1 | 0 | 1 | 0 | 0 |
| AUE_WORKQOPEN | 1 | 0 | 1 | 0 | 0 |
| AUE_WORKQOPS | 1 | 0 | 1 | 0 | 0 |
| AUE_WRITEV | 3 | 1 | 0 | 2 | 0 |
| indirect | 1 | 1 | 0 | 0 | 0 |
| unused | 104 | 0 | 0 | 0 | 104 |

#### macos `mach-traps`

macOS (XNU) Mach traps, the negative system call numbers (x16 = -trap). Source: XNU osfmk/kern/syscall_sw.c mach_trap_table, https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/osfmk/kern/syscall_sw.c, tag xnu-12377.121.6. Scope: Every trap number whose table entry is not kern_invalid, with the 64-bit and arm64 conditionals taken. The slots the table fills with kern_invalid (0-9, 17, 30, 54-57, 64-69 and so on) are unused and have no row. The two machine-dependent arm64 traps (-3, -4) are added from mach/arm/syscall_sw.h. Mach trap 100 (IOKit user client) is listed.

Status read from: 60 `coverage:` marks.

64 entries: 45 implemented, 18 partial, 0 missing, 1 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| mach_trap_table | 62 | 43 | 18 | 0 | 1 |
| machine-dependent | 2 | 2 | 0 | 0 | 0 |

#### macos `mig`

macOS (XNU) MIG routines of the kernel subsystems a program calls over mach_msg: VM, task, thread, host, ports, clocks, semaphores and others. Source: XNU osfmk/mach/*.defs (mach_vm, vm_map, task, thread_act, mach_host, host_priv, host_security, mach_port, clock, clock_priv, processor, processor_set, semaphore, mach_voucher, restartable, task_access, mach_eventlink), https://github.com/apple-oss-distributions/xnu/tree/xnu-12377.121.6/osfmk/mach, tag xnu-12377.121.6. Scope: Routine ids are the subsystem base plus the position in the .defs file, skips counted, read with the kernel-user build options off and PRIVATE on (generated by a script from the files; the id the Mac sends for a conditional routine can differ, as semaphore_create is 3418 here). The exception and notify subsystems (exc, mach_exc, notify) are handlers a program implements, not kernel routines, and are left out. Reply ids are request id + 100.

Status read from: 162 `coverage:` marks.

294 entries: 113 implemented, 130 partial, 0 missing, 51 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| clock | 3 | 3 | 0 | 0 | 0 |
| clock_priv | 2 | 0 | 0 | 0 | 2 |
| host_priv | 23 | 0 | 18 | 0 | 5 |
| host_security | 2 | 0 | 0 | 0 | 2 |
| mach_eventlink | 4 | 4 | 0 | 0 | 0 |
| mach_host | 29 | 7 | 19 | 0 | 3 |
| mach_port | 43 | 33 | 8 | 0 | 2 |
| mach_vm | 29 | 14 | 15 | 0 | 0 |
| mach_voucher | 5 | 4 | 1 | 0 | 0 |
| processor | 6 | 0 | 6 | 0 | 0 |
| processor_set | 11 | 1 | 3 | 0 | 7 |
| restartable | 2 | 1 | 1 | 0 | 0 |
| semaphore | 7 | 0 | 0 | 0 | 7 |
| task | 65 | 25 | 26 | 0 | 14 |
| task_access | 3 | 0 | 0 | 0 | 3 |
| thread_act | 33 | 11 | 17 | 0 | 5 |
| vm_map | 27 | 10 | 16 | 0 | 1 |
<!-- /docgen:output -->

### Nintendo 64

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest n64" code=false -->
#### n64 `disk`

Nintendo 64DD: drive commands, interrupts, disk layout, image formats, saves, RTC and boot. Source: n64brew wiki (64DD, 64DD Disk Format, 64DD IPL, 64DD Registers), https://n64brew.dev/, retrieved 2026-12-25; ares n64/dd and mia/medium/nintendo-64dd.cpp at 0b928930af4cc59ed99e942996f0d3c815379388 (ISC); LuigiBlood's D64 header description as ares reads it. Scope: In: every ASIC command 0x00-0x1B the drive answers, both interrupt sources, the buffer manager modes, the physical layout (heads, zones, tracks, blocks, sectors, C2), the seven disk types and their ROM/RAM split, the three image formats (NDD, D64, the physical order ares and MAME keep), writing the RAM area back as a save, the RTC, the IPL boot and the ahead-of-time discovery of code the disk loads. Out: the drive's servo and spindle physics, and the retail copy protection's C1 error pattern beyond carrying the error table (no game data is read to model it)

Status read from: the dispatch table in `runtime/guests/n64/dd.c`; 5 `coverage:` marks; 62 entries with a `coverage-test:` mark; code with no test is partial.

67 entries: 61 implemented, 6 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Command | 25 | 21 | 4 | 0 | 0 |
| Disk layout | 5 | 5 | 0 | 0 | 0 |
| Disk type | 7 | 7 | 0 | 0 | 0 |
| Drive | 10 | 8 | 2 | 0 | 0 |
| Format | 5 | 5 | 0 | 0 | 0 |
| IPL and boot | 7 | 7 | 0 | 0 | 0 |
| Interrupt | 3 | 3 | 0 | 0 | 0 |
| RTC | 3 | 3 | 0 | 0 | 0 |
| Save | 2 | 2 | 0 | 0 | 0 |

#### n64 `header`

Nintendo 64 ROM header, 0000h-003Fh, byte orders and compressed streams. Source: n64brew wiki, ROM Header, https://n64brew.dev/wiki/ROM_Header, the page as served on 2026-12-23. Scope: In: each field of the 40h-byte header, the three byte orders of a dump, and the three compression formats cartridges carry (Yay0, Yaz0, MIO0). Out: the boot code (IPL3) bytes and the CIC lockout seeds beyond the checksum variant

Status read from: 4 `coverage:` marks.

18 entries: 18 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| byte order | 3 | 3 | 0 | 0 | 0 |
| compression | 3 | 3 | 0 | 0 | 0 |
| header | 12 | 12 | 0 | 0 | 0 |

#### n64 `modes`

Nintendo 64 CPU, RCP and peripheral modes. Source: n64brew wiki (VR4300, Reality Display Processor/Commands, Video Interface, Audio Interface, Parallel Interface, Serial Interface, PIF-NUS, Joybus Protocol, Controller Pak, Rumble Pak, Transfer Pak, Flash) and the NEC VR4300 user's manual, https://n64brew.dev/, retrieved 2026-12-07. Scope: VR4300 COP0 registers, exceptions, TLB, address spaces, caches and FPU modes; the RSP as a group (the per-instruction vector unit table is in cpus/rsp/tests); every RDP command 0x00 to 0x3F and the cycle modes; VI, AI, PI, SI and PIF modes; controller devices and accessories; save types and FlashRAM commands. The bits of other_modes and the per-instruction CPU table are not rows.

Status read from: 169 `coverage:` marks.

295 entries: 238 implemented, 28 partial, 3 missing, 26 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| AI | 8 | 7 | 1 | 0 | 0 |
| Controller | 6 | 2 | 4 | 0 | 0 |
| Controller accessory | 5 | 3 | 2 | 0 | 0 |
| PI | 14 | 14 | 0 | 0 | 0 |
| PIF | 22 | 14 | 7 | 0 | 1 |
| RDP command | 64 | 64 | 0 | 0 | 0 |
| RDP cycle mode | 4 | 4 | 0 | 0 | 0 |
| RDP interface | 5 | 2 | 3 | 0 | 0 |
| RSP | 9 | 8 | 1 | 0 | 0 |
| SI | 6 | 4 | 2 | 0 | 0 |
| Save type | 20 | 18 | 2 | 0 | 0 |
| VI mode | 20 | 17 | 2 | 0 | 1 |
| VR4300 COP0 register | 32 | 25 | 0 | 0 | 7 |
| VR4300 FPU | 11 | 11 | 0 | 0 | 0 |
| VR4300 TLB | 9 | 9 | 0 | 0 | 0 |
| VR4300 address space | 7 | 7 | 0 | 0 | 0 |
| VR4300 cache | 4 | 4 | 0 | 0 | 0 |
| VR4300 core | 4 | 3 | 1 | 0 | 0 |
| VR4300 exception | 40 | 20 | 1 | 2 | 17 |
| VR4300 quirks | 5 | 2 | 2 | 1 | 0 |

#### n64 `registers`

Nintendo 64 memory-mapped registers and command bytes. Source: n64brew wiki (Memory map, Reality Signal Processor/Interface, Reality Display Processor/Interface, MIPS Interface, Video Interface, Audio Interface, Parallel Interface, RDRAM Interface, RDRAM, Serial Interface, PIF-NUS, Joybus Protocol), https://n64brew.dev/, retrieved 2026-12-07. Scope: Every physical-address register of the RCP and the cartridge domains, the PIF RAM command byte bits and the joybus commands. Bit fields are in the notes, not rows. RDRAM modules use the same register layout, so only module 0's ten registers are listed. iQue-only registers and the unused address ranges are n/a; ISViewer is left n/a.

Status read from: 88 `coverage:` marks.

171 entries: 98 implemented, 34 partial, 4 missing, 35 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 64DD ASIC | 22 | 22 | 0 | 0 | 0 |
| 64DD IPL | 1 | 1 | 0 | 0 | 0 |
| AI | 6 | 6 | 0 | 0 | 0 |
| Cartridge | 5 | 3 | 0 | 0 | 2 |
| Joybus command | 27 | 5 | 7 | 2 | 13 |
| MI | 8 | 3 | 1 | 0 | 4 |
| PI | 22 | 13 | 0 | 0 | 9 |
| PI external bus | 2 | 0 | 0 | 0 | 2 |
| PIF RAM command | 8 | 2 | 1 | 1 | 4 |
| RDP command | 8 | 8 | 0 | 0 | 0 |
| RDP span | 4 | 1 | 2 | 1 | 0 |
| RDRAM | 1 | 0 | 1 | 0 | 0 |
| RDRAM registers | 11 | 3 | 8 | 0 | 0 |
| RI | 8 | 0 | 8 | 0 | 0 |
| RSP | 13 | 10 | 2 | 0 | 1 |
| SI | 6 | 4 | 2 | 0 | 0 |
| SI external bus | 3 | 2 | 1 | 0 | 0 |
| VI | 16 | 15 | 1 | 0 | 0 |
<!-- /docgen:output -->

### Nintendo DS

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest nds" code=false -->
#### nds `dsi`

Nintendo DSi features on top of the Nintendo DS: SCFG, memory, new shared WRAM, new DMA, interrupts, devices, AES, DSP, BIOS, extended cartridge header, DSiWare and modes. Source: GBATEK (Martin Korth), https://problemkaputt.de/gbatek.htm, DSi Reference chapters (DSi I/O Map, SCFG, New Shared WRAM, New DMA, Microphone and SoundExt, AES, Cartridge Header, Touchscreen/Sound Controller, I2C Bus, Cameras, SD/MMC, Atheros Wifi SDIO, GPIO, Console IDs), DS Interrupts, BIOS Functions; retrieved 2026-12-25. Scope: In: one row per feature a program can observe, per register or bit group: SCFG, the memory map, new shared WRAM and MBK1-9, NDMA, the new interrupt bits, the DSi-mode touchscreen controller, the I2C bus and its devices, the cameras, the SD/MMC and SDIO hosts with the Atheros Wi-Fi protocol, microphone and SNDEXCNT, GPIO, console ID, the AES engine, the DSP, the DSi BIOS, the extended cartridge header and DSiWare formats, and the DS and DSi modes. Out: the GBA-mode layer, registers of other DS blocks (registers.tsv holds every register address), and the Teak instruction-level encodings beyond one row for the CPU

Status read from: 118 `coverage:` marks.

513 entries: 282 implemented, 160 partial, 61 missing, 10 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| aes | 19 | 0 | 9 | 10 | 0 |
| bios | 16 | 2 | 12 | 2 | 0 |
| camera | 21 | 11 | 9 | 1 | 0 |
| cartridge | 45 | 33 | 4 | 6 | 2 |
| consoleid | 5 | 2 | 1 | 2 | 0 |
| dsiware | 14 | 4 | 2 | 8 | 0 |
| dsp | 29 | 9 | 19 | 1 | 0 |
| gpio | 10 | 5 | 5 | 0 | 0 |
| i2c | 41 | 9 | 28 | 3 | 1 |
| irq | 29 | 24 | 1 | 2 | 2 |
| memory | 25 | 15 | 1 | 6 | 3 |
| modes | 10 | 6 | 2 | 2 | 0 |
| ndma | 41 | 32 | 3 | 5 | 1 |
| nwram | 21 | 20 | 0 | 1 | 0 |
| scfg | 70 | 67 | 1 | 1 | 1 |
| sdmmc | 42 | 17 | 25 | 0 | 0 |
| sound | 16 | 11 | 4 | 1 | 0 |
| tsc | 31 | 6 | 23 | 2 | 0 |
| wifi | 28 | 9 | 11 | 8 | 0 |

#### nds `formats`

Nintendo DS cartridge formats: the cartridge header, secure area, icon and title block and NitroROM file system. Source: GBATEK by Martin Korth, https://problemkaputt.de/gbatek.htm, sections DS Cartridge Header, DS Cartridge Secure Area, DS Cartridge Icon/Title and DS Cartridge NitroROM and NitroARC File Systems, the page as served on 2026-12-23. Scope: In: each field or block of the sections (consecutive fields with one purpose are one row; reserved ranges are left out). Out: the KEY1 and KEY2 encryption of the cartridge protocol (relift reads decrypted inputs only) and the DSi extended header

Status read from: 4 `coverage:` marks.

35 entries: 32 implemented, 0 partial, 3 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| header | 25 | 24 | 0 | 1 | 0 |
| icon-title | 5 | 5 | 0 | 0 | 0 |
| nitrofs | 3 | 3 | 0 | 0 | 0 |
| secure | 2 | 0 | 0 | 2 | 0 |

#### nds `modes`

Nintendo DS video modes, VRAM mappings, capture, 3D commands and features, BIOS calls. Source: GBATEK (Martin Korth), https://problemkaputt.de/gbatek.htm, DS I/O Maps as retrieved 2026-12-07; BIOS Function Summary. Scope: In: 2D BG modes and types, extended palettes, OBJ modes, display and capture modes, every VRAM bank MST mapping, every GXFIFO command (0x00 and 0x10 to 0x72), the 3D rendering features and every BIOS SWI number per CPU (HLE). Out: GBA-mode video, the CP15 coprocessor and the DSi-only features (dsi.tsv).

Status read from: 148 `coverage:` marks.

250 entries: 226 implemented, 2 partial, 1 missing, 21 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 2d bg modes | 14 | 14 | 0 | 0 | 0 |
| 2d bg types | 8 | 8 | 0 | 0 | 0 |
| 2d effects | 6 | 6 | 0 | 0 | 0 |
| 2d obj | 7 | 7 | 0 | 0 | 0 |
| 3d geometry commands | 47 | 47 | 0 | 0 | 0 |
| 3d rendering | 33 | 31 | 0 | 1 | 1 |
| bios swi | 2 | 1 | 1 | 0 | 0 |
| bios swi arm7 | 32 | 23 | 1 | 0 | 8 |
| bios swi arm9 | 32 | 20 | 0 | 0 | 12 |
| display capture | 13 | 13 | 0 | 0 | 0 |
| display modes | 6 | 6 | 0 | 0 | 0 |
| extended palettes | 4 | 4 | 0 | 0 | 0 |
| vram bank mappings | 46 | 46 | 0 | 0 | 0 |

#### nds `registers`

Nintendo DS ARM9 and ARM7 I/O registers. Source: GBATEK (Martin Korth), https://problemkaputt.de/gbatek.htm, DS I/O Maps and DSi I/O Map as retrieved 2026-12-07. Scope: In: every register in GBATEK's ARM9 and ARM7 I/O maps, per CPU, ids like arm9:0x04000000; sound channels, DMA, timers and 3D tables as one row per register or per entry group; the Wi-Fi unit as its regions (GBATEK lists its ports on separate pages); the DSi-only registers. Out: GBA-mode registers (the GBA layer covers them) and CP15.

Status read from: 148 `coverage:` marks.

469 entries: 433 implemented, 23 partial, 10 missing, 3 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 3d engine | 19 | 19 | 0 | 0 | 0 |
| 3ds | 1 | 0 | 0 | 0 | 1 |
| card | 18 | 10 | 8 | 0 | 0 |
| debug | 3 | 2 | 0 | 0 | 1 |
| display engine A | 41 | 39 | 1 | 0 | 1 |
| display engine B | 36 | 36 | 0 | 0 | 0 |
| display status | 4 | 4 | 0 | 0 | 0 |
| dma | 28 | 28 | 0 | 0 | 0 |
| dsi | 166 | 147 | 9 | 10 | 0 |
| interrupts | 6 | 6 | 0 | 0 | 0 |
| ipc | 8 | 8 | 0 | 0 | 0 |
| keypad | 5 | 5 | 0 | 0 | 0 |
| math | 8 | 8 | 0 | 0 | 0 |
| memory control | 3 | 3 | 0 | 0 | 0 |
| power | 2 | 2 | 0 | 0 | 0 |
| rtc | 1 | 1 | 0 | 0 | 0 |
| serial | 3 | 0 | 3 | 0 | 0 |
| sound capture | 6 | 6 | 0 | 0 | 0 |
| sound channels | 80 | 80 | 0 | 0 | 0 |
| sound control | 2 | 2 | 0 | 0 | 0 |
| spi | 2 | 2 | 0 | 0 | 0 |
| system | 4 | 4 | 0 | 0 | 0 |
| timers | 8 | 8 | 0 | 0 | 0 |
| vram control | 12 | 12 | 0 | 0 | 0 |
| wifi | 3 | 1 | 2 | 0 | 0 |
<!-- /docgen:output -->

### PlayStation

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest ps1" code=false -->
#### ps1 `modes`

PlayStation commands, modes, exceptions and protocols. Source: psx-spx (nocash PSX specs), https://psx-spx.consoledev.net/, retrieved 2026-12-07 (GPU, CDROM, MDEC, SPU, DMA, timers, CPU, GTE, BIOS, controllers and memory cards pages). Scope: every GP0 opcode family and GP1 command, GPU display modes, CDROM commands 00h-1Fh and the families beyond, MDEC commands and formats, SPU ADSR, noise, reverb and transfer modes, DMA sync modes, timer modes, COP0 registers and exceptions, each GTE command, BIOS A0h B0h C0h functions (commonly used ones as rows, the rest as groups), and the pad and memory card protocols; the BIOS rows read missing because relift boots PS-EXE files with no BIOS

Status read from: 231 `coverage:` marks.

434 entries: 276 implemented, 71 partial, 78 missing, 9 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| BIOS | 2 | 1 | 1 | 0 | 0 |
| BIOS A0 functions | 62 | 30 | 8 | 24 | 0 |
| BIOS B0 functions | 60 | 32 | 13 | 15 | 0 |
| BIOS C0 functions | 25 | 5 | 1 | 19 | 0 |
| BIOS syscall functions | 4 | 2 | 0 | 2 | 0 |
| CDROM | 1 | 1 | 0 | 0 | 0 |
| CDROM audio | 3 | 3 | 0 | 0 | 0 |
| CDROM command | 41 | 26 | 10 | 4 | 1 |
| CDROM interrupt | 6 | 6 | 0 | 0 | 0 |
| CDROM mode | 8 | 5 | 2 | 1 | 0 |
| CDROM state | 2 | 0 | 2 | 0 | 0 |
| CDROM test | 6 | 3 | 2 | 1 | 0 |
| COP0 | 18 | 10 | 7 | 0 | 1 |
| CPU | 6 | 3 | 2 | 1 | 0 |
| DMA control | 8 | 5 | 1 | 2 | 0 |
| DMA sync | 3 | 2 | 1 | 0 | 0 |
| GP0 attribute | 9 | 5 | 1 | 0 | 3 |
| GP0 line | 4 | 4 | 0 | 0 | 0 |
| GP0 misc | 7 | 2 | 3 | 0 | 2 |
| GP0 polygon | 8 | 8 | 0 | 0 | 0 |
| GP0 rectangle | 8 | 8 | 0 | 0 | 0 |
| GP0 transfer | 3 | 2 | 1 | 0 | 0 |
| GP1 | 12 | 9 | 3 | 0 | 0 |
| GPU display mode | 14 | 10 | 3 | 1 | 0 |
| GPU draw | 12 | 11 | 0 | 1 | 0 |
| GTE access | 2 | 2 | 0 | 0 | 0 |
| GTE command | 23 | 22 | 0 | 0 | 1 |
| GTE state | 3 | 2 | 0 | 1 | 0 |
| MDEC command | 4 | 3 | 0 | 0 | 1 |
| MDEC control | 4 | 3 | 0 | 1 | 0 |
| MDEC format | 6 | 6 | 0 | 0 | 0 |
| SIO0 | 2 | 2 | 0 | 0 | 0 |
| SPU ADSR | 5 | 5 | 0 | 0 | 0 |
| SPU control | 3 | 2 | 1 | 0 | 0 |
| SPU mixer | 3 | 2 | 0 | 1 | 0 |
| SPU noise | 1 | 1 | 0 | 0 | 0 |
| SPU reverb | 2 | 2 | 0 | 0 | 0 |
| SPU transfer | 4 | 3 | 1 | 0 | 0 |
| SPU voice | 5 | 5 | 0 | 0 | 0 |
| SPU volume | 2 | 2 | 0 | 0 | 0 |
| exception | 10 | 8 | 0 | 2 | 0 |
| memcard protocol | 5 | 3 | 2 | 0 | 0 |
| pad protocol | 6 | 2 | 4 | 0 | 0 |
| timer mode | 9 | 7 | 0 | 2 | 0 |
| timer source | 3 | 1 | 2 | 0 | 0 |

#### ps1 `registers`

PlayStation I/O ports and memory map. Source: psx-spx (nocash PSX specs), https://psx-spx.consoledev.net/, retrieved 2026-12-07 (memory control, I/O map, DMA, timers, CDROM, GPU, MDEC, SPU pages). Scope: every address from 0x1F801000 to 0x1F802FFF plus the memory map regions and CACHE_CTRL; SPU voice registers one row per voice and register; the 0x1F801xxx suffixes .W, .R and index suffixes name registers that share an address; undocumented gaps are left out

Status read from: 115 `coverage:` marks.

406 entries: 354 implemented, 31 partial, 5 missing, 16 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CDROM | 17 | 14 | 1 | 2 | 0 |
| DMA CDROM (ch3) | 4 | 2 | 1 | 0 | 1 |
| DMA GPU (ch2) | 4 | 2 | 1 | 0 | 1 |
| DMA MDEC in (ch0) | 4 | 2 | 1 | 0 | 1 |
| DMA MDEC out (ch1) | 4 | 2 | 1 | 0 | 1 |
| DMA OTC (ch6) | 4 | 3 | 0 | 0 | 1 |
| DMA PIO / expansion 2 (ch5) | 4 | 2 | 1 | 0 | 1 |
| DMA SPU (ch4) | 4 | 2 | 1 | 0 | 1 |
| DMA control | 2 | 1 | 1 | 0 | 0 |
| GPU | 4 | 3 | 1 | 0 | 0 |
| MDEC | 4 | 3 | 1 | 0 | 0 |
| SPU control | 34 | 25 | 2 | 2 | 5 |
| SPU reverb | 32 | 32 | 0 | 0 | 0 |
| SPU voice 0 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 1 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 10 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 11 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 12 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 13 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 14 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 15 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 16 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 17 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 18 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 19 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 2 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 20 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 21 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 22 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 23 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 3 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 4 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 5 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 6 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 7 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 8 | 10 | 10 | 0 | 0 | 0 |
| SPU voice 9 | 10 | 10 | 0 | 0 | 0 |
| cache control | 1 | 0 | 1 | 0 | 0 |
| expansion 2 | 3 | 0 | 2 | 1 | 0 |
| interrupt control | 2 | 1 | 1 | 0 | 0 |
| memory control 1 | 9 | 0 | 9 | 0 | 0 |
| memory control 2 | 1 | 0 | 1 | 0 | 0 |
| memory map | 5 | 3 | 2 | 0 | 0 |
| peripheral SIO0 | 6 | 4 | 1 | 0 | 1 |
| serial port SIO1 | 6 | 4 | 2 | 0 | 0 |
| timer 0 | 4 | 3 | 0 | 0 | 1 |
| timer 1 | 4 | 3 | 0 | 0 | 1 |
| timer 2 | 4 | 3 | 0 | 0 | 1 |
<!-- /docgen:output -->

### PlayStation 2

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest ps2" code=false -->
#### ps2 `modes`

PlayStation 2 modes: R5900 CPU groups, COP0 COP1 COP2, MMI, GS general registers, GIF tags, VIF and IPU commands, DMAC modes, EE kernel syscalls, IOP modules. Source: ps2tek, https://psi-rockin.github.io/ps2tek/, retrieved 2026-12-07; the EE Core User's Manual for the instruction groups. Scope: Every GS general register with its address, the three GIF tag modes and PACKED descriptors, every VIF command and UNPACK format, IPU commands, DMAtag IDs, every EE kernel syscall ps2tek lists, the IOP modules the BIOS carries, and the R5900 instruction classes as groups (the MMI as four sub-opcode groups); VU micro instructions are listed in groups of related instructions, not one row each; the IOP library functions of each module are not enumerated

Status read from: 34 `coverage:` marks.

374 entries: 79 implemented, 40 partial, 253 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| bios | 1 | 0 | 0 | 1 | 0 |
| dmac.chain | 8 | 0 | 0 | 8 | 0 |
| dmac.modes | 6 | 0 | 0 | 6 | 0 |
| ee.cop0 | 28 | 0 | 23 | 5 | 0 |
| ee.cop1 | 36 | 36 | 0 | 0 | 0 |
| ee.cop2 | 11 | 11 | 0 | 0 | 0 |
| ee.cpu | 5 | 2 | 3 | 0 | 0 |
| ee.kernel.syscalls | 63 | 25 | 0 | 38 | 0 |
| ee.mmi | 5 | 4 | 1 | 0 | 0 |
| gif.behavior | 4 | 0 | 0 | 4 | 0 |
| gif.packed | 16 | 0 | 0 | 15 | 1 |
| gif.tags | 4 | 0 | 0 | 4 | 0 |
| gs.behavior | 10 | 0 | 0 | 10 | 0 |
| gs.general | 54 | 0 | 0 | 54 | 0 |
| gs.pixel-formats | 13 | 0 | 0 | 13 | 0 |
| gs.primitives | 8 | 0 | 0 | 7 | 1 |
| iop.compat | 1 | 0 | 0 | 1 | 0 |
| iop.modules.boot | 28 | 0 | 0 | 28 | 0 |
| iop.modules.loaded-by-ee | 5 | 0 | 0 | 5 | 0 |
| iop.sif | 2 | 1 | 1 | 0 | 0 |
| ipu.commands | 10 | 0 | 0 | 10 | 0 |
| vif.behavior | 5 | 0 | 0 | 5 | 0 |
| vif.commands | 20 | 0 | 0 | 20 | 0 |
| vif.unpack | 13 | 0 | 0 | 13 | 0 |
| vu.lower | 9 | 0 | 4 | 5 | 0 |
| vu.timing | 1 | 0 | 0 | 1 | 0 |
| vu.upper | 8 | 0 | 8 | 0 | 0 |

#### ps2 `registers`

PlayStation 2 hardware registers: Emotion Engine, GS privileged, VU, and IOP register blocks. Source: ps2tek, https://psi-rockin.github.io/ps2tek/, retrieved 2026-12-07 (I/O maps and the register sections). Scope: EE I/O maps (timers, IPU, GIF, VIF0 and VIF1, DMAC channels and globals, INTC, SIF, GS privileged, VU memories and COP2 control registers), plus the IOP register blocks as one row per register for SIF, INTC, DMA, CDVD, SIO2, and SPU2 and one row per block for DEV9, USB, SIO0, SIO1, bus control and the PS1-compatible devices; per-voice and per-effect SPU2 register offsets, DEV9 sub-registers and USB OHCI registers are left as block rows. The same-address IOP registers that the PS1 guest implements (I_STAT, timers, DMA) are a different device model there and are not counted

Status read from: 6 `coverage:` marks.

266 entries: 20 implemented, 20 partial, 226 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| ee.dmac | 9 | 0 | 2 | 7 | 0 |
| ee.dmac.ch0.vif0 | 6 | 0 | 0 | 6 | 0 |
| ee.dmac.ch1.vif1 | 6 | 0 | 0 | 6 | 0 |
| ee.dmac.ch2.gif | 6 | 0 | 0 | 6 | 0 |
| ee.dmac.ch3.ipu_from | 4 | 0 | 0 | 4 | 0 |
| ee.dmac.ch4.ipu_to | 4 | 0 | 0 | 4 | 0 |
| ee.dmac.ch5.sif0 | 4 | 0 | 1 | 3 | 0 |
| ee.dmac.ch6.sif1 | 4 | 0 | 0 | 4 | 0 |
| ee.dmac.ch7.sif2 | 4 | 0 | 0 | 4 | 0 |
| ee.dmac.ch8.spr_from | 5 | 0 | 0 | 5 | 0 |
| ee.dmac.ch9.spr_to | 5 | 0 | 0 | 5 | 0 |
| ee.gif | 11 | 0 | 0 | 11 | 0 |
| ee.intc | 2 | 0 | 2 | 0 | 0 |
| ee.ipu | 6 | 0 | 0 | 6 | 0 |
| ee.misc | 3 | 0 | 0 | 3 | 0 |
| ee.sif | 5 | 0 | 0 | 5 | 0 |
| ee.timers | 14 | 8 | 6 | 0 | 0 |
| ee.vif0 | 20 | 0 | 0 | 20 | 0 |
| ee.vif1 | 24 | 0 | 0 | 24 | 0 |
| gs.privileged | 19 | 0 | 0 | 19 | 0 |
| iop.bus | 2 | 0 | 0 | 2 | 0 |
| iop.cdrom | 1 | 0 | 0 | 1 | 0 |
| iop.cdvd | 13 | 0 | 0 | 13 | 0 |
| iop.dev9 | 2 | 0 | 0 | 2 | 0 |
| iop.dma | 6 | 0 | 0 | 6 | 0 |
| iop.dma.channels | 13 | 0 | 0 | 13 | 0 |
| iop.gpu | 1 | 0 | 0 | 1 | 0 |
| iop.intc | 3 | 0 | 0 | 3 | 0 |
| iop.mdec | 1 | 0 | 0 | 1 | 0 |
| iop.sif | 5 | 0 | 0 | 5 | 0 |
| iop.sio0 | 1 | 0 | 0 | 1 | 0 |
| iop.sio1 | 1 | 0 | 0 | 1 | 0 |
| iop.sio2 | 9 | 0 | 0 | 9 | 0 |
| iop.spu2 | 18 | 0 | 0 | 18 | 0 |
| iop.timers | 6 | 0 | 0 | 6 | 0 |
| iop.usb | 1 | 0 | 0 | 1 | 0 |
| vu.regs | 7 | 5 | 1 | 1 | 0 |
| vu0.control | 11 | 7 | 4 | 0 | 0 |
| vu0.memory | 2 | 0 | 2 | 0 | 0 |
| vu1.memory | 2 | 0 | 2 | 0 | 0 |
<!-- /docgen:output -->

### PlayStation 3

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest ps3" code=false -->
#### ps3 `modules`

PlayStation 3 libraries, RSX method groups, SPU channels, MFC commands and SPU instruction classes. Source: PS3 Developer wiki (https://www.psdevwiki.com/ps3/), Cell Broadband Engine Programming Handbook (channel and MFC command tables), Synergistic Processor Unit ISA 1.2; retrieved 2026-12-07. Scope: One row per PRX or HLE library by name (functions inside each library are not enumerated), RSX method groups (not each NV4097 method), every documented SPU channel and every MFC command, and the SPU ISA as classes. SPU channels 5, 6, 9, 10 and 12 are not listed because the handbook does not define them. The first use of these rows is the SPU lifter in cpus/spu

Status read from: 26 `coverage:` marks.

236 entries: 30 implemented, 28 partial, 178 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| ppu.cpu | 2 | 0 | 1 | 1 | 0 |
| ppu.libraries | 132 | 0 | 4 | 128 | 0 |
| ppu.loader | 2 | 1 | 1 | 0 | 0 |
| rsx.driver | 3 | 2 | 1 | 0 | 0 |
| rsx.nv0039 | 1 | 1 | 0 | 0 | 0 |
| rsx.nv3089 | 1 | 0 | 0 | 1 | 0 |
| rsx.nv308a | 1 | 1 | 0 | 0 | 0 |
| rsx.nv309e | 1 | 0 | 0 | 1 | 0 |
| rsx.nv406e | 1 | 1 | 0 | 0 | 0 |
| rsx.nv406e-and-fifo | 1 | 1 | 0 | 0 | 0 |
| rsx.nv4097 | 15 | 7 | 3 | 5 | 0 |
| rsx.translation | 2 | 2 | 0 | 0 | 0 |
| spu.channels | 26 | 0 | 10 | 16 | 0 |
| spu.core | 8 | 2 | 6 | 0 | 0 |
| spu.isa | 12 | 12 | 0 | 0 | 0 |
| spu.mfc | 28 | 0 | 2 | 26 | 0 |

#### ps3 `syscalls`

PlayStation 3 LV2 syscalls, numbers 1 to 1023. Source: LV2 Functions and Syscalls, https://www.psdevwiki.com/ps3/LV2_Functions_and_Syscalls, oldid 78585, retrieved 2026-12-07 (the page text could only be read to syscall 177); names for the full number range from the syscall table in rpcs3/Emu/Cell/lv2/lv2.cpp at master, retrieved 2026-12-07. Scope: Every number 1 to 1023 has a row. Numbers the table marks unused are n/a, slots with no known name are n/a. Names come from the table; argument lists and the firmware-type flags (debug, DEX, root) are not recorded. No syscall is implemented because relift has no PS3 guest

Status read from: the dispatch table in `runtime/guests/ps3/gcm.c`, the dispatch table in `runtime/guests/ps3/lv2.c`, the dispatch table in `runtime/guests/ps3/mmapper.c`, 2 dispatch tables in `runtime/guests/ps3/ppu_sync.c`; 1 `coverage:` marks.

1023 entries: 81 implemented, 3 partial, 550 missing, 389 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| bdemu | 1 | 0 | 0 | 1 | 0 |
| bluetooth | 1 | 0 | 0 | 1 | 0 |
| bt | 15 | 0 | 0 | 15 | 0 |
| btsetting | 1 | 0 | 0 | 1 | 0 |
| cond | 6 | 6 | 0 | 0 | 0 |
| config | 10 | 0 | 0 | 10 | 0 |
| console | 2 | 0 | 0 | 2 | 0 |
| control | 1 | 0 | 0 | 1 | 0 |
| crypto | 9 | 0 | 0 | 9 | 0 |
| dbg | 64 | 0 | 0 | 64 | 0 |
| deci3 | 15 | 0 | 0 | 15 | 0 |
| event | 19 | 10 | 0 | 9 | 0 |
| fs | 48 | 4 | 2 | 42 | 0 |
| fsw | 2 | 0 | 0 | 2 | 0 |
| game | 9 | 0 | 0 | 9 | 0 |
| gamepad | 1 | 0 | 0 | 1 | 0 |
| gpio | 2 | 0 | 0 | 2 | 0 |
| hid | 15 | 0 | 0 | 15 | 0 |
| interrupt | 5 | 0 | 0 | 5 | 0 |
| io | 4 | 0 | 0 | 4 | 0 |
| isolated | 11 | 0 | 0 | 11 | 0 |
| lv1 | 5 | 0 | 0 | 5 | 0 |
| lwcond | 5 | 5 | 0 | 0 | 0 |
| lwmutex | 6 | 5 | 0 | 1 | 0 |
| memory | 15 | 2 | 0 | 13 | 0 |
| mmapper | 15 | 3 | 0 | 12 | 0 |
| mutex | 5 | 5 | 0 | 0 | 0 |
| net | 27 | 0 | 0 | 27 | 0 |
| npdrm | 2 | 0 | 0 | 2 | 0 |
| overlay | 9 | 0 | 0 | 9 | 0 |
| pad | 6 | 0 | 0 | 6 | 0 |
| performance | 2 | 0 | 0 | 2 | 0 |
| ppu | 15 | 10 | 0 | 5 | 0 |
| process | 20 | 2 | 0 | 18 | 0 |
| prx | 26 | 0 | 0 | 26 | 0 |
| raw | 11 | 0 | 0 | 11 | 0 |
| rsx | 13 | 10 | 0 | 3 | 0 |
| rsxaudio | 10 | 0 | 0 | 10 | 0 |
| rwlock | 9 | 0 | 0 | 9 | 0 |
| semaphore | 6 | 6 | 0 | 0 | 0 |
| sm | 22 | 0 | 0 | 22 | 0 |
| spu | 43 | 10 | 1 | 32 | 0 |
| ss | 19 | 0 | 0 | 19 | 0 |
| storage | 22 | 0 | 0 | 22 | 0 |
| time | 7 | 1 | 0 | 6 | 0 |
| timer | 9 | 1 | 0 | 8 | 0 |
| trace | 11 | 0 | 0 | 11 | 0 |
| tty | 2 | 1 | 0 | 1 | 0 |
| uart | 4 | 0 | 0 | 4 | 0 |
| unnamed | 115 | 0 | 0 | 0 | 115 |
| unused | 274 | 0 | 0 | 0 | 274 |
| usbbtaudio | 8 | 0 | 0 | 8 | 0 |
| usbd | 25 | 0 | 0 | 25 | 0 |
| vm | 14 | 0 | 0 | 14 | 0 |
<!-- /docgen:output -->

### Master System, Game Gear and SG-1000

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest sms" code=false -->
#### sms `header`

Master System, Game Gear and SG-1000 ROM headers and sizes. Source: SMS Power, Sega Master System / Mark III Cartridge ROM Header, https://www.smspower.org/Development/ROMHeader, the page as served on 2026-12-23. Scope: In: the TMR SEGA header at 7FF0h, its region and size codes and checksum, and the Codemasters header at 7FE0h. Out: the SDSC header

Status read from: 3 `coverage:` marks.

11 entries: 11 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| codemasters | 3 | 3 | 0 | 0 | 0 |
| header | 7 | 7 | 0 | 0 | 0 |
| system | 1 | 1 | 0 | 0 | 0 |

#### sms `modes`

Master System, Game Gear and SG-1000 behaviors: video modes, VDP register bits, timing, CPU interrupts, memory control, cartridge header, sound. Source: SMS Power! development documents (MediaWiki, no per-page revision footer), retrieved 2026-12-07T06:24Z with curl from https://www.smspower.org/Development/Index and the pages it links: Modes, VDPRegisters, ScanlineCounter, ClockRate, SMS1SMS2VDPs, TilemapMirroring, TecToyVDP, GGVDP, CollisionDetection, Sprites, Tilemap, Palette, VRAMMemoryMap, InstructionSet, Registers, Flags, InterruptMechanism, InterruptVectors, Port3E, CardSlot, RAM, BusSignals, ROMHeader, CodemastersHeader, BIOS, RegionDetection, TVTypeDetection, FMChipDetection, AudioControlPort, YM2413, GameGearStereo, SN76489, IOPortMap, IOPortMapSG, SMSPagingChips (each page is https://www.smspower.org/Development/<Page>). Scope: one row per page section or table row of those pages; the Zilog UM0080 manual returned HTTP 403 so Z80 halt, wait-state, refresh and undocumented-flag rows are left out (only the SMS Power Z80 pages are used); GG LCD scaling, hardware modifications, game pages and library pages are left out

Status read from: 70 `coverage:` marks.

136 entries: 107 implemented, 7 partial, 22 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CPU | 7 | 5 | 0 | 2 | 0 |
| TMS9918A modes | 4 | 4 | 0 | 0 | 0 |
| VDP | 28 | 23 | 3 | 2 | 0 |
| VDP modes | 17 | 10 | 1 | 6 | 0 |
| VDP register bits | 16 | 12 | 0 | 4 | 0 |
| VDP timing | 8 | 8 | 0 | 0 | 0 |
| boot | 1 | 0 | 1 | 0 | 0 |
| cartridge | 28 | 28 | 0 | 0 | 0 |
| mapper | 3 | 0 | 0 | 3 | 0 |
| memory | 4 | 2 | 0 | 2 | 0 |
| sound | 14 | 10 | 2 | 2 | 0 |
| system | 6 | 5 | 0 | 1 | 0 |

#### sms `registers`

Master System, Game Gear and SG-1000 registers: VDP and TMS9918A registers, I/O ports, mapper registers, PSG and FM registers, memory map. Source: SMS Power! development documents (MediaWiki, no per-page revision footer), retrieved 2026-12-07T06:24Z with curl from https://www.smspower.org/Development/Index and the pages it links: IOPortMap, IOPortMapGG, IOPortMapSG, PeripheralPorts, Joypad, Paddle, LightPhaser, RapidFireUnit, ResetButton, PauseButton, 3DGlasses, Keyboard, MemoryMap, Port3E, Mappers, SMSPagingChips, BIOS, SN76489, YM2413, AudioControlPort, GameGearStereo, VDPRegisters, Palette, VRAMMemoryMap (each page is https://www.smspower.org/Development/<Page>). Scope: what those pages list as registers, ports (explicit port rows of the SMS and Game Gear port maps; SG-1000 rows only where a port does something), mapper registers and memory-map rows; left out: YM2413 instrument and channel registers (the page has no register map; only its rhythm-mode table is listed), the TMS9918A status port and VRAM-access timing (no fetched page), the Sega Sports Pad and Handle Controller (page absent from the wiki), 4 Pak mapper, hardware pinouts, service manuals, barcodes, code snippets

Status read from: 94 `coverage:` marks.

127 entries: 94 implemented, 7 partial, 21 missing, 5 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Codemasters mapper | 4 | 4 | 0 | 0 | 0 |
| Game Gear ports | 7 | 4 | 3 | 0 | 0 |
| Korean mapper | 4 | 3 | 0 | 1 | 0 |
| PSG (SN76489) | 11 | 11 | 0 | 0 | 0 |
| SG-1000 ports | 16 | 8 | 0 | 8 | 0 |
| Sega mapper | 7 | 5 | 0 | 2 | 0 |
| TMS9918A register | 6 | 5 | 1 | 0 | 0 |
| VDP | 7 | 7 | 0 | 0 | 0 |
| VDP register | 16 | 11 | 0 | 0 | 5 |
| YM2413 (FM unit) | 6 | 6 | 0 | 0 | 0 |
| mapper | 1 | 1 | 0 | 0 | 0 |
| memory | 11 | 8 | 0 | 3 | 0 |
| peripheral ports | 3 | 0 | 1 | 2 | 0 |
| peripherals | 8 | 3 | 1 | 4 | 0 |
| ports | 20 | 18 | 1 | 1 | 0 |
<!-- /docgen:output -->

### Switch and Switch 2

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest switch" code=false -->
#### switch `ipc`

Switch (Horizon) IPC services and commands a retail application can reach. Source: switchbrew.org service pages (Services API, Filesystem, HID, VI, Nvnflinger, NV, Applet Manager, PTM, Audio, Account, Settings, Glue, NS, Network Interface, Sockets, SSL, Friend, NFC, Capture, Shared Database, BCAT, NGC, Parental Control, LDN, Log, SPL, PSC, Fatal, BTM), https://switchbrew.org/wiki/Services_API, raw wikitext retrieved 2026-12-07. Scope: every command id of the services an application (and the Switch 2 application) can open through sm, with its sub-interfaces: sm:, fsp-srv, hid, irs, vi:u with IApplicationDisplayService, the dispdrv binder, nvdrv (Switch 1) and the Switch 2 INvDrv2User, appletOE with the application-side interfaces (IApplicationProxy, ICommonStateGetter, ISelfController, IWindowController, IAudioController, IDisplayController, IApplicationFunctions, ILibraryAppletCreator and accessor, IStorage family, IProcessWindingController, IDebugFunctions, IAppletCommonFunctions and the Switch 2 ones), apm, psm, audout:u, audin:u, audrec:u, auddev, audren:u, hwopus, aud:u, auddmg:u, audsmx:u (Switch 2), acc:u0 and acc:u1, set, set:sys, time:u (ISteadyClock, ISystemClock, ITimeZoneService), pl:u, ldr:ro and ro:1, notif:a, ectx:aw, aoc:u, nifm:u, bsd:u, sfdnsres, nsd:u, ssl, friend:u, nfp:user, nfc:user, nfc:mf:u, caps:u, caps:su, pdm:qry, mii:u, prepo:u, mnpp:app, bcat:u, stpl:u, ngc:u, ngct:u, pctl, ldn:u, lm, mm:u, csrng, spl:, srepo:u, fatal:u, btm:u. One row per spec command id (id is service:command, or service:interface:command for a sub-interface, as the spec numbers them) and one service:* row per service name (implemented when relift registers the name with sm). Sibling names that share a command table (nvdrv:a, time:s, prepo:a, pctl:a and the like) get a service:* row only. Left out: system-only services an application cannot open (acc:su, acc:e, set:cal, set:fd, hid:sys, hid:dbg, irs:sys, vi:s, vi:m and their display interfaces, ns:*, nim, es, ncm, lr, the other ldr:* services, pm:*, erpt:*, psc:*, ovln, usb:*, gpio, i2c, pcv and the other bus and power services, btm:sys, ldn:s, ldn:m, news:*, olsc, grc, arp, bgtc, audctl and the other audio system services); the Switch 2 spl: variant is listed under spl:@s2. Version tags from the spec appear in the note as wiki: <range>. relift registers services with SDK-shaped replacements; a stub means a handler that returns success with no effect.

Status read from: the dispatch table in `runtime/guests/switch/audio_svc.c`, 2 dispatch tables in `runtime/guests/switch/audout.c`, 3 dispatch tables in `runtime/guests/switch/audren.c`, 4 dispatch tables in `runtime/guests/switch/fs.c`, the dispatch table in `runtime/guests/switch/fs_romfs.c`, 2 dispatch tables in `runtime/guests/switch/hwopus.c`, the dispatch table in `runtime/guests/switch/sm.c`, 3 dispatch tables in `runtime/guests/switch/srv_acc.c`, 4 dispatch tables in `runtime/guests/switch/srv_am.c`, 2 dispatch tables in `runtime/guests/switch/srv_am_app.c`, 2 dispatch tables in `runtime/guests/switch/srv_am_applet.c`, 5 dispatch tables in `runtime/guests/switch/srv_am_ctl.c`, 2 dispatch tables in `runtime/guests/switch/srv_am_s2.c`, 3 dispatch tables in `runtime/guests/switch/srv_am_storage.c`, 2 dispatch tables in `runtime/guests/switch/srv_aoc.c`, 4 dispatch tables in `runtime/guests/switch/srv_apm.c`, 2 dispatch tables in `runtime/guests/switch/srv_auddmg.c`, 3 dispatch tables in `runtime/guests/switch/srv_audsmx.c`, 3 dispatch tables in `runtime/guests/switch/srv_bcat.c`, the dispatch table in `runtime/guests/switch/srv_bsd.c`, the dispatch table in `runtime/guests/switch/srv_csrng.c`, 2 dispatch tables in `runtime/guests/switch/srv_ectx.c`, 2 dispatch tables in `runtime/guests/switch/srv_friend.c`, 3 dispatch tables in `runtime/guests/switch/srv_hid.c`, the dispatch table in `runtime/guests/switch/srv_hid_sys.c`, 3 dispatch tables in `runtime/guests/switch/srv_ldn.c`, 2 dispatch tables in `runtime/guests/switch/srv_lm.c`, the dispatch table in `runtime/guests/switch/srv_mm.c`, 2 dispatch tables in `runtime/guests/switch/srv_nfp.c`, 3 dispatch tables in `runtime/guests/switch/srv_nifm.c`, the dispatch table in `runtime/guests/switch/srv_nsd.c`, 2 dispatch tables in `runtime/guests/switch/srv_nv.c`, 2 dispatch tables in `runtime/guests/switch/srv_pctl.c`, the dispatch table in `runtime/guests/switch/srv_pl.c`, the dispatch table in `runtime/guests/switch/srv_prepo.c`, 3 dispatch tables in `runtime/guests/switch/srv_set.c`, 3 dispatch tables in `runtime/guests/switch/srv_ssl.c`, 4 dispatch tables in `runtime/guests/switch/srv_time.c`, 3 dispatch tables in `runtime/guests/switch/srv_vi.c`, the dispatch table in `runtime/guests/switch/srv_vi_binder.c`, the services registered in `runtime/guests/switch`; 3 `coverage:` marks.

2677 entries: 907 implemented, 188 partial, 1582 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| acc:u0 | 26 | 18 | 2 | 6 | 0 |
| acc:u0 IAsyncContext | 4 | 0 | 0 | 4 | 0 |
| acc:u0 IAsyncNetworkServiceLicenseKindContext | 5 | 0 | 0 | 5 | 0 |
| acc:u0 IGuestLoginRequest | 6 | 0 | 0 | 6 | 0 |
| acc:u0 IManagerForApplication | 9 | 2 | 1 | 6 | 0 |
| acc:u0 IProfile | 4 | 4 | 0 | 0 | 0 |
| acc:u1 | 40 | 0 | 0 | 40 | 0 |
| acc:u1 IOAuthProcedureForUserRegistration | 18 | 0 | 0 | 18 | 0 |
| aoc:u | 23 | 11 | 5 | 7 | 0 |
| aoc:u IAsyncData | 3 | 0 | 0 | 3 | 0 |
| aoc:u IContentsServiceManager | 2 | 0 | 0 | 2 | 0 |
| aoc:u IPurchaseEventManager | 5 | 1 | 2 | 2 | 0 |
| apm | 4 | 4 | 0 | 0 | 0 |
| apm ISession | 3 | 3 | 0 | 0 | 0 |
| appletOE | 4 | 3 | 0 | 1 | 0 |
| appletOE IAppletCommonFunctions | 82 | 0 | 0 | 82 | 0 |
| appletOE IApplicationFunctions | 72 | 34 | 6 | 32 | 0 |
| appletOE IApplicationProxy | 11 | 10 | 0 | 1 | 0 |
| appletOE IAudioController | 6 | 5 | 0 | 1 | 0 |
| appletOE ICommonStateGetter | 69 | 18 | 2 | 49 | 0 |
| appletOE IDebugFunctions | 41 | 0 | 0 | 41 | 0 |
| appletOE IDisplayController | 28 | 3 | 2 | 23 | 0 |
| appletOE IGpuErrorHandler | 4 | 0 | 0 | 4 | 0 |
| appletOE IGraphicsScalingParametersFunctions | 7 | 1 | 1 | 5 | 0 |
| appletOE ILibraryAppletAccessor | 24 | 16 | 4 | 4 | 0 |
| appletOE ILibraryAppletCreator | 7 | 5 | 0 | 2 | 0 |
| appletOE INxCompatApplicationFunctions | 12 | 0 | 0 | 12 | 0 |
| appletOE IPerformanceFunctions | 2 | 2 | 0 | 0 | 0 |
| appletOE IProcessWindingController | 8 | 1 | 0 | 7 | 0 |
| appletOE ISelfController | 66 | 30 | 2 | 34 | 0 |
| appletOE IStorage | 2 | 2 | 0 | 0 | 0 |
| appletOE IStorageAccessor | 3 | 3 | 0 | 0 | 0 |
| appletOE ITransferStorageAccessor | 2 | 2 | 0 | 0 | 0 |
| appletOE IWindowController | 8 | 1 | 3 | 4 | 0 |
| aud:u | 6 | 3 | 0 | 3 | 0 |
| aud:u IClientSession | 6 | 0 | 0 | 6 | 0 |
| aud:u IKaraokeService | 1 | 0 | 0 | 1 | 0 |
| aud:u ISpatialDownmixOutputModeManager | 1 | 0 | 0 | 1 | 0 |
| auddev | 6 | 0 | 0 | 6 | 0 |
| auddmg:u | 2 | 2 | 0 | 0 | 0 |
| auddmg:u IUserSession | 18 | 17 | 0 | 1 | 0 |
| audin:u | 7 | 0 | 0 | 7 | 0 |
| audin:u IAudioIn | 15 | 0 | 0 | 15 | 0 |
| audout:u | 5 | 5 | 0 | 0 | 0 |
| audout:u IAudioOut | 14 | 14 | 0 | 0 | 0 |
| audrec:u | 2 | 0 | 0 | 2 | 0 |
| audrec:u IFinalOutputRecorder | 12 | 0 | 0 | 12 | 0 |
| audren:u | 6 | 5 | 0 | 1 | 0 |
| audren:u IAudioDevice | 21 | 21 | 0 | 0 | 0 |
| audren:u IAudioRenderer | 15 | 14 | 0 | 1 | 0 |
| audsmx:u | 2 | 2 | 0 | 0 | 0 |
| audsmx:u IExternalStreamSession | 13 | 12 | 1 | 0 | 0 |
| audsmx:u IUserSession | 3 | 3 | 0 | 0 | 0 |
| bcat:u | 6 | 4 | 0 | 2 | 0 |
| bcat:u IBcatService | 27 | 0 | 0 | 27 | 0 |
| bcat:u IDeliveryCacheDirectoryService | 3 | 0 | 0 | 3 | 0 |
| bcat:u IDeliveryCacheFileService | 4 | 0 | 0 | 4 | 0 |
| bcat:u IDeliveryCacheProgressService | 2 | 0 | 0 | 2 | 0 |
| bcat:u IDeliveryCacheStorageService | 3 | 1 | 0 | 2 | 0 |
| bcat:u IDeliveryTaskSuspensionService | 1 | 0 | 0 | 1 | 0 |
| bcat:u INotifierService | 1 | 0 | 0 | 1 | 0 |
| bsd:s | 1 | 1 | 0 | 0 | 0 |
| bsd:u | 48 | 27 | 1 | 20 | 0 |
| btm:u | 2 | 0 | 0 | 2 | 0 |
| btm:u IBtmUserCore | 32 | 0 | 0 | 32 | 0 |
| caps:su | 6 | 0 | 0 | 6 | 0 |
| caps:u | 19 | 0 | 0 | 19 | 0 |
| caps:u IAlbumAccessorApplicationSession | 5 | 0 | 0 | 5 | 0 |
| csrng | 2 | 2 | 0 | 0 | 0 |
| dispdrv | 5 | 5 | 0 | 0 | 0 |
| ectx:aw | 3 | 2 | 1 | 0 | 0 |
| fatal:u | 5 | 0 | 0 | 5 | 0 |
| friend:u | 4 | 3 | 0 | 1 | 0 |
| friend:u IFriendService | 115 | 2 | 2 | 111 | 0 |
| friend:u INotificationService | 3 | 0 | 0 | 3 | 0 |
| fsp-srv | 150 | 12 | 4 | 134 | 0 |
| fsp-srv IDirectory | 2 | 2 | 0 | 0 | 0 |
| fsp-srv IEventNotifier | 1 | 0 | 0 | 1 | 0 |
| fsp-srv IFile | 7 | 4 | 1 | 2 | 0 |
| fsp-srv IFileSystem | 17 | 15 | 0 | 2 | 0 |
| fsp-srv IMultiCommitManager | 2 | 0 | 0 | 2 | 0 |
| fsp-srv ISaveDataInfoReader | 1 | 0 | 0 | 1 | 0 |
| fsp-srv IStorage | 6 | 2 | 3 | 1 | 0 |
| fsp-srv IStorageForBatchRead | 7 | 0 | 0 | 7 | 0 |
| hid | 197 | 76 | 64 | 57 | 0 |
| hid IActiveVibrationDeviceList | 1 | 0 | 1 | 0 | 0 |
| hid IAppletResource | 1 | 1 | 0 | 0 | 0 |
| hwopus | 12 | 11 | 0 | 1 | 0 |
| hwopus IHardwareOpusDecoder | 10 | 10 | 0 | 0 | 0 |
| irs | 19 | 4 | 10 | 5 | 0 |
| ldn:u | 3 | 3 | 0 | 0 | 0 |
| ldn:u IClientProcessMonitor | 1 | 0 | 1 | 0 | 0 |
| ldn:u IUserLocalCommunicationService | 39 | 28 | 2 | 9 | 0 |
| ldr:ro | 8 | 2 | 0 | 6 | 0 |
| lm | 2 | 2 | 0 | 0 | 0 |
| lm ILogger | 5 | 1 | 1 | 3 | 0 |
| mii:u | 2 | 0 | 0 | 2 | 0 |
| mii:u IDatabaseService | 29 | 0 | 0 | 29 | 0 |
| mm:u | 9 | 9 | 0 | 0 | 0 |
| mnpp:app | 3 | 0 | 0 | 3 | 0 |
| nfc:mf:u | 2 | 0 | 0 | 2 | 0 |
| nfc:mf:u IUser | 14 | 0 | 0 | 14 | 0 |
| nfc:user | 2 | 0 | 0 | 2 | 0 |
| nfc:user IUser | 22 | 0 | 0 | 22 | 0 |
| nfp:user | 2 | 2 | 0 | 0 | 0 |
| nfp:user IUser | 30 | 10 | 14 | 6 | 0 |
| ngc:u | 7 | 0 | 0 | 7 | 0 |
| ngct:u | 3 | 0 | 0 | 3 | 0 |
| nifm:u | 3 | 3 | 0 | 0 | 0 |
| nifm:u IGeneralService | 56 | 7 | 4 | 45 | 0 |
| nifm:u INetworkProfile | 3 | 0 | 0 | 3 | 0 |
| nifm:u IRequest | 26 | 5 | 12 | 9 | 0 |
| nifm:u IScanRequest | 6 | 0 | 0 | 6 | 0 |
| notif:a | 7 | 2 | 1 | 4 | 0 |
| nsd:a | 1 | 1 | 0 | 0 | 0 |
| nsd:u | 27 | 10 | 0 | 17 | 0 |
| nvdrv | 15 | 15 | 0 | 0 | 0 |
| nvdrv:a | 1 | 1 | 0 | 0 | 0 |
| nvdrv:s | 1 | 1 | 0 | 0 | 0 |
| nvdrv:t | 1 | 1 | 0 | 0 | 0 |
| nvdrv:v | 1 | 1 | 0 | 0 | 0 |
| nvdrv:v INvDrv2User | 9 | 9 | 0 | 0 | 0 |
| pctl | 3 | 3 | 0 | 0 | 0 |
| pctl IParentalControlService | 140 | 7 | 4 | 129 | 0 |
| pctl:a | 1 | 1 | 0 | 0 | 0 |
| pctl:r | 1 | 1 | 0 | 0 | 0 |
| pctl:s | 1 | 1 | 0 | 0 | 0 |
| pdm:qry | 33 | 0 | 0 | 33 | 0 |
| pl:u | 12 | 7 | 0 | 5 | 0 |
| prepo:a | 1 | 1 | 0 | 0 | 0 |
| prepo:m | 1 | 1 | 0 | 0 | 0 |
| prepo:s | 1 | 1 | 0 | 0 | 0 |
| prepo:u | 35 | 3 | 13 | 19 | 0 |
| psm | 29 | 14 | 6 | 9 | 0 |
| psm IPsmSession | 6 | 2 | 3 | 1 | 0 |
| set | 15 | 10 | 0 | 5 | 0 |
| set:sys | 318 | 168 | 0 | 150 | 0 |
| sfdnsres | 23 | 0 | 0 | 23 | 0 |
| sm: | 6 | 4 | 0 | 2 | 0 |
| spl: | 8 | 0 | 0 | 8 | 0 |
| spl:@s2 | 7 | 0 | 0 | 7 | 0 |
| srepo:u | 43 | 0 | 0 | 43 | 0 |
| srepo:u IAsyncContext | 3 | 0 | 0 | 3 | 0 |
| ssl | 13 | 4 | 0 | 9 | 0 |
| ssl ISslConnection | 38 | 20 | 5 | 13 | 0 |
| ssl ISslContext | 14 | 8 | 4 | 2 | 0 |
| stpl:u | 2 | 2 | 0 | 0 | 0 |
| stpl:u IUserShimScopedObject | 8 | 0 | 0 | 8 | 0 |
| time:a | 1 | 1 | 0 | 0 | 0 |
| time:r | 1 | 1 | 0 | 0 | 0 |
| time:s | 1 | 1 | 0 | 0 | 0 |
| time:su | 1 | 1 | 0 | 0 | 0 |
| time:u | 24 | 20 | 0 | 4 | 0 |
| time:u ISteadyClock | 8 | 8 | 0 | 0 | 0 |
| time:u ISystemClock | 5 | 5 | 0 | 0 | 0 |
| time:u ITimeZoneService | 14 | 13 | 0 | 1 | 0 |
| vi:u | 3 | 3 | 0 | 0 | 0 |
| vi:u IApplicationDisplayService | 22 | 22 | 0 | 0 | 0 |

#### switch `svc`

Horizon supervisor calls (SVCs) of the Switch and Switch 2 kernel. Source: Switchbrew wiki SVC page, https://switchbrew.org/wiki/SVC, retrieved 2026-12-07 (raw wikitext). Scope: Every numbered SVC the page lists, 0x01 to 0x91, including the Switch 2 (S2) and 13.0.0+ ones; a number listed in several firmware versions is one row; unused numbers the page does not list have no row. Statuses come from runtime/guests/switch/svc.c (dispatch); privileged and debugger SVCs are missing, not n/a, unless the kernel itself rejects them on a retail console.

Status read from: the dispatch table in `runtime/guests/switch/svc.c`.

131 entries: 50 implemented, 5 partial, 72 missing, 4 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| debug | 14 | 0 | 0 | 14 | 0 |
| device address space | 7 | 0 | 0 | 7 | 0 |
| io | 6 | 0 | 0 | 6 | 0 |
| ipc | 13 | 3 | 0 | 10 | 0 |
| kernel debug | 2 | 0 | 0 | 0 | 2 |
| memory | 39 | 19 | 0 | 20 | 0 |
| process | 7 | 1 | 0 | 6 | 0 |
| resource limit | 5 | 0 | 3 | 2 | 0 |
| synchronization | 16 | 13 | 1 | 0 | 2 |
| system | 7 | 3 | 1 | 3 | 0 |
| thread | 15 | 11 | 0 | 4 | 0 |
<!-- /docgen:output -->

### WebAssembly

The bar measures the WASI command imports below. It does not measure instruction coverage, WebGPU or the [Servo host](../../guests/wasm/README.md).

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest wasm" code=false -->
#### wasm `sections`

WebAssembly binary module sections. Source: WebAssembly Core Specification 2.0, https://www.w3.org/TR/wasm-core-2/binary/modules.html#sections, version 2.0. Scope: Validation and decoding of the 13 section kinds, not execution of individual instructions. Custom sections are skipped and the validator checks the data count.

Status read from: 12 `coverage:` marks.

13 entries: 13 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| module | 13 | 13 | 0 | 0 | 0 |

#### wasm `wasi`

WASI Preview 1 and WASI threads command imports. Source: https://github.com/WebAssembly/WASI/blob/fae981bae14809d91f9bc2d63852d461f331d161/preview1/witx/wasi_snapshot_preview1.witx and https://github.com/WebAssembly/wasi-threads (2026-12-16). Scope: The 46 Preview 1 imports plus wasi.thread-spawn. Counts host entry points, not opcode, WebGPU, component model or web platform support.

Status read from: 47 `coverage:` marks.

47 entries: 47 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| args | 2 | 2 | 0 | 0 | 0 |
| clock | 2 | 2 | 0 | 0 | 0 |
| environ | 2 | 2 | 0 | 0 | 0 |
| fd | 21 | 21 | 0 | 0 | 0 |
| path | 10 | 10 | 0 | 0 | 0 |
| poll | 1 | 1 | 0 | 0 | 0 |
| proc | 2 | 2 | 0 | 0 | 0 |
| random | 1 | 1 | 0 | 0 | 0 |
| sched | 1 | 1 | 0 | 0 | 0 |
| sock | 4 | 4 | 0 | 0 | 0 |
| threads | 1 | 1 | 0 | 0 | 0 |
<!-- /docgen:output -->

### Wii U

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest wiiu" code=false -->
#### wiiu `exports`

Wii U system library exports: every function and data export of the system libraries a game links first. Source: devkitPro wut, the cafe/*.def export lists (coreinit, gx2, vpad, proc_ui, nn_ac, nsysnet, sndcore2, nn_save), https://github.com/devkitPro/wut at commit e278713e089927d330f52955db1fa53507bbed72, retrieved 2026-12-23; names only. Scope: In: each export name of the eight libraries relift answers for (the id and name are the export name, the group the library). Out: the other system libraries, which the os table lists by library, and the kernel syscalls. A name that two libraries export would be one row; none does

Status read from: the dispatch table in `runtime/guests/wiiu/ax.c`, the dispatch table in `runtime/guests/wiiu/coreinit.c`, the dispatch table in `runtime/guests/wiiu/fs.c`, the dispatch table in `runtime/guests/wiiu/gx2.c`, the dispatch table in `runtime/guests/wiiu/sysmods.c`, the dispatch table in `runtime/guests/wiiu/threads.c`.

2424 entries: 201 implemented, 0 partial, 2223 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| coreinit | 1205 | 88 | 0 | 1117 | 0 |
| gx2 | 370 | 52 | 0 | 318 | 0 |
| nn_ac | 219 | 4 | 0 | 215 | 0 |
| nn_save | 68 | 7 | 0 | 61 | 0 |
| nsysnet | 171 | 13 | 0 | 158 | 0 |
| proc_ui | 19 | 7 | 0 | 12 | 0 |
| sndcore2 | 295 | 26 | 0 | 269 | 0 |
| vpad | 77 | 4 | 0 | 73 | 0 |

#### wiiu `formats`

Wii U formats and the CPU, GPU and IOS surfaces a guest needs. Source: WiiUBrew RPX/RPL, Cafe OS and Latte pages, https://wiiubrew.org/wiki/RPX and https://wiiubrew.org/wiki/Cafe_OS, retrieved 2026-12-06. Scope: In: the RPX/RPL container and relocation types (the one piece of Wii U code on main, guests/wiiu/formats), and one row for each large missing component. Out: encrypted title formats (relift reads decrypted inputs only).

Status read from: the dispatch table in `guests/wiiu/formats/src/reloc.rs`; 16 `coverage:` marks.

34 entries: 20 implemented, 8 partial, 6 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| container | 7 | 7 | 0 | 0 | 0 |
| cpu | 2 | 0 | 1 | 1 | 0 |
| gpu | 1 | 0 | 1 | 0 | 0 |
| hardware | 2 | 0 | 2 | 0 | 0 |
| ios | 1 | 0 | 0 | 1 | 0 |
| loader | 4 | 1 | 1 | 2 | 0 |
| relocation | 15 | 12 | 2 | 1 | 0 |
| title | 2 | 0 | 1 | 1 | 0 |

#### wiiu `os`

Cafe OS: kernel syscalls, fastcalls and system libraries (Wii U). Source: WiiUBrew Cafe OS and Cafe OS/Kernel pages, https://wiiubrew.org/wiki/Cafe_OS and https://wiiubrew.org/wiki/Cafe_OS/Kernel, retrieved 2026-12-06. Scope: In: every kernel syscall in the process and loader tables, every fastcall, and one row per system RPL library (exports as a group, not per function; coreinit has thousands). Out: per-function export lists, IOS (CAFE-IOS) resources and the Latte hardware registers. Loader-table-only calls and numbers the game table lacks are n/a because an application cannot issue them. relift has no PowerPC CPU and no Cafe OS runtime on main, so every reachable row is missing.

Status read from: 5 `coverage:` marks.

258 entries: 0 implemented, 8 partial, 188 missing, 62 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| RPL library (exports as a group) | 66 | 0 | 8 | 58 | 0 |
| kernel fastcall | 32 | 0 | 0 | 32 | 0 |
| kernel syscall (loader table) | 45 | 0 | 0 | 0 | 45 |
| kernel syscall (process table) | 115 | 0 | 0 | 98 | 17 |

#### wiiu `registers`

Latte (R7xx-class) GPU 3D registers: the context, config and resource registers a GX2 command buffer sets. Source: AMD Radeon R6xx/R7xx 3D Register Reference Guide, https://xorg.freedesktop.org/docs/AMD/old/R6xx_3D_Registers.pdf, as parsed by gpus/latte/tools/gen_regs.py into gpus/latte/src/regs_table.rs and runtime/guests/wiiu/latte_regs.h in this tree. Scope: In: every register of that guide that the Latte crate lists (273), one row each, id is the guide's register name, the name column the byte offset (array registers: the first element). Out: the registers of the guide's other chapters, the Wii U-specific Latte blocks (GX2 fixed state, display controller, memory controller) that no public guide documents, and the PM4 packet opcodes. A register counts as handled when the GX2 layer writes it into a command buffer or the Vulkan translation reads it

Status read from: 24 `coverage:` marks.

273 entries: 64 implemented, 0 partial, 209 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CB | 19 | 8 | 0 | 11 | 0 |
| DB | 17 | 14 | 0 | 3 | 0 |
| PA | 50 | 13 | 0 | 37 | 0 |
| SMX | 3 | 0 | 0 | 3 | 0 |
| SPI | 10 | 5 | 0 | 5 | 0 |
| SQ | 71 | 13 | 0 | 58 | 0 |
| SX | 6 | 2 | 0 | 4 | 0 |
| TP | 15 | 0 | 0 | 15 | 0 |
| VGT | 82 | 9 | 0 | 73 | 0 |
<!-- /docgen:output -->

### Windows

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest windows" code=false -->
#### windows `ntdll-syscalls`

Windows x86-64 Nt system services (ntdll syscall stubs) of Windows 11 24H2. Source: j00ru Windows X86-64 System Call Table (ntoskrnl, Windows 11 and Server 24H2, build 10.0.26100), https://j00ru.vexillium.org/syscalls/nt/64/ and https://github.com/j00ru/windows-syscalls (x64/json/nt-per-system.json, retrieved 2026-12-07, repository head 8a6806ac). Scope: Every Nt service of the ntoskrnl table for the pinned build; syscall numbers change between builds, so a program reaches a service by its ntdll export name, never by number. The win32k (win32u) table is left out: it is the window and GDI system, part of the Win32 API a Win32 implementation provides. A lifted program calls the real ntdll export of each service (relift keeps the real system DLLs); the group column is relift's own grouping by name. A direct syscall instruction in guest code is a separate entry in runtime.tsv.

Status read from: 1 `coverage:` marks.

489 entries: 474 implemented, 15 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| ALPC and LPC ports | 43 | 43 | 0 | 0 | 0 |
| Debug | 9 | 9 | 0 | 0 | 0 |
| File and I/O | 63 | 61 | 2 | 0 | 0 |
| Memory | 34 | 34 | 0 | 0 | 0 |
| Objects and synchronization | 44 | 44 | 0 | 0 | 0 |
| Power and system | 52 | 52 | 0 | 0 | 0 |
| Processes | 32 | 32 | 0 | 0 | 0 |
| Registry | 45 | 44 | 1 | 0 | 0 |
| Security | 37 | 37 | 0 | 0 | 0 |
| System and other | 20 | 20 | 0 | 0 | 0 |
| Threads | 67 | 55 | 12 | 0 | 0 |
| Transactions | 43 | 43 | 0 | 0 | 0 |

#### windows `runtime`

Windows guest runtime boundary: exceptions, TLS, threads, loader and the ntdll Rtl and Ldr functions relift handles. Source: Microsoft Learn, x64 exception handling and PE format, https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64 and https://learn.microsoft.com/en-us/windows/win32/debug/pe-format (retrieved 2026-12-07); winnt.h and the ntdll exports of Windows 11 24H2 (build 10.0.26100) for the TEB, PEB and Rtl names. Scope: The boundary relift owns between a lifted x86-64 PE program and the system: the entries are what the program and the system's loader and dispatcher expect of an image and its threads, not the Win32 DLL APIs a Win32 implementation would provide. relift keeps the real system DLLs, so the loader, TLS allocation, SEH dispatch and the Rtl heap and string functions are the system's; a row says whether the lifted image fits the system's expectation. The list is built from the spec topics above and the code's own cases, not from a single numbered table, so it is not exhaustive for rarely used Rtl calls; the Nt services are in ntdll-syscalls.tsv.

Status read from: 48 `coverage:` marks.

99 entries: 58 implemented, 22 partial, 19 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Exceptions | 32 | 17 | 6 | 9 | 0 |
| Loader | 31 | 15 | 8 | 8 | 0 |
| TLS | 8 | 6 | 2 | 0 | 0 |
| Threads and the TEB | 16 | 10 | 4 | 2 | 0 |
| ntdll functions relift wraps | 12 | 10 | 2 | 0 | 0 |
<!-- /docgen:output -->

## Planned guests

Guests with spec tables and no code on this branch yet (`docs/coverage/planned.tsv`); every entry reads missing until code lands. PS5 library functions and AGC, and the Xbox One and Series OS and graphics layers, have no public spec yet and so no table.

### Xbox

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest xbox" code=false -->
#### xbox `devices`

Original Xbox devices other than the NV2A: memory and I/O map, PCI functions, PIC/PIT/RTC, SMBus and its devices, IDE, USB OHCI, NVNet, APU, ACI. Source: xboxdevwiki Memory (revid 7416), SMBus (revid 7433), System Management Controller (revid 7399), PCI (revid 6609), APU, https://xboxdevwiki.net/, retrieved 2026-12-07; xemu hw/xbox (mcpx/apu/apu_regs.h, mcpx/nvnet/nvnet_regs.h, smbus_xbox_smc.c, amd_smbus.c, acpi_xbox.c, xbox.c), https://github.com/xemu-project/xemu, commit 04ff7fb4a750496e311498550bfb8ce5f54b7534; OpenHCI 1.0a operational registers; ATA/ATAPI and bus-master IDE (SFF-8038i) task files; AC'97 2.x register set. Scope: One row per memory or I/O range of the map (mem:, io:), per PCI function (pci:bus.dev.fn), and per register at its absolute address or port for the PIC, PIT, RTC, PCI config, SMBus controller, IDE, both OHCI controllers, NVNet and the APU (global, VP front-end PIO methods at +0x20000, GP and EP DSP windows). SMBus devices by 7-bit address and the SMC by command number. ACI rows are the AC'97 NAM and NABM offsets (ports 0xD000 and 0xD200). Bit fields, APU voice structure fields, DSP56300 instructions and the EEPROM layout are not enumerated; USB device classes and DSP cores are one row each. The NV2A is in gpu.tsv. Retail ranges only; devkit/Chihiro-only devices are listed but marked in the name. No xbox guest in relift yet: every entry is missing.

Status read from: 1 `coverage:` marks.

384 entries: 1 implemented, 21 partial, 362 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| aci.nabm | 24 | 0 | 0 | 24 | 0 |
| aci.nam | 23 | 0 | 0 | 23 | 0 |
| apu.ep | 15 | 0 | 0 | 15 | 0 |
| apu.fe | 10 | 0 | 0 | 10 | 0 |
| apu.global | 2 | 0 | 0 | 2 | 0 |
| apu.gp | 28 | 0 | 0 | 28 | 0 |
| apu.se | 14 | 0 | 0 | 14 | 0 |
| apu.vp.pio | 47 | 0 | 0 | 47 | 0 |
| flash | 1 | 0 | 0 | 1 | 0 |
| ide.atapi | 1 | 0 | 0 | 1 | 0 |
| ide.busmaster | 6 | 0 | 0 | 6 | 0 |
| ide.taskfile | 9 | 0 | 0 | 9 | 0 |
| lpc.pm | 4 | 0 | 0 | 4 | 0 |
| map.io.aci | 2 | 0 | 0 | 2 | 0 |
| map.io.ide | 3 | 0 | 0 | 3 | 0 |
| map.io.isa.dma | 3 | 0 | 0 | 3 | 0 |
| map.io.isa.misc | 2 | 0 | 0 | 2 | 0 |
| map.io.lpc.pm | 1 | 0 | 0 | 1 | 0 |
| map.io.mc97 | 2 | 0 | 0 | 2 | 0 |
| map.io.nv2a.vga | 1 | 0 | 0 | 1 | 0 |
| map.io.nvnet | 1 | 0 | 0 | 1 | 0 |
| map.io.pci | 1 | 0 | 1 | 0 | 0 |
| map.io.pic | 2 | 0 | 0 | 2 | 0 |
| map.io.pit | 1 | 0 | 0 | 1 | 0 |
| map.io.rtc | 1 | 0 | 0 | 1 | 0 |
| map.io.smbus | 3 | 0 | 1 | 2 | 0 |
| map.io.superio | 2 | 0 | 0 | 2 | 0 |
| map.memory | 10 | 0 | 0 | 10 | 0 |
| nvnet | 46 | 0 | 0 | 46 | 0 |
| pci | 15 | 1 | 14 | 0 | 0 |
| pic | 4 | 0 | 0 | 4 | 0 |
| pit | 4 | 0 | 0 | 4 | 0 |
| rtc | 4 | 0 | 0 | 4 | 0 |
| smbus.adm1032 | 1 | 0 | 0 | 1 | 0 |
| smbus.controller | 10 | 0 | 5 | 5 | 0 |
| smbus.devices | 6 | 0 | 0 | 6 | 0 |
| smbus.eeprom | 1 | 0 | 0 | 1 | 0 |
| smbus.encoder | 1 | 0 | 0 | 1 | 0 |
| smbus.smc | 20 | 0 | 0 | 20 | 0 |
| usb.xid | 3 | 0 | 0 | 3 | 0 |
| usb0.ohci | 25 | 0 | 0 | 25 | 0 |
| usb1.ohci | 25 | 0 | 0 | 25 | 0 |

#### xbox `gpu`

NV2A GPU: MMIO blocks, named MMIO registers and the graphics class methods (Kelvin 0x97 and the 2D classes). Source: xemu hw/xbox/nv2a/nv2a_regs.h and nv2a.c block table, https://github.com/xemu-project/xemu, commit 04ff7fb4a750496e311498550bfb8ce5f54b7534; method names match nxdk lib/pbkit/nv_regs.h at 848bc0e9b4cfbc07905b95acd63d7a08f82f89dc; xboxdevwiki NV2A, retrieved 2026-12-07. Scope: One row per NV2A MMIO block (nv2a:block:*), per named register at its BAR0 offset (nv2a:0x<offset>), and per graphics class method at its method offset (kelvin:, beta:, pattern:, surf2d:, blit:). Array methods (matrices, lights, texture units, vertex attributes, transform program and constants) are one row at their base; bit fields, enum values and the IGRAPH (internal context) indices are not listed. Registers the source does not name (most of PCOUNTER, PVPE, PTV, PRMVIO, PSTRAPS) are covered only by their block row; the VGA aliases NV_USER_DAC_* are left out. Kelvin group is the method range (draw, vertex, texture, combiner, transform...). No xbox guest in relift yet: every entry is missing.

Status read from: none.

480 entries: 0 implemented, 0 partial, 480 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| beta | 2 | 0 | 0 | 2 | 0 |
| blit | 6 | 0 | 0 | 6 | 0 |
| kelvin.clear_semaphore_zcull | 9 | 0 | 0 | 9 | 0 |
| kelvin.combiner | 13 | 0 | 0 | 13 | 0 |
| kelvin.combiner.shader | 9 | 0 | 0 | 9 | 0 |
| kelvin.context_dma | 10 | 0 | 0 | 10 | 0 |
| kelvin.control.flip | 7 | 0 | 0 | 7 | 0 |
| kelvin.draw | 5 | 0 | 0 | 5 | 0 |
| kelvin.lighting | 13 | 0 | 0 | 13 | 0 |
| kelvin.object | 1 | 0 | 0 | 1 | 0 |
| kelvin.report | 3 | 0 | 0 | 3 | 0 |
| kelvin.state | 52 | 0 | 0 | 52 | 0 |
| kelvin.state.fog_viewport_point | 15 | 0 | 0 | 15 | 0 |
| kelvin.surface | 6 | 0 | 0 | 6 | 0 |
| kelvin.texture | 12 | 0 | 0 | 12 | 0 |
| kelvin.transform.matrix_texgen | 11 | 0 | 0 | 11 | 0 |
| kelvin.transform.program | 9 | 0 | 0 | 9 | 0 |
| kelvin.vertex.array | 8 | 0 | 0 | 8 | 0 |
| kelvin.vertex.data | 5 | 0 | 0 | 5 | 0 |
| kelvin.vertex.immediate | 31 | 0 | 0 | 31 | 0 |
| nv2a.pbus | 4 | 0 | 0 | 4 | 0 |
| nv2a.pcounter | 1 | 0 | 0 | 1 | 0 |
| nv2a.pcrtc | 6 | 0 | 0 | 6 | 0 |
| nv2a.pfb | 5 | 0 | 0 | 5 | 0 |
| nv2a.pfifo | 32 | 0 | 0 | 32 | 0 |
| nv2a.pgraph | 139 | 0 | 0 | 139 | 0 |
| nv2a.pmc | 5 | 0 | 0 | 5 | 0 |
| nv2a.pramdac | 13 | 0 | 0 | 13 | 0 |
| nv2a.pramin | 1 | 0 | 0 | 1 | 0 |
| nv2a.prma | 1 | 0 | 0 | 1 | 0 |
| nv2a.prmcio | 2 | 0 | 0 | 2 | 0 |
| nv2a.prmdio | 1 | 0 | 0 | 1 | 0 |
| nv2a.prmfb | 1 | 0 | 0 | 1 | 0 |
| nv2a.prmvio | 1 | 0 | 0 | 1 | 0 |
| nv2a.pstraps | 1 | 0 | 0 | 1 | 0 |
| nv2a.ptimer | 8 | 0 | 0 | 8 | 0 |
| nv2a.ptv | 1 | 0 | 0 | 1 | 0 |
| nv2a.pvideo | 18 | 0 | 0 | 18 | 0 |
| nv2a.pvpe | 1 | 0 | 0 | 1 | 0 |
| nv2a.user | 4 | 0 | 0 | 4 | 0 |
| pattern | 1 | 0 | 0 | 1 | 0 |
| surf2d | 7 | 0 | 0 | 7 | 0 |

#### xbox `kernel`

Original Xbox kernel (xboxkrnl.exe) exports by ordinal, 1 to 378. Source: nxdk lib/xboxkrnl/xboxkrnl.exe.def, https://github.com/XboxDev/nxdk, commit 848bc0e9b4cfbc07905b95acd63d7a08f82f89dc; ordinals 367 to 373 from the xboxdevwiki Kernel page, https://xboxdevwiki.net/Kernel, revid 6596, retrieved 2026-12-07. Scope: Every ordinal 1 to 378, functions and exported variables alike (a title imports both by ordinal from its XBE kernel thunk table). group is the name's subsystem prefix (Ke, Kf, Mm, Nt, Ob, Io, Hal, Rtl, Ex, Exf, Xc, Xe, Xbox, Av, Fsc, Ps, Dbg...); READ_/WRITE_PORT_BUFFER_* are group Port. Ordinals 367 to 369 are unused (n/a in notes.tsv); 370 to 373 exist only in profiling kernels and 5-11, 374-378 include devkit-only exports, all kept as rows. Calling convention and argument lists are not recorded. No xbox guest in relift yet: every entry is missing.

Status read from: 8 `coverage:` marks.

378 entries: 195 implemented, 4 partial, 176 missing, 3 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Av | 4 | 4 | 0 | 0 | 0 |
| Dbg | 6 | 3 | 0 | 3 | 0 |
| Ex | 20 | 13 | 0 | 7 | 0 |
| Exf | 3 | 0 | 0 | 3 | 0 |
| Fsc | 3 | 0 | 0 | 3 | 0 |
| Hal | 19 | 13 | 2 | 4 | 0 |
| Idex | 1 | 1 | 0 | 0 | 0 |
| Interlocked | 8 | 5 | 0 | 3 | 0 |
| Io | 30 | 3 | 0 | 27 | 0 |
| Iof | 2 | 0 | 0 | 2 | 0 |
| Irt | 2 | 0 | 0 | 2 | 0 |
| Kd | 2 | 2 | 0 | 0 | 0 |
| Ke | 67 | 39 | 2 | 26 | 0 |
| Kf | 2 | 2 | 0 | 0 | 0 |
| Ki | 2 | 2 | 0 | 0 | 0 |
| Launch | 1 | 1 | 0 | 0 | 0 |
| Mm | 25 | 17 | 0 | 8 | 0 |
| Nt | 55 | 24 | 0 | 31 | 0 |
| Ob | 10 | 4 | 0 | 6 | 0 |
| Obf | 2 | 2 | 0 | 0 | 0 |
| Obp | 1 | 1 | 0 | 0 | 0 |
| Phy | 2 | 0 | 0 | 2 | 0 |
| Port | 6 | 0 | 0 | 6 | 0 |
| Ps | 6 | 4 | 0 | 2 | 0 |
| Rtl | 66 | 43 | 0 | 23 | 0 |
| XProfp | 2 | 0 | 0 | 2 | 0 |
| Xbox | 7 | 7 | 0 | 0 | 0 |
| Xc | 17 | 3 | 0 | 14 | 0 |
| Xe | 4 | 2 | 0 | 2 | 0 |
| unused | 3 | 0 | 0 | 0 | 3 |
<!-- /docgen:output -->

### Xbox 360

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest xbox360" code=false -->
#### xbox360 `devices`

Xbox 360 system devices: register blocks, address windows and attached devices. Source: Free60 wiki, https://github.com/Free60Project/wiki docs/Hardware at f3d099ff10b732c6b5685ffbb1a9f50c66ae08b1 (2026-11-08); libxenon drivers, https://github.com/Free60Project/libxenon at 6be28d945d6a26919ec451db62c2b23bda0cd6a4 (2026-12-01); title-visible windows from xenia https://github.com/xenia-project/xenia at 95a5c3ee250f80c3b9d139658649d9ffb6db3eec; facts only. Scope: One row per register block at the granularity the sources document: soc:<addr> are the 32-bit bus addresses libxenon uses (CPU real-mode view of the 0x200_xxxx_xxxx I/O space), single registers where the sources name them (SMC FIFOs, UART, SATA, Ethernet, audio DMA, SFCX); va:<addr> are the windows titles see through the kernel; dev:<key> are attached devices with no register block of their own. Titles reach almost all of these only through xboxkrnl and xam, so a game guest needs the GPU and XMA windows directly and the rest only to the depth the kernel layer needs. Hypervisor-only blocks (fuses, IRQ, power) are listed for completeness. Per-register bit fields are left out. No xbox360 guest in relift yet: every entry is missing.

Status read from: none.

70 entries: 0 implemented, 0 partial, 70 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| audio | 6 | 0 | 0 | 6 | 0 |
| audio.xma | 2 | 0 | 0 | 2 | 0 |
| enet | 11 | 0 | 0 | 11 | 0 |
| flash | 4 | 0 | 0 | 4 | 0 |
| gpu | 3 | 0 | 0 | 3 | 0 |
| memory | 1 | 0 | 0 | 1 | 0 |
| pci.config | 5 | 0 | 0 | 5 | 0 |
| pci.mem | 1 | 0 | 0 | 1 | 0 |
| sata.hdd | 4 | 0 | 0 | 4 | 0 |
| sata.odd | 4 | 0 | 0 | 4 | 0 |
| smc | 3 | 0 | 0 | 3 | 0 |
| smc.fifo | 4 | 0 | 0 | 4 | 0 |
| smc.gpio | 2 | 0 | 0 | 2 | 0 |
| smc.uart | 3 | 0 | 0 | 3 | 0 |
| usb | 11 | 0 | 0 | 11 | 0 |
| video | 1 | 0 | 0 | 1 | 0 |
| xenon.irq | 1 | 0 | 0 | 1 | 0 |
| xenon.power | 2 | 0 | 0 | 2 | 0 |
| xenon.secotp | 1 | 0 | 0 | 1 | 0 |
| xenon.soc | 1 | 0 | 0 | 1 | 0 |

#### xbox360 `gpu`

Xenos GPU registers (dword register index). Source: Xenia GPU register table, https://github.com/xenia-project/xenia src/xenia/gpu/register_table.inc at commit 95a5c3ee250f80c3b9d139658649d9ffb6db3eec (2026-02-18); Free60 Xenos page, https://github.com/Free60Project/wiki docs/Hardware/Console/Xenos_(GPU).md at f3d099ff10b732c6b5685ffbb1a9f50c66ae08b1. Scope: Every register xenia's table names, including its UNKNOWN_xxxx placeholders and every shader constant (2048 float, 192 fetch, 32 loop, 8 bool). id is the dword index in hex (byte offset = id x 4 from the register aperture). group is the block prefix (PA, RB, VGT, SQ, TCF, CP, MH, RBBM...), display for D1/AVIVO/DC registers, shader.* for constants. PM4 packet opcodes and the shader microcode ISA are left out (separate surfaces). No xbox360 guest in relift yet: every entry is missing.

Status read from: none.

2662 entries: 0 implemented, 0 partial, 2662 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| BC | 12 | 0 | 0 | 12 | 0 |
| BIF | 3 | 0 | 0 | 3 | 0 |
| CALLBACK | 3 | 0 | 0 | 3 | 0 |
| COHER | 11 | 0 | 0 | 11 | 0 |
| CP | 4 | 0 | 0 | 4 | 0 |
| HZ | 6 | 0 | 0 | 6 | 0 |
| MC0 | 3 | 0 | 0 | 3 | 0 |
| MC1 | 3 | 0 | 0 | 3 | 0 |
| MH | 9 | 0 | 0 | 9 | 0 |
| PA | 87 | 0 | 0 | 87 | 0 |
| RB | 41 | 0 | 0 | 41 | 0 |
| RBBM | 6 | 0 | 0 | 6 | 0 |
| SCRATCH | 8 | 0 | 0 | 8 | 0 |
| SQ | 26 | 0 | 0 | 26 | 0 |
| SX | 3 | 0 | 0 | 3 | 0 |
| TCF | 36 | 0 | 0 | 36 | 0 |
| TCM | 6 | 0 | 0 | 6 | 0 |
| TCR | 6 | 0 | 0 | 6 | 0 |
| TP0 | 6 | 0 | 0 | 6 | 0 |
| TP1 | 6 | 0 | 0 | 6 | 0 |
| TP2 | 6 | 0 | 0 | 6 | 0 |
| TP3 | 6 | 0 | 0 | 6 | 0 |
| UNKNOWN | 18 | 0 | 0 | 18 | 0 |
| VC | 12 | 0 | 0 | 12 | 0 |
| VGT | 37 | 0 | 0 | 37 | 0 |
| WAIT | 1 | 0 | 0 | 1 | 0 |
| display | 14 | 0 | 0 | 14 | 0 |
| shader.bool_constants | 8 | 0 | 0 | 8 | 0 |
| shader.constant_flush | 3 | 0 | 0 | 3 | 0 |
| shader.fetch_constants | 192 | 0 | 0 | 192 | 0 |
| shader.float_constants | 2048 | 0 | 0 | 2048 | 0 |
| shader.loop_constants | 32 | 0 | 0 | 32 | 0 |

#### xbox360 `kernel`

Xbox 360 kernel (xboxkrnl.exe) exports by ordinal. Source: Xenia export table, https://github.com/xenia-project/xenia src/xenia/kernel/xboxkrnl/xboxkrnl_table.inc at commit 95a5c3ee250f80c3b9d139658649d9ffb6db3eec (2026-02-18); read as facts (ordinal, name). Scope: Every ordinal xenia's table names, functions and exported variables (35 rows are kernel variables such as object types and globals). id is the decimal ordinal; group is the name's subsystem prefix (Ke, Ex, Nt, Rtl, Ob, Io, Mm, Hal, Xex, Xe, Vd, XMA, XAudio...); printf-style C runtime exports are group crt. Ordinals the table does not name (898, 903, 908, 910-915) are left out. Debug-kit modules (xbdm) are left out: retail titles do not import them. No xbox360 guest in relift yet: every entry is missing.

Status read from: the dispatch table in `runtime/guests/xbox360/kernel.c`.

922 entries: 1 implemented, 0 partial, 921 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Ani | 4 | 0 | 0 | 4 | 0 |
| Dbg | 6 | 1 | 0 | 5 | 0 |
| Detroit | 1 | 0 | 0 | 1 | 0 |
| Dev | 2 | 0 | 0 | 2 | 0 |
| Dm | 1 | 0 | 0 | 1 | 0 |
| Drv | 11 | 0 | 0 | 11 | 0 |
| Dump | 6 | 0 | 0 | 6 | 0 |
| Ema | 1 | 0 | 0 | 1 | 0 |
| Etx | 14 | 0 | 0 | 14 | 0 |
| Ex | 37 | 0 | 0 | 37 | 0 |
| Fsc | 2 | 0 | 0 | 2 | 0 |
| Hal | 29 | 0 | 0 | 29 | 0 |
| Hid | 4 | 0 | 0 | 4 | 0 |
| Interlocked | 3 | 0 | 0 | 3 | 0 |
| Io | 32 | 0 | 0 | 32 | 0 |
| Iptv | 5 | 0 | 0 | 5 | 0 |
| Ke | 117 | 0 | 0 | 117 | 0 |
| Kf | 4 | 0 | 0 | 4 | 0 |
| Ki | 3 | 0 | 0 | 3 | 0 |
| LDI | 4 | 0 | 0 | 4 | 0 |
| Mca | 1 | 0 | 0 | 1 | 0 |
| Mic | 1 | 0 | 0 | 1 | 0 |
| Mm | 25 | 0 | 0 | 25 | 0 |
| Mtpd | 9 | 0 | 0 | 9 | 0 |
| Nic | 13 | 0 | 0 | 13 | 0 |
| Nls | 1 | 0 | 0 | 1 | 0 |
| Nomnil | 3 | 0 | 0 | 3 | 0 |
| Nt | 58 | 0 | 0 | 58 | 0 |
| Null | 1 | 0 | 0 | 1 | 0 |
| Ob | 18 | 0 | 0 | 18 | 0 |
| Ps | 1 | 0 | 0 | 1 | 0 |
| Rgc | 1 | 0 | 0 | 1 | 0 |
| Rmc | 1 | 0 | 0 | 1 | 0 |
| Rtl | 56 | 0 | 0 | 56 | 0 |
| Sata | 1 | 0 | 0 | 1 | 0 |
| Stfs | 3 | 0 | 0 | 3 | 0 |
| Svod | 1 | 0 | 0 | 1 | 0 |
| Tid | 1 | 0 | 0 | 1 | 0 |
| Title | 1 | 0 | 0 | 1 | 0 |
| Usbd | 33 | 0 | 0 | 33 | 0 |
| Vd | 73 | 0 | 0 | 73 | 0 |
| Ve | 1 | 0 | 0 | 1 | 0 |
| Vgc | 1 | 0 | 0 | 1 | 0 |
| Vvc | 2 | 0 | 0 | 2 | 0 |
| Wifi | 12 | 0 | 0 | 12 | 0 |
| XAudio | 35 | 0 | 0 | 35 | 0 |
| XInputd | 32 | 0 | 0 | 32 | 0 |
| XMA | 21 | 0 | 0 | 21 | 0 |
| XUsbcam | 11 | 0 | 0 | 11 | 0 |
| XVoiced | 8 | 0 | 0 | 8 | 0 |
| Xbox | 4 | 0 | 0 | 4 | 0 |
| Xe | 155 | 0 | 0 | 155 | 0 |
| Xex | 39 | 0 | 0 | 39 | 0 |
| crt | 13 | 0 | 0 | 13 | 0 |

#### xbox360 `xam`

Xbox 360 system library (xam.xex) exports by ordinal. Source: Xenia export table, https://github.com/xenia-project/xenia src/xenia/kernel/xam/xam_table.inc at commit 95a5c3ee250f80c3b9d139658649d9ffb6db3eec (2026-02-18); read as facts (ordinal, name). Scope: Every ordinal xenia's table names; id is the decimal ordinal. group: Xam split by its next name word (XamUser, XamContent, XamShow...; words with fewer than 4 exports fold into Xam), Xamp (private), Xui (XUI), NetDll (Winsock and XNet), X<word> for XAPI families (XNetLogon->XNet, XMsg, XNotify, XCustom, XMem, XG...), Rtl, Curl, Upnp, PIX, and win32 for kernel32-style names (CreateFileA, lstrcpyA...). The many ordinal holes in the table are not listed. No xbox360 guest in relift yet: every entry is missing.

Status read from: none.

1735 entries: 0 implemented, 0 partial, 1735 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Curl | 10 | 0 | 0 | 10 | 0 |
| NetDll | 158 | 0 | 0 | 158 | 0 |
| PIX | 4 | 0 | 0 | 4 | 0 |
| Rtl | 35 | 0 | 0 | 35 | 0 |
| Upnp | 5 | 0 | 0 | 5 | 0 |
| XAutomationp | 5 | 0 | 0 | 5 | 0 |
| XCustom | 10 | 0 | 0 | 10 | 0 |
| XDebug | 3 | 0 | 0 | 3 | 0 |
| XFriends | 1 | 0 | 0 | 1 | 0 |
| XG | 4 | 0 | 0 | 4 | 0 |
| XGet | 12 | 0 | 0 | 12 | 0 |
| XMP | 1 | 0 | 0 | 1 | 0 |
| XMem | 6 | 0 | 0 | 6 | 0 |
| XMsg | 9 | 0 | 0 | 9 | 0 |
| XNet | 22 | 0 | 0 | 22 | 0 |
| XNotify | 9 | 0 | 0 | 9 | 0 |
| XOnlinep | 4 | 0 | 0 | 4 | 0 |
| XRegister | 1 | 0 | 0 | 1 | 0 |
| XTL | 2 | 0 | 0 | 2 | 0 |
| XTest | 1 | 0 | 0 | 1 | 0 |
| Xam | 126 | 0 | 0 | 126 | 0 |
| XamAccount | 4 | 0 | 0 | 4 | 0 |
| XamAlloc | 8 | 0 | 0 | 8 | 0 |
| XamApp | 15 | 0 | 0 | 15 | 0 |
| XamAvatar | 24 | 0 | 0 | 24 | 0 |
| XamBackground | 36 | 0 | 0 | 36 | 0 |
| XamBuild | 6 | 0 | 0 | 6 | 0 |
| XamCache | 11 | 0 | 0 | 11 | 0 |
| XamCert | 4 | 0 | 0 | 4 | 0 |
| XamCode | 5 | 0 | 0 | 5 | 0 |
| XamContent | 61 | 0 | 0 | 61 | 0 |
| XamData | 4 | 0 | 0 | 4 | 0 |
| XamEnable | 5 | 0 | 0 | 5 | 0 |
| XamFeature | 4 | 0 | 0 | 4 | 0 |
| XamFitness | 22 | 0 | 0 | 22 | 0 |
| XamFormat | 5 | 0 | 0 | 5 | 0 |
| XamGet | 83 | 0 | 0 | 83 | 0 |
| XamInactivity | 5 | 0 | 0 | 5 | 0 |
| XamInput | 28 | 0 | 0 | 28 | 0 |
| XamInstrumentation | 4 | 0 | 0 | 4 | 0 |
| XamIs | 30 | 0 | 0 | 30 | 0 |
| XamLoader | 26 | 0 | 0 | 26 | 0 |
| XamLrc | 15 | 0 | 0 | 15 | 0 |
| XamMedia | 5 | 0 | 0 | 5 | 0 |
| XamNetwork | 31 | 0 | 0 | 31 | 0 |
| XamNotify | 4 | 0 | 0 | 4 | 0 |
| XamNui | 49 | 0 | 0 | 49 | 0 |
| XamOffline | 11 | 0 | 0 | 11 | 0 |
| XamPackage | 9 | 0 | 0 | 9 | 0 |
| XamParty | 29 | 0 | 0 | 29 | 0 |
| XamPlay | 18 | 0 | 0 | 18 | 0 |
| XamProfile | 22 | 0 | 0 | 22 | 0 |
| XamRead | 9 | 0 | 0 | 9 | 0 |
| XamReminder | 7 | 0 | 0 | 7 | 0 |
| XamSet | 24 | 0 | 0 | 24 | 0 |
| XamShow | 121 | 0 | 0 | 121 | 0 |
| XamTask | 16 | 0 | 0 | 16 | 0 |
| XamUpdate | 15 | 0 | 0 | 15 | 0 |
| XamUser | 73 | 0 | 0 | 73 | 0 |
| XamVoice | 18 | 0 | 0 | 18 | 0 |
| XamWeb | 8 | 0 | 0 | 8 | 0 |
| XamWrite | 4 | 0 | 0 | 4 | 0 |
| XamXlfs | 6 | 0 | 0 | 6 | 0 |
| XamXtw | 12 | 0 | 0 | 12 | 0 |
| Xamp | 25 | 0 | 0 | 25 | 0 |
| Xapi | 3 | 0 | 0 | 3 | 0 |
| Xapip | 2 | 0 | 0 | 2 | 0 |
| Xdf | 10 | 0 | 0 | 10 | 0 |
| Xnp | 2 | 0 | 0 | 2 | 0 |
| Xui | 204 | 0 | 0 | 204 | 0 |
| win32 | 165 | 0 | 0 | 165 | 0 |
<!-- /docgen:output -->

### Nintendo 3DS

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest 3ds" code=false -->
#### 3ds `formats`

Nintendo 3DS program and companion data structures. Source: 3dbrew structures: https://3dbrew.org/wiki/3DSX_Format, https://3dbrew.org/wiki/NCCH, https://3dbrew.org/wiki/NCCH/Extended_Header, https://3dbrew.org/wiki/ExeFS, https://3dbrew.org/wiki/RomFS, https://3dbrew.org/wiki/SMDH, https://3dbrew.org/wiki/CRO0 (revision 23758), https://3dbrew.org/wiki/CRR0, https://3dbrew.org/wiki/BCFNT, https://3dbrew.org/wiki/CIA and https://3dbrew.org/wiki/NCSD.. Scope: Documented structures grouped by purpose. A complete reader operation counts even if a separate loader operation is missing; reading a header does not imply using its policy fields or enforcing its access rules. Neither copied bytes nor recognized magic count as decoding a subordinate format. Font rows cover reading, not drawing. This is a decrypted-input measure; encryption, key processing, NAND images and hardware-only cartridge state are out of scope.

Status read from: 13 `coverage:` marks.

68 entries: 60 implemented, 1 partial, 7 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 3dsx | 7 | 7 | 0 | 0 | 0 |
| cia | 7 | 5 | 1 | 1 | 0 |
| cro | 9 | 7 | 0 | 2 | 0 |
| exefs | 4 | 4 | 0 | 0 | 0 |
| exheader | 9 | 8 | 0 | 1 | 0 |
| font | 7 | 7 | 0 | 0 | 0 |
| ncch | 11 | 9 | 0 | 2 | 0 |
| ncsd | 4 | 3 | 0 | 1 | 0 |
| romfs | 6 | 6 | 0 | 0 | 0 |
| smdh | 4 | 4 | 0 | 0 | 0 |

#### 3ds `gpu`

Nintendo 3DS PICA200 GPU: internal registers (command-list ids) and external (ARM11-mapped) registers. Source: 3dbrew GPU/Internal Registers, https://www.3dbrew.org/wiki/GPU/Internal_Registers, and GPU/External Registers, https://www.3dbrew.org/wiki/GPU/External_Registers, raw wikitext retrieved 2026-12-07. Scope: Internal: every register id 0x000-0x2FF of the register list (pica:0xNNNN, as written in GPU command headers), named as the page names it, with the official name in parentheses when the page gives one; ids the page names GPUREG_NNNN are unknown or unused on the page and are kept, since a command list can still write them. External: every address of the Map table by physical address (gpuext:0x104xxxxx; user VA is PA + 0x0EB00000), with the memory fill (PSC0, PSC1), hotspot profiling, LCD framebuffer setup (PDC0, PDC1), transfer engine and command list blocks split into their documented registers; the GPU internal registers mirrored at 0x10401000-0x10401C00 are the pica rows, not repeated. The bit fields of each register are not rows. No 3ds guest in relift yet: every entry is missing.

Status read from: 65 `coverage:` marks.

871 entries: 387 implemented, 51 partial, 134 missing, 299 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| gpu command list (P3D) | 3 | 3 | 0 | 0 | 0 |
| gpu hotspot profiling | 3 | 0 | 0 | 3 | 0 |
| gpu lcd framebuffer setup | 66 | 16 | 12 | 38 | 0 |
| gpu map | 12 | 1 | 2 | 9 | 0 |
| gpu memory fill | 8 | 8 | 0 | 0 | 0 |
| gpu transfer engine | 11 | 9 | 0 | 2 | 0 |
| pica fragment lighting registers | 192 | 106 | 0 | 9 | 77 |
| pica framebuffer registers | 64 | 17 | 4 | 9 | 34 |
| pica geometry pipeline registers | 128 | 58 | 3 | 7 | 60 |
| pica miscellaneous registers | 64 | 1 | 15 | 4 | 44 |
| pica rasterizer registers | 64 | 20 | 6 | 16 | 22 |
| pica shader registers | 96 | 70 | 3 | 3 | 20 |
| pica texturing registers | 128 | 78 | 6 | 9 | 35 |
| pica unknown registers | 32 | 0 | 0 | 25 | 7 |

#### 3ds `ipc`

Nintendo 3DS IPC services and commands an application can reach. Source: 3dbrew service pages (Services API, Services, ErrDisp, Filesystem services, GSP, HID, NS and APT, Config, PTM, DSP, CSND, NDM, AC, Application Manager, Camera, MIC, IR, RO, NWM, DLP, Friend, BOSS, News, HTTP, Socket, SSL, ACT, CECD, NFC, MVD, QTM, MP Services), https://www.3dbrew.org/wiki/Services_API, raw wikitext retrieved 2026-12-07. Scope: Every command of the services a retail application (or homebrew with a normal exheader) can open through srv:, with the fs:USER file and directory session interfaces: srv:, err:f, fs:USER, gsp::Gpu, gsp::Lcd, hid:USER, APT:U, cfg:u, ptm:u, dsp::DSP, csnd:SND, ndm:u, ac:u, am:app, cam:u, y2r:u, mic:u, ir:u, ir:USER, ir:rst, ldr:ro, nwm::UDS, dlp:CLNT, dlp:SRVR, dlp:FKCL, frd:u, boss:U, news:u, http:C, soc:U, ssl:C, act:u, cecd:u, nfc:u, mvd:STD, qtm:u, mp:u. id is service:0xCCCC, the command id (upper 16 bits of the command header; the parameter counts are left out because a handler keys on the command id), or service:Interface:0xCCCC for a session interface; one service:* row per service name (implemented when relift registers the name). A command id the page lists twice (header changed between firmwares) is one row with both names. hid:USER, ptm:u and APT list the commands of the shared handler, including the ones only a privileged sibling may call; APT:A and hid:SPVR get a service:* row only. nfc:u lists the 9.3.0-X command set, not the older numbering. Left out: system-only services (fs:LDR, fs:REG, cfg:s, cfg:i, cfg:nor, ns:*, APT:S commands beyond the shared table, am:sys, am:u, am:net, pm:*, ps:ps, nim:*, boss:P, boss:M, frd:a, frd:n, news:s, act:a, ac:i, cecd:s, cecd:ndm, cam:s, cam:c, cam:q, ptm:sysm, ptm:play, ptm:gets, ptm:sets, hid:QTM, hid:NFC, nfc:m, nfc:p, nfc:s, nfc:dev, soc:P, nwm:: other than UDS, mcu::*, i2c::*, gpio:*, cdc:*, pdn:*, SPI::*, pxi:*, Loader, srv:pm, qtm:s, qtm:sp, qtm:c, l2b:u, mvd's y2r2:u and l2b2:u, mp's internal ports). No 3ds guest in relift yet: every entry is missing.

Status read from: the dispatch table in `runtime/guests/3ds/lcd.c`, the dispatch table in `runtime/guests/3ds/srv.c`, the dispatch table in `runtime/guests/3ds/srv_csnd.c`, the dispatch table in `runtime/guests/3ds/srv_dsp.c`, the dispatch table in `runtime/guests/3ds/srv_fs.c`, the dispatch table in `runtime/guests/3ds/srv_gsp.c`, the dispatch table in `runtime/guests/3ds/srv_hid.c`, 3 dispatch tables in `runtime/guests/3ds/srv_ir.c`, the dispatch table in `runtime/guests/3ds/srv_mic.c`, the dispatch table in `runtime/guests/3ds/srv_ptm.c`; 36 `coverage:` marks.

1227 entries: 197 implemented, 191 partial, 839 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| APT (APT:U, APT:A and APT:S share this table) | 95 | 21 | 13 | 61 | 0 |
| ac:u | 65 | 9 | 0 | 56 | 0 |
| act:u | 35 | 0 | 0 | 35 | 0 |
| am:app | 14 | 0 | 0 | 14 | 0 |
| boss:U | 56 | 5 | 17 | 34 | 0 |
| cam:u | 69 | 0 | 22 | 47 | 0 |
| cecd:u | 23 | 0 | 0 | 23 | 0 |
| cfg:u | 12 | 9 | 2 | 1 | 0 |
| csnd:SND | 13 | 9 | 3 | 1 | 0 |
| dlp:CLNT | 21 | 0 | 0 | 21 | 0 |
| dlp:FKCL | 18 | 0 | 0 | 18 | 0 |
| dlp:SRVR | 17 | 0 | 0 | 17 | 0 |
| dsp::DSP | 34 | 12 | 14 | 8 | 0 |
| err:f (ErrDisp port) | 3 | 0 | 0 | 3 | 0 |
| frd:u | 55 | 0 | 0 | 55 | 0 |
| fs:USER | 137 | 21 | 10 | 106 | 0 |
| fs:USER directory session | 7 | 5 | 0 | 2 | 0 |
| fs:USER file session | 16 | 10 | 3 | 3 | 0 |
| gsp::Gpu | 32 | 17 | 10 | 5 | 0 |
| gsp::Lcd | 22 | 8 | 2 | 12 | 0 |
| hid:USER (one handler for every hid service) | 25 | 10 | 1 | 14 | 0 |
| http:C | 67 | 2 | 0 | 65 | 0 |
| ir:USER | 27 | 1 | 9 | 17 | 0 |
| ir:rst | 10 | 2 | 2 | 6 | 0 |
| ir:u | 19 | 5 | 14 | 0 | 0 |
| ldr:ro | 10 | 0 | 0 | 10 | 0 |
| mic:u | 17 | 12 | 2 | 3 | 0 |
| mp:u | 21 | 0 | 0 | 21 | 0 |
| mvd:STD (New 3DS) | 34 | 1 | 0 | 33 | 0 |
| ndm:u | 24 | 9 | 14 | 1 | 0 |
| news:u | 2 | 0 | 0 | 2 | 0 |
| nfc:u (nfc:u and nfc:m command set, 9.3.0-X and later) | 34 | 0 | 0 | 34 | 0 |
| nwm::UDS | 36 | 1 | 4 | 31 | 0 |
| ptm:u (shared by every ptm service) | 16 | 8 | 0 | 8 | 0 |
| qtm:u (New 3DS) | 7 | 0 | 0 | 7 | 0 |
| soc:U | 40 | 5 | 13 | 22 | 0 |
| srv: (service manager port) | 15 | 10 | 5 | 0 | 0 |
| ssl:C | 33 | 4 | 0 | 29 | 0 |
| y2r:u | 46 | 1 | 31 | 14 | 0 |

#### 3ds `registers`

Nintendo 3DS I/O register blocks (physical addresses). Source: 3dbrew I/O Registers page, https://www.3dbrew.org/wiki/IO_Registers, raw wikitext retrieved 2026-12-07. Scope: One row per physical block in the overview, not per word. GPU words are also tracked in gpu.tsv. These are application reachability notes, not status changes. See GAPS.md for the service owners.

Status read from: 1 `coverage:` marks.

63 entries: 0 implemented, 1 partial, 62 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| ARM11 and ARM9 | 34 | 0 | 0 | 34 | 0 |
| ARM11 and ARM9, New 3DS only | 3 | 0 | 0 | 3 | 0 |
| ARM11-only | 7 | 0 | 1 | 6 | 0 |
| ARM11-only, New 3DS only | 3 | 0 | 0 | 3 | 0 |
| ARM9-only | 16 | 0 | 0 | 16 | 0 |

#### 3ds `svc`

Nintendo 3DS ARM11 kernel supervisor calls (SVCs). Source: 3dbrew SVC page, https://www.3dbrew.org/wiki/SVC, raw wikitext retrieved 2026-12-07. Scope: Every SVC number the page's table lists, 0x01 to 0x7D and 0xFF; numbers the table does not list (0x3F-0x46, 0x5B-0x5F, 0x6E-0x6F, 0x7E-0xFE) have no row. name is the function name of the official wrapper; group is a functional area assigned by relift from the name, followed by the firmwares the page says have the SVC (NF = NATIVE_FIRM, TF = TWL_FIRM). Debugger, process-creation and kernel-state SVCs are listed: an application's exheader SVC mask normally denies them, but homebrew can be granted them. No 3ds guest in relift yet: every entry is missing.

Status read from: 3 `coverage:` marks.

111 entries: 45 implemented, 27 partial, 39 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| cache (NF ARM11, NF ARM9, TF ARM11) | 3 | 3 | 0 | 0 | 0 |
| debug output (NF ARM11) | 1 | 0 | 0 | 1 | 0 |
| debug output (NF ARM11, NF ARM9, TF ARM11) | 3 | 2 | 0 | 1 | 0 |
| debugger (NF ARM11) | 14 | 0 | 1 | 13 | 0 |
| dma (NF ARM11, NF ARM9, TF ARM11) | 4 | 0 | 0 | 4 | 0 |
| handle and wait (NF ARM11) | 1 | 1 | 0 | 0 | 0 |
| handle and wait (NF ARM11, NF ARM9, TF ARM11) | 4 | 4 | 0 | 0 | 0 |
| information (NF ARM11) | 1 | 0 | 1 | 0 | 0 |
| information (NF ARM11, NF ARM9, TF ARM11) | 4 | 2 | 2 | 0 | 0 |
| interrupt (NF ARM11, NF ARM9, TF ARM11) | 2 | 0 | 0 | 2 | 0 |
| ipc (NF ARM11) | 15 | 8 | 7 | 0 | 0 |
| kernel state (NF ARM11) | 2 | 0 | 0 | 2 | 0 |
| kernel state (NF ARM11, NF ARM9) | 1 | 0 | 0 | 1 | 0 |
| kernel state (NF ARM11, NF ARM9, TF ARM11) | 1 | 0 | 0 | 1 | 0 |
| kernel state (NF ARM11, TF ARM11) | 1 | 0 | 0 | 1 | 0 |
| memory (NF ARM11) | 9 | 4 | 3 | 2 | 0 |
| process (NF ARM11) | 8 | 2 | 2 | 4 | 0 |
| process (NF ARM11, NF ARM9, TF ARM11) | 1 | 1 | 0 | 0 | 0 |
| process (NF ARM11, TF ARM11) | 1 | 1 | 0 | 0 | 0 |
| process creation (NF ARM11) | 7 | 1 | 0 | 6 | 0 |
| resource limit (NF ARM11) | 3 | 3 | 0 | 0 | 0 |
| synchronization (NF ARM11, NF ARM9, TF ARM11) | 13 | 6 | 7 | 0 | 0 |
| thread (NF ARM11) | 7 | 2 | 4 | 1 | 0 |
| thread (NF ARM11, NF ARM9, TF ARM11) | 5 | 5 | 0 | 0 | 0 |
<!-- /docgen:output -->

### Dreamcast

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest dreamcast" code=false -->
#### dreamcast `modes`

Sega Dreamcast modes: TA parameter, list, polygon and vertex types, texture formats, TSP/ISP modes, framebuffer formats, Holly interrupts, Maple commands and functions, GD-ROM ATA and packet commands, SH-4 FPU and system modes, AICA modes, DMA paths. Source: Hitachi SH7750 Series Hardware Manual (ADE-602-124E Rev. 6.0; Renesas REJ09B0366-0700 Rev. 7.00) register list; KallistiOS kernel/arch/dreamcast/include, https://github.com/KallistiOS/KallistiOS, commit 5b404a5c58973f7850c97f3d1ef86b5676146c39; flycast core/hw register maps as a second reading of the Sega Holly/PowerVR2/AICA/GD-ROM docs (facts only), https://github.com/flyinghead/flycast, commit a6d31a465173d3b787ad806bd44ffa8a05aa0847. Scope: The TA parameter control word types, the five list types, polygon header types 0-4 and vertex parameter types 0-17, every texture pixel format and layout flag, the TSP blend/filter/shading and ISP depth/cull modes, FB pack modes, the Holly interrupt events KallistiOS names, every Maple command/response and function code, the GD-ROM ATA and SPI packet commands (0x70/0x71 security commands from flycast), the SH-4 FPSCR/SR/MMUCR/CCR modes; SH-4 instruction forms are not enumerated here (they belong to the CPU frontend). No dreamcast guest in relift yet: every entry is missing.

Status read from: 10 `coverage:` marks.

298 entries: 13 implemented, 4 partial, 274 missing, 7 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| aica | 8 | 0 | 0 | 8 | 0 |
| aica.channel | 8 | 0 | 0 | 8 | 0 |
| gdrom.ata | 7 | 0 | 0 | 7 | 0 |
| gdrom.disc | 6 | 0 | 0 | 6 | 0 |
| gdrom.packet | 16 | 0 | 0 | 16 | 0 |
| gdrom.status | 10 | 0 | 0 | 10 | 0 |
| holly.dma | 9 | 0 | 0 | 9 | 0 |
| holly.irq.err | 8 | 0 | 0 | 8 | 0 |
| holly.irq.ext | 4 | 0 | 0 | 4 | 0 |
| holly.irq.nrm | 20 | 0 | 0 | 20 | 0 |
| maple.command | 21 | 0 | 0 | 21 | 0 |
| maple.function | 12 | 0 | 0 | 12 | 0 |
| pvr.framebuffer | 8 | 0 | 0 | 7 | 1 |
| pvr.isp | 18 | 0 | 0 | 18 | 0 |
| pvr.ta.list | 5 | 0 | 0 | 5 | 0 |
| pvr.ta.modvol | 3 | 0 | 0 | 3 | 0 |
| pvr.ta.param | 8 | 0 | 0 | 6 | 2 |
| pvr.ta.poly | 5 | 0 | 0 | 5 | 0 |
| pvr.ta.vertex | 18 | 0 | 0 | 18 | 0 |
| pvr.texture | 17 | 0 | 0 | 16 | 1 |
| pvr.tsp | 21 | 0 | 0 | 21 | 0 |
| pvr.tsp.blend | 16 | 0 | 0 | 16 | 0 |
| pvr.video | 13 | 0 | 0 | 13 | 0 |
| sh4.fpu | 18 | 8 | 4 | 3 | 3 |
| sh4.system | 19 | 5 | 0 | 14 | 0 |

#### dreamcast `registers`

Sega Dreamcast hardware registers: SH-4 on-chip modules, Holly system bus, PowerVR2 CLX2, G1 GD-ROM, AICA, G2. Source: Hitachi SH7750 Series Hardware Manual (ADE-602-124E Rev. 6.0; Renesas REJ09B0366-0700 Rev. 7.00) register list; KallistiOS kernel/arch/dreamcast/include, https://github.com/KallistiOS/KallistiOS, commit 5b404a5c58973f7850c97f3d1ef86b5676146c39; flycast core/hw register maps as a second reading of the Sega Holly/PowerVR2/AICA/GD-ROM docs (facts only), https://github.com/flyinghead/flycast, commit a6d31a465173d3b787ad806bd44ffa8a05aa0847. Scope: Every documented register by physical address (SH-4 modules at their P4 0xFFxxxxxx address: CCN UBC BSC DMAC CPG RTC INTC TMU SCI SCIF H-UDI; Holly SB 0x005F6800-0x005F7CFF; GD-ROM ATA 0x005F7000-0x005F709C; PVR2 0x005F8000; AICA 0x00700000 with one row per channel register of all 64 channels); fog table, palette RAM, TA object list pointers, AICA DSP arrays, the modem and the G2 external area are one row per block; SH7750R-only TMU channels 3-4 and INTPRI registers are left out (the Dreamcast's SH7091 does not have them); NAOMI-only registers are left out. The runtime devices of runtime/guests/dreamcast mark the registers they handle.

Status read from: 5 `coverage:` marks.

1545 entries: 52 implemented, 7 partial, 1486 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| aica.channel | 1152 | 0 | 0 | 1152 | 0 |
| aica.common | 25 | 0 | 0 | 25 | 0 |
| aica.dsp | 8 | 0 | 0 | 8 | 0 |
| aica.dspout | 18 | 0 | 0 | 18 | 0 |
| aica.memory | 1 | 0 | 0 | 1 | 0 |
| aica.rtc | 3 | 0 | 0 | 3 | 0 |
| g1.gdrom | 13 | 0 | 0 | 13 | 0 |
| g2.ext | 1 | 0 | 0 | 1 | 0 |
| g2.modem | 1 | 0 | 0 | 1 | 0 |
| holly.sb.ch2dma | 3 | 0 | 0 | 3 | 0 |
| holly.sb.g1 | 20 | 0 | 0 | 20 | 0 |
| holly.sb.g2 | 50 | 0 | 0 | 50 | 0 |
| holly.sb.intc | 16 | 12 | 0 | 4 | 0 |
| holly.sb.maple | 12 | 0 | 0 | 12 | 0 |
| holly.sb.pvrdma | 11 | 0 | 0 | 11 | 0 |
| holly.sb.sort | 5 | 0 | 0 | 5 | 0 |
| holly.sb.system | 12 | 0 | 0 | 12 | 0 |
| pvr.core | 20 | 0 | 0 | 20 | 0 |
| pvr.fog | 6 | 0 | 0 | 6 | 0 |
| pvr.palette | 1 | 0 | 0 | 1 | 0 |
| pvr.system | 10 | 2 | 0 | 8 | 0 |
| pvr.ta | 15 | 0 | 0 | 15 | 0 |
| pvr.ta.fifo | 3 | 0 | 0 | 3 | 0 |
| pvr.video | 21 | 1 | 3 | 17 | 0 |
| sh4.bsc | 18 | 2 | 0 | 16 | 0 |
| sh4.ccn | 16 | 14 | 0 | 2 | 0 |
| sh4.cpg | 5 | 0 | 0 | 5 | 0 |
| sh4.dmac | 17 | 0 | 0 | 17 | 0 |
| sh4.hudi | 2 | 0 | 0 | 2 | 0 |
| sh4.intc | 5 | 3 | 1 | 1 | 0 |
| sh4.rtc | 16 | 0 | 0 | 16 | 0 |
| sh4.sci | 8 | 0 | 0 | 8 | 0 |
| sh4.scif | 10 | 8 | 2 | 0 | 0 |
| sh4.tmu | 12 | 10 | 1 | 1 | 0 |
| sh4.ubc | 9 | 0 | 0 | 9 | 0 |
<!-- /docgen:output -->

### NES and Famicom

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest nes" code=false -->
#### nes `mappers`

iNES and NES 2.0 mapper numbers documented on the nesdev wiki (planes 0-2), with the board or chip they name. Source: nesdev wiki, https://www.nesdev.org/wiki/Mapper (oldid 24625) (mapper grid) and each mapper's page read through https://www.nesdev.org/w/api.php, retrieved 2026-12-07. Scope: one row per mapper number whose grid cell links a page; group is the grid's icon class (publisher, or status: bootleg, homebrew, duplicate, tools); name is the page's infobox name, its redirect target, or its first sentence. The 240 numbers the grid marks as not yet documented are not rows (the wiki says they may be assigned elsewhere); submappers are not split out. No nes guest in relift yet: every entry is missing.

Status read from: none.

521 entries: 0 implemented, 0 partial, 517 missing, 4 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| plane 0: AGCI | 1 | 0 | 0 | 1 | 0 |
| plane 0: AVE | 3 | 0 | 0 | 3 | 0 |
| plane 0: Active | 1 | 0 | 0 | 1 | 0 |
| plane 0: Bandai | 8 | 0 | 0 | 8 | 0 |
| plane 0: BitCorp | 1 | 0 | 0 | 1 | 0 |
| plane 0: Capcom | 1 | 0 | 0 | 1 | 0 |
| plane 0: CnE | 3 | 0 | 0 | 3 | 0 |
| plane 0: Codemasters | 3 | 0 | 0 | 3 | 0 |
| plane 0: Color Dreams | 2 | 0 | 0 | 2 | 0 |
| plane 0: Cony | 1 | 0 | 0 | 1 | 0 |
| plane 0: Daou | 1 | 0 | 0 | 1 | 0 |
| plane 0: Front | 3 | 0 | 0 | 3 | 0 |
| plane 0: Irem | 5 | 0 | 0 | 5 | 0 |
| plane 0: Irem AVE | 1 | 0 | 0 | 1 | 0 |
| plane 0: JYCompany | 5 | 0 | 0 | 5 | 0 |
| plane 0: Jaleco | 6 | 0 | 0 | 6 | 0 |
| plane 0: Kaiser | 4 | 0 | 0 | 4 | 0 |
| plane 0: Konami | 9 | 0 | 0 | 9 | 0 |
| plane 0: NT | 3 | 0 | 0 | 3 | 0 |
| plane 0: Namco | 7 | 0 | 0 | 7 | 0 |
| plane 0: Nanjing | 1 | 0 | 0 | 1 | 0 |
| plane 0: Nichibutsu | 1 | 0 | 0 | 1 | 0 |
| plane 0: Nintendo | 16 | 0 | 0 | 16 | 0 |
| plane 0: Ntdec | 7 | 0 | 0 | 7 | 0 |
| plane 0: Racermate | 1 | 0 | 0 | 1 | 0 |
| plane 0: Rare | 2 | 0 | 0 | 2 | 0 |
| plane 0: Realtec | 1 | 0 | 0 | 1 | 0 |
| plane 0: Sachen | 13 | 0 | 0 | 13 | 0 |
| plane 0: Subor | 2 | 0 | 0 | 2 | 0 |
| plane 0: Sunsoft | 6 | 0 | 0 | 6 | 0 |
| plane 0: Supertone | 4 | 0 | 0 | 4 | 0 |
| plane 0: THQ | 1 | 0 | 0 | 1 | 0 |
| plane 0: TXC | 7 | 0 | 0 | 7 | 0 |
| plane 0: Taito | 5 | 0 | 0 | 5 | 0 |
| plane 0: Tengen | 2 | 0 | 0 | 2 | 0 |
| plane 0: Waixing | 15 | 0 | 0 | 15 | 0 |
| plane 0: Whirlwind Manu | 2 | 0 | 0 | 2 | 0 |
| plane 0: Zemina | 1 | 0 | 0 | 1 | 0 |
| plane 0: bootleg MMC3-based boards | 8 | 0 | 0 | 8 | 0 |
| plane 0: bootleg boards (not MMC3) | 41 | 0 | 0 | 41 | 0 |
| plane 0: duplicate number (assigned by mistake) | 22 | 0 | 0 | 22 | 0 |
| plane 0: homebrew boards | 6 | 0 | 0 | 6 | 0 |
| plane 0: reserved | 1 | 0 | 0 | 0 | 1 |
| plane 0: reserved for tools and emulators | 3 | 0 | 0 | 0 | 3 |
| plane 0: unknown manufacturer | 18 | 0 | 0 | 18 | 0 |
| plane 1: AVE | 2 | 0 | 0 | 2 | 0 |
| plane 1: Bandai | 1 | 0 | 0 | 1 | 0 |
| plane 1: BitCorp | 2 | 0 | 0 | 2 | 0 |
| plane 1: Cony | 1 | 0 | 0 | 1 | 0 |
| plane 1: GoldenKey | 1 | 0 | 0 | 1 | 0 |
| plane 1: Hengge | 1 | 0 | 0 | 1 | 0 |
| plane 1: JYCompany | 25 | 0 | 0 | 25 | 0 |
| plane 1: Kaiser | 9 | 0 | 0 | 9 | 0 |
| plane 1: Konami | 1 | 0 | 0 | 1 | 0 |
| plane 1: Lexibook | 3 | 0 | 0 | 3 | 0 |
| plane 1: Milowork | 1 | 0 | 0 | 1 | 0 |
| plane 1: Mindkids | 1 | 0 | 0 | 1 | 0 |
| plane 1: NT | 3 | 0 | 0 | 3 | 0 |
| plane 1: Ntdec | 7 | 0 | 0 | 7 | 0 |
| plane 1: RCM | 1 | 0 | 0 | 1 | 0 |
| plane 1: Realtec | 8 | 0 | 0 | 8 | 0 |
| plane 1: Sachen | 2 | 0 | 0 | 2 | 0 |
| plane 1: Subor | 2 | 0 | 0 | 2 | 0 |
| plane 1: TXC | 3 | 0 | 0 | 3 | 0 |
| plane 1: Waixing | 1 | 0 | 0 | 1 | 0 |
| plane 1: Whirlwind Manu | 3 | 0 | 0 | 3 | 0 |
| plane 1: bootleg MMC3-based boards | 38 | 0 | 0 | 38 | 0 |
| plane 1: bootleg boards (not MMC3) | 70 | 0 | 0 | 70 | 0 |
| plane 1: duplicate number (assigned by mistake) | 2 | 0 | 0 | 2 | 0 |
| plane 1: homebrew boards | 11 | 0 | 0 | 11 | 0 |
| plane 1: unknown manufacturer | 13 | 0 | 0 | 13 | 0 |
| plane 2: ABL | 1 | 0 | 0 | 1 | 0 |
| plane 2: Bung | 1 | 0 | 0 | 1 | 0 |
| plane 2: Daou | 1 | 0 | 0 | 1 | 0 |
| plane 2: JYCompany | 2 | 0 | 0 | 2 | 0 |
| plane 2: Jncota | 2 | 0 | 0 | 2 | 0 |
| plane 2: Jungletac | 1 | 0 | 0 | 1 | 0 |
| plane 2: Kaiser | 4 | 0 | 0 | 4 | 0 |
| plane 2: Konami | 1 | 0 | 0 | 1 | 0 |
| plane 2: Nanjing | 1 | 0 | 0 | 1 | 0 |
| plane 2: Nintendo | 1 | 0 | 0 | 1 | 0 |
| plane 2: Ntdec | 1 | 0 | 0 | 1 | 0 |
| plane 2: Rinco | 1 | 0 | 0 | 1 | 0 |
| plane 2: Sachen | 4 | 0 | 0 | 4 | 0 |
| plane 2: Subor | 3 | 0 | 0 | 3 | 0 |
| plane 2: Taito | 1 | 0 | 0 | 1 | 0 |
| plane 2: Venus | 1 | 0 | 0 | 1 | 0 |
| plane 2: Waixing | 3 | 0 | 0 | 3 | 0 |
| plane 2: Whirlwind Manu | 2 | 0 | 0 | 2 | 0 |
| plane 2: bootleg MMC3-based boards | 1 | 0 | 0 | 1 | 0 |
| plane 2: bootleg boards (not MMC3) | 16 | 0 | 0 | 16 | 0 |
| plane 2: homebrew boards | 2 | 0 | 0 | 2 | 0 |
| plane 2: unknown manufacturer | 5 | 0 | 0 | 5 | 0 |

#### nes `modes`

NES and Famicom behaviors: CPU features and unofficial opcodes, memory map, DMA, PPU behaviors, APU channels and units, region timings, expansion audio chips, systems and file formats, input devices. Source: nesdev wiki, https://www.nesdev.org/wiki/CPU_unofficial_opcodes (oldid 23975), https://www.nesdev.org/wiki/CPU_memory_map (oldid 24447), https://www.nesdev.org/wiki/PPU_registers (oldid 24601), https://www.nesdev.org/wiki/PPU_rendering, https://www.nesdev.org/wiki/PPU_scrolling, https://www.nesdev.org/wiki/APU (oldid 24458), https://www.nesdev.org/wiki/Cycle_reference_chart (oldid 24433), https://www.nesdev.org/wiki/DMA, https://www.nesdev.org/wiki/Category:Expansion_audio, https://www.nesdev.org/wiki/Input_devices, retrieved 2026-12-07. Scope: observable behaviors one row each; unofficial opcodes one row per mnemonic with its opcodes (105 opcodes); per-register detail is in registers.tsv and per-board detail in mappers.tsv. No nes guest in relift yet: every entry is missing.

Status read from: none.

149 entries: 0 implemented, 0 partial, 149 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| APU (2A03) | 16 | 0 | 0 | 16 | 0 |
| CPU (2A03 6502 core) | 8 | 0 | 0 | 8 | 0 |
| CPU memory map | 5 | 0 | 0 | 5 | 0 |
| CPU unofficial opcodes | 21 | 0 | 0 | 21 | 0 |
| DMA | 4 | 0 | 0 | 4 | 0 |
| Expansion audio | 10 | 0 | 0 | 10 | 0 |
| Input and I/O devices | 39 | 0 | 0 | 39 | 0 |
| PPU (2C02) | 32 | 0 | 0 | 32 | 0 |
| Region timings | 6 | 0 | 0 | 6 | 0 |
| Systems and formats | 8 | 0 | 0 | 8 | 0 |

#### nes `registers`

NES and Famicom CPU-visible registers: PPU $2000-$2007, 2A03 APU and I/O $4000-$4017, 2A03 test and timer registers $4018-$401F, Famicom Disk System $4020-$4097. Source: nesdev wiki, https://www.nesdev.org/wiki/PPU_registers (oldid 24601), https://www.nesdev.org/wiki/2A03 (oldid 24459), https://www.nesdev.org/wiki/CPU_Test_Mode (oldid 21837), https://www.nesdev.org/wiki/RP2A03_Programmable_Interval_Timer, https://www.nesdev.org/wiki/Family_Computer_Disk_System (oldid 24640), https://www.nesdev.org/wiki/FDS_audio, retrieved 2026-12-07. Scope: one row per register address as the pages list it (one row for the FDS wavetable RAM range $4040-$407F); mirrors ($2008-$3FFF) are not rows; mapper registers ($4020-$FFFF on cartridges) differ per board and are covered by mappers.tsv; expansion audio chips are in modes.tsv; $401B is not documented. No nes guest in relift yet: every entry is missing.

Status read from: none.

69 entries: 0 implemented, 0 partial, 67 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 2A03 APU and I/O | 3 | 0 | 0 | 3 | 0 |
| 2A03 DMC | 4 | 0 | 0 | 4 | 0 |
| 2A03 Noise | 4 | 0 | 0 | 3 | 1 |
| 2A03 OAM DMA | 1 | 0 | 0 | 1 | 0 |
| 2A03 Pulse 1 | 4 | 0 | 0 | 4 | 0 |
| 2A03 Pulse 2 | 4 | 0 | 0 | 4 | 0 |
| 2A03 Triangle | 4 | 0 | 0 | 3 | 1 |
| 2A03 interval timer (disconnected) | 4 | 0 | 0 | 4 | 0 |
| 2A03 test mode (pin 30) | 3 | 0 | 0 | 3 | 0 |
| FDS RAM adapter | 11 | 0 | 0 | 11 | 0 |
| FDS audio | 19 | 0 | 0 | 19 | 0 |
| PPU | 8 | 0 | 0 | 8 | 0 |
<!-- /docgen:output -->

### SNES and Super Famicom

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest snes" code=false -->
#### snes `apu`

SNES audio unit: SPC700 (S-SMP) I/O registers $F0-$FF and the S-DSP registers by index. Source: fullsnes (nocash), https://problemkaputt.de/fullsnes.htm, retrieved 2026-12-07 (SNES APU Memory and I/O Map). Scope: Every S-SMP I/O port $00F0-$00FF (smp:) and every S-DSP register 00h-7Fh with a function (dsp:), the per-voice block expanded for voices 0-7 and FIR0-FIR7 at x Fh; the unused DSP bytes (xAh, xBh, xEh, 1Dh: plain RAM) and the read-only mirrors 80h-FFh are left out; the main-CPU side ports $2140-$2143 are in registers.tsv. No snes guest in relift yet: every entry is missing.

Status read from: none.

119 entries: 0 implemented, 0 partial, 119 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| dsp.echo | 14 | 0 | 0 | 14 | 0 |
| dsp.global | 9 | 0 | 0 | 9 | 0 |
| dsp.voice0 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice1 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice2 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice3 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice4 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice5 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice6 | 10 | 0 | 0 | 10 | 0 |
| dsp.voice7 | 10 | 0 | 0 | 10 | 0 |
| smp.io | 16 | 0 | 0 | 16 | 0 |

#### snes `coprocessors`

SNES cartridge enhancement chips: one row per chip, then each chip's SNES-side I/O registers and, for the pre-programmed uPD77C25 chips, their command set. Source: fullsnes (nocash), https://problemkaputt.de/fullsnes.htm, retrieved 2026-12-07 (SNES Cart SA-1 I/O Map, GSU-n I/O Map, CX4 I/O Ports, DSP-n/ST010/ST011 registers and BIOS Functions, ST018, OBC1, S-DD1, SPC7110, S-RTC, Super Gameboy). Scope: Chip rows (chip:) for SA-1, GSU-1/MC1, GSU-2, CX4, DSP-1/1A, DSP-1B, DSP-2..4, ST010, ST011, ST018, OBC1, S-DD1, SPC7110 (+RTC-4513), S-RTC and the Super Game Boy ICD2; register rows keyed <chip>:<address> as fullsnes lists them (a 16-bit GSU register pair and a multi-byte CX4 field are one row at its first address; SA-1 BRF expanded to 16 bytes; SGB player ports expanded); DSP-n DR/SR have no fixed address (board-dependent mapping) and are keyed :dr/:sr; DSP-n/ST010/ST011 commands are <chip>:cmd:<n>, without mirrors and entries fullsnes marks unused or unknown (ST011 '?', DSP4 'xxh'). Left out: the chips' own instruction sets (GSU, CX4, uPD77C25, ARM), the ST018 ARM-side ports, undocumented SA-1 $2261/$2262, mirrors and unknown/unused CX4 ranges; MSU-1 is homebrew, not hardware, and Satellaview, X-Band, Nintendo Power, Sufami Turbo, cheat devices and copiers are add-ons, not enhancement chips. No snes guest in relift yet: every entry is missing.

Status read from: none.

303 entries: 0 implemented, 0 partial, 303 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| cx4 | 1 | 0 | 0 | 1 | 0 |
| cx4.io | 16 | 0 | 0 | 16 | 0 |
| dsp1.cmd | 30 | 0 | 0 | 30 | 0 |
| dsp1.io | 2 | 0 | 0 | 2 | 0 |
| dsp2.cmd | 9 | 0 | 0 | 9 | 0 |
| dsp2.io | 2 | 0 | 0 | 2 | 0 |
| dsp3.cmd | 11 | 0 | 0 | 11 | 0 |
| dsp3.io | 2 | 0 | 0 | 2 | 0 |
| dsp4.cmd | 2 | 0 | 0 | 2 | 0 |
| dsp4.io | 2 | 0 | 0 | 2 | 0 |
| dspn | 5 | 0 | 0 | 5 | 0 |
| gsu | 2 | 0 | 0 | 2 | 0 |
| gsu.io | 28 | 0 | 0 | 28 | 0 |
| obc1 | 1 | 0 | 0 | 1 | 0 |
| obc1.io | 8 | 0 | 0 | 8 | 0 |
| sa1 | 1 | 0 | 0 | 1 | 0 |
| sa1.read | 15 | 0 | 0 | 15 | 0 |
| sa1.write | 69 | 0 | 0 | 69 | 0 |
| sdd1 | 1 | 0 | 0 | 1 | 0 |
| sdd1.io | 8 | 0 | 0 | 8 | 0 |
| sgb | 1 | 0 | 0 | 1 | 0 |
| sgb.io | 11 | 0 | 0 | 11 | 0 |
| spc7110 | 2 | 0 | 0 | 2 | 0 |
| spc7110.io | 44 | 0 | 0 | 44 | 0 |
| spc7110.rtc | 3 | 0 | 0 | 3 | 0 |
| srtc | 1 | 0 | 0 | 1 | 0 |
| srtc.io | 2 | 0 | 0 | 2 | 0 |
| st010.cmd | 9 | 0 | 0 | 9 | 0 |
| st010.io | 3 | 0 | 0 | 3 | 0 |
| st011.cmd | 3 | 0 | 0 | 3 | 0 |
| st011.io | 3 | 0 | 0 | 3 | 0 |
| st018 | 1 | 0 | 0 | 1 | 0 |
| st018.io | 3 | 0 | 0 | 3 | 0 |
| st01x | 2 | 0 | 0 | 2 | 0 |

#### snes `modes`

SNES modes and features: BG modes 0-7, mode 7, sprites, hires/interlace, windows, color math, mosaic, DMA/HDMA modes, 65C816 CPU features and interrupts, cartridge mappings, controllers, SPC700 and S-DSP features. Source: fullsnes (nocash), https://problemkaputt.de/fullsnes.htm, retrieved 2026-12-07 (SNES PPU, DMA, Timings, Controllers, Cartridges and APU chapters); SNESdev wiki, https://snes.nesdev.org/wiki/, retrieved 2026-12-07. Scope: One row per mode or feature a lifted game can select through the registers (not per bit), with short keys; enhancement chips are in coprocessors.tsv; rare add-on controllers (Twin Tap, Miracle Piano, X-Band keyboard, NTT Data Pad, etc.) and add-ons (Satellaview, Turbo File, copiers) are left out. No snes guest in relift yet: every entry is missing.

Status read from: 2 `coverage:` marks.

110 entries: 6 implemented, 0 partial, 104 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| apu | 15 | 0 | 0 | 15 | 0 |
| cart | 8 | 6 | 0 | 2 | 0 |
| controllers | 5 | 0 | 0 | 5 | 0 |
| cpu | 19 | 0 | 0 | 19 | 0 |
| dma.hdma | 5 | 0 | 0 | 5 | 0 |
| dma.mode | 5 | 0 | 0 | 5 | 0 |
| dma.unit | 8 | 0 | 0 | 8 | 0 |
| ppu.bg | 7 | 0 | 0 | 7 | 0 |
| ppu.bgmode | 8 | 0 | 0 | 8 | 0 |
| ppu.colormath | 5 | 0 | 0 | 5 | 0 |
| ppu.display | 7 | 0 | 0 | 7 | 0 |
| ppu.misc | 3 | 0 | 0 | 3 | 0 |
| ppu.mode7 | 6 | 0 | 0 | 6 | 0 |
| ppu.obj | 4 | 0 | 0 | 4 | 0 |
| ppu.window | 5 | 0 | 0 | 5 | 0 |

#### snes `registers`

SNES main-CPU address space registers: PPU $2100-$213F, APU ports $2140-$2143, WRAM port $2180-$2183, joypad $4016/$4017, 5A22 CPU $4200-$421F and the 8 DMA channels $43x0-$43xF. Source: fullsnes (nocash), https://problemkaputt.de/fullsnes.htm, retrieved 2026-12-07 (SNES I/O Map); names cross-checked with the SNESdev wiki, https://snes.nesdev.org/wiki/MMIO_register_table (MMIO_register_table/PPU oldid 1437, /MMIO oldid 1438, /DMA oldid 943). Scope: One row per register address as the fullsnes I/O map lists it; a write-twice register is one row; $4016 is one row for its write (JOYWR) and read (JOYA) halves; the DMA block is expanded per channel (x = 0..7) with $43xB and its mirror $43xF; mirrors ($2144-$217F APU ports), open-bus gaps ($420E-$420F, $43xC-$43xE) and expansion/cartridge areas are left out (cartridge chips are in coprocessors.tsv). No snes guest in relift yet: every entry is missing.

Status read from: none.

208 entries: 0 implemented, 0 partial, 208 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| apu.ports | 4 | 0 | 0 | 4 | 0 |
| cpu.joypad | 2 | 0 | 0 | 2 | 0 |
| cpu.read | 16 | 0 | 0 | 16 | 0 |
| cpu.write | 14 | 0 | 0 | 14 | 0 |
| dma.ch0 | 13 | 0 | 0 | 13 | 0 |
| dma.ch1 | 13 | 0 | 0 | 13 | 0 |
| dma.ch2 | 13 | 0 | 0 | 13 | 0 |
| dma.ch3 | 13 | 0 | 0 | 13 | 0 |
| dma.ch4 | 13 | 0 | 0 | 13 | 0 |
| dma.ch5 | 13 | 0 | 0 | 13 | 0 |
| dma.ch6 | 13 | 0 | 0 | 13 | 0 |
| dma.ch7 | 13 | 0 | 0 | 13 | 0 |
| ppu.read | 12 | 0 | 0 | 12 | 0 |
| ppu.write | 52 | 0 | 0 | 52 | 0 |
| wram | 4 | 0 | 0 | 4 | 0 |
<!-- /docgen:output -->

### Genesis and Mega Drive

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest genesis" code=false -->
#### genesis `modes`

Mega Drive / Genesis modes and behaviors: VDP register fields, and the sections of the hardware reference pages (display, sprites, DMA, debug port, Z80, sound, I/O ports, peripherals, ROM header, cartridge). Source: plutiedev, https://plutiedev.com/vdp-registers (Last-Modified 21 Aug 2021), https://plutiedev.com/mirror/kabuto-hardware-notes (Last-Modified 23 May 2021), https://plutiedev.com/hardware-issues (Last-Modified 21 Aug 2021), https://plutiedev.com/screen-resolution (Last-Modified 21 Aug 2021), https://plutiedev.com/shadow-highlight (Last-Modified 21 Aug 2021), https://plutiedev.com/layer-priority (Last-Modified 21 Aug 2021), https://plutiedev.com/sprite-table (Last-Modified 21 Aug 2021), https://plutiedev.com/dma-transfer (Last-Modified 21 Aug 2021), https://plutiedev.com/vdp-debug (Last-Modified 21 Aug 2021), https://plutiedev.com/io-ports (Last-Modified 21 Aug 2021), https://plutiedev.com/controllers (Last-Modified 21 Aug 2021), https://plutiedev.com/mouse (Last-Modified 21 Aug 2021), https://plutiedev.com/sega-multitap (Last-Modified 21 Aug 2021), https://plutiedev.com/ea-multitap (Last-Modified 21 Aug 2021), https://plutiedev.com/saturn-keyboard (Last-Modified 21 Aug 2021), https://plutiedev.com/ten-key-pad (Last-Modified 21 Aug 2021), https://plutiedev.com/printer (Last-Modified 21 Aug 2021), https://plutiedev.com/peripheral-id (Last-Modified 21 Aug 2021), https://plutiedev.com/using-the-z80 (Last-Modified 18 Jun 2022), https://plutiedev.com/psg (Last-Modified 21 Aug 2021), https://plutiedev.com/rom-header (Last-Modified 21 Aug 2021), https://plutiedev.com/cartridge-slot (Last-Modified 21 Aug 2021), https://plutiedev.com/saving-sram (Last-Modified 21 Aug 2021), https://plutiedev.com/beyond-4mb (Last-Modified 21 Aug 2021), https://plutiedev.com/a130xx-usage (Last-Modified 21 Aug 2021), https://plutiedev.com/io-pinout (Last-Modified 16 Oct 2026); Sega Retro, https://segaretro.org/Sega_Mega_Drive/Interrupts (Wayback snapshot 20230918081113); pages fetched 2026-12-07; KTJ Dragon, traced Mega Anser Ten Key Pad schematic and readout, https://ktjdragon.com/nb/misc/atari_megaanser (2022-09-20). Scope: one row per bit field of each VDP register (plutiedev's register reference) and one per section heading of the listed reference pages (id = page slug and heading; tutorial sections, 'Iwis says' remarks and footnotes are left out; each peripheral page is one row). The 68000 and Z80 instruction sets and exception vectors are not tabled: no fetched page lists them. The Mega-CD (Sega CD) and 32X add-ons are out of scope: their address ranges ($400000-$9FFFFF, $A12000-$A120FF, $A130EC 'MARS', $A15100+) and chips are not listed. No genesis guest in relift yet: every entry is missing.

Status read from: 28 `coverage:` marks.

256 entries: 203 implemented, 18 partial, 30 missing, 5 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Cartridge banking | 4 | 4 | 0 | 0 | 0 |
| Cartridge slot | 10 | 3 | 0 | 7 | 0 |
| Controllers | 12 | 10 | 0 | 2 | 0 |
| DMA | 5 | 5 | 0 | 0 | 0 |
| EA multitap | 3 | 3 | 0 | 0 | 0 |
| Hardware issues | 30 | 15 | 1 | 10 | 4 |
| I/O pinout | 3 | 3 | 0 | 0 | 0 |
| I/O ports | 6 | 2 | 4 | 0 | 0 |
| Interrupts | 3 | 3 | 0 | 0 | 0 |
| Kabuto hardware notes | 43 | 27 | 8 | 8 | 0 |
| Layer priority | 2 | 2 | 0 | 0 | 0 |
| Mouse | 6 | 6 | 0 | 0 | 0 |
| PSG | 5 | 5 | 0 | 0 | 0 |
| Peripheral ID | 3 | 1 | 2 | 0 | 0 |
| Printer | 8 | 6 | 1 | 1 | 0 |
| ROM header | 16 | 16 | 0 | 0 | 0 |
| SRAM | 5 | 4 | 0 | 1 | 0 |
| Saturn keyboard | 6 | 5 | 0 | 0 | 1 |
| Screen resolution | 4 | 4 | 0 | 0 | 0 |
| Sega multitap | 7 | 7 | 0 | 0 | 0 |
| Shadow and highlight | 3 | 3 | 0 | 0 | 0 |
| Sprite table | 6 | 6 | 0 | 0 | 0 |
| Ten Key Pad | 3 | 3 | 0 | 0 | 0 |
| VDP debug port | 8 | 5 | 2 | 1 | 0 |
| VDP register fields | 51 | 51 | 0 | 0 | 0 |
| Z80 | 4 | 4 | 0 | 0 | 0 |

#### genesis `registers`

Mega Drive / Genesis registers: VDP registers, status and control commands, the 68000 memory map with the I/O, Z80, TMSS and cartridge registers, VDP memories. Source: Sega Retro, https://segaretro.org/Sega_Mega_Drive/VDP_registers (Wayback snapshot 20240205224224), https://segaretro.org/Sega_Mega_Drive/Memory_map (Wayback snapshot 20231223160247), https://segaretro.org/Sega_Mega_Drive/Technical_specifications (Wayback snapshot 20240103135930); plutiedev, https://plutiedev.com/vdp-registers (Last-Modified 21 Aug 2021), https://plutiedev.com/vdp-commands (Last-Modified 21 Aug 2021), https://plutiedev.com/using-the-z80 (Last-Modified 18 Jun 2022), https://plutiedev.com/psg (Last-Modified 21 Aug 2021); pages fetched 2026-12-07. Scope: every VDP register 0x00-0x17 (Sega Retro's table, names from plutiedev where it has them), the status register, the ten control commands, every non-reserved row of the Sega Retro memory map (id = start address), the VDP memories, and the Z80 RAM, bank window and PSG port; reserved ranges are not rows. The Z80 side address map and the unused VDP registers' bit layouts are only as detailed as these pages. Sound chips are in sound.tsv and behaviors in modes.tsv. The Mega-CD (Sega CD) and 32X add-ons are out of scope: their address ranges ($400000-$9FFFFF, $A12000-$A120FF, $A130EC 'MARS', $A15100+) and chips are not listed. No genesis guest in relift yet: every entry is missing.

Status read from: 4 `coverage:` marks.

85 entries: 74 implemented, 9 partial, 1 missing, 1 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| 68000 memory map | 3 | 3 | 0 | 0 | 0 |
| I/O | 16 | 7 | 9 | 0 | 0 |
| VDP control commands | 10 | 10 | 0 | 0 | 0 |
| VDP memory | 4 | 4 | 0 | 0 | 0 |
| VDP ports | 11 | 11 | 0 | 0 | 0 |
| VDP register | 24 | 23 | 0 | 0 | 1 |
| Z80 memory map | 3 | 3 | 0 | 0 | 0 |
| cartridge registers | 11 | 11 | 0 | 0 | 0 |
| system | 3 | 2 | 0 | 1 | 0 |

#### genesis `sound`

Mega Drive / Genesis sound registers: YM2612 ports and registers by bank, PSG. Source: plutiedev, https://plutiedev.com/ym2612-registers (Last-Modified 05 Jan 2023), https://plutiedev.com/psg (Last-Modified 21 Aug 2021), https://plutiedev.com/hardware-issues (Last-Modified 21 Aug 2021); pages fetched 2026-12-07. Scope: every YM2612 register of plutiedev's register reference, expanded per channel and operator exactly as its tables list them (bank 0 holds channels 1-3 and the global registers, bank 1 channels 4-6), the four ports, the status register, the PSG port and the PSG sections of its page; the undocumented test registers ($21, $2C) are not on that page and are not listed. Chip behaviors are in modes.tsv. The Mega-CD (Sega CD) and 32X add-ons are out of scope: their address ranges ($400000-$9FFFFF, $A12000-$A120FF, $A130EC 'MARS', $A15100+) and chips are not listed. No genesis guest in relift yet: every entry is missing.

Status read from: 2 `coverage:` marks.

216 entries: 215 implemented, 1 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| PSG | 5 | 5 | 0 | 0 | 0 |
| YM2612 bank 0 channel | 12 | 12 | 0 | 0 | 0 |
| YM2612 bank 0 channel 3 special mode | 6 | 6 | 0 | 0 | 0 |
| YM2612 bank 0 operator | 84 | 84 | 0 | 0 | 0 |
| YM2612 bank 1 channel | 12 | 12 | 0 | 0 | 0 |
| YM2612 bank 1 operator | 84 | 84 | 0 | 0 | 0 |
| YM2612 global | 8 | 7 | 1 | 0 | 0 |
| YM2612 ports | 5 | 5 | 0 | 0 | 0 |
<!-- /docgen:output -->

### Sega CD and Mega-CD

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest segacd" code=false -->
#### segacd `bios`

Sega CD / Mega-CD BIOS calls, boot handoff and callback entries. Source: Sega Mega-CD BIOS Manual, https://segaretro.org/images/archive/4/44/20190509114241%21MCDBios.pdf; Sega-CD Technical Bulletins, https://segaretro.org/images/2/2e/Sega-CD_Technical_Bulletins.pdf; numeric selectors and community entries from Megadev, https://github.com/drojaazu/megadev/tree/7a7246c14b845ad2f1bd3c7d73afb04cf67d83ef. Scope: documented selectors, fixed jump entries, boot handoffs and callback/vector stubs; community findings are separate from the Sega ABI. Data/target fields with no callable entry, undocumented selectors, and authentication internals are excluded. BIOS calls require behavior tests through lifted ROM code.

Status read from: 0 entries with a `coverage-test:` mark; code with no test is partial.

188 entries: 0 implemented, 0 partial, 188 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Backup RAM selectors | 9 | 0 | 0 | 9 | 0 |
| Boot handoff | 3 | 0 | 0 | 3 | 0 |
| CD-BIOS selectors | 42 | 0 | 0 | 42 | 0 |
| Community CD-BIOS selectors | 1 | 0 | 0 | 1 | 0 |
| Community Main CPU utilities | 49 | 0 | 0 | 49 | 0 |
| Disc boot selectors | 6 | 0 | 0 | 6 | 0 |
| Main CPU boot entries | 13 | 0 | 0 | 13 | 0 |
| Main CPU callbacks | 1 | 0 | 0 | 1 | 0 |
| Main CPU system entries | 3 | 0 | 0 | 3 | 0 |
| Main CPU vector stubs | 20 | 0 | 0 | 20 | 0 |
| Sub CPU callbacks | 4 | 0 | 0 | 4 | 0 |
| Sub CPU jump entries | 5 | 0 | 0 | 5 | 0 |
| Sub CPU vector stubs | 32 | 0 | 0 | 32 | 0 |

#### segacd `commands`

Sega CD / Mega-CD CD drive (CDD) commands, requests and status codes. Source: ares md/mcd/cdd.cpp and cdc.cpp, https://github.com/ares-emulator/ares (commit 0b928930af4cc59ed99e942996f0d3c815379388), MiSTer megacd.h command list, https://raw.githubusercontent.com/pepasjc/Main_MiSTer/refs/heads/master/support/megacd/megacd.h; command byte positions per the manual, Sega Mega-CD Hardware Manual (VER 1.0, 1991/10/14), https://segaretro.org/images/5/51/Mega-CD_Hardware_Manual.pdf, section 3-6; pages fetched 2026-12-24. Scope: the thirteen defined values of the first command nibble, the seven request kinds of command 2 (byte 3) and the fifteen status codes of the first status nibble. The reserved command value 5 is not a row. The drive's mechanical behavior (seek time, laser tracking) is not a spec entry. Track cue BCD and end status: JVC X’Eye Technical Manual, section 4-2-1, printed pages 22–23, https://consolemods.org/wiki/images/b/b0/JVC_X%27Eye_Technical_Manual.pdf; Main_MiSTer, support/megacd/megacdd.cpp, 0d894524ef78f4253a69269f9c1c3711840bd929 (cue seek/play response and end position). Sega CD devices exist with tests and no guest uses them yet.

Status read from: 2 dispatch tables in `runtime/guests/segacd/cdd.c`; 2 `coverage:` marks.

35 entries: 30 implemented, 3 partial, 2 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CDD command | 13 | 10 | 3 | 0 | 0 |
| CDD request | 7 | 7 | 0 | 0 | 0 |
| CDD status code | 15 | 13 | 0 | 2 | 0 |

#### segacd `formats`

Sega CD / Mega-CD disc inputs: the image containers, the CUE sheet keywords, the ISO 9660 structures and the Mega-CD system ID (boot header) that the formats crate reads. Source: Sega Retro, ROM header, Mega-CD section, https://segaretro.org/ROM_header (retrieved 2026-12-25); Sega, Mega-CD Disc Format Specifications, https://segaretro.org/images/a/a5/Mega-CD_Disc_Format_Specifications.pdf (search result retrieved 2026-12-25); ECMA-119, Volume and file structure of CD-ROM (ISO 9660), https://www.ecma-international.org/publications-and-standards/standards/ecma-119/ (6th edition page retrieved 2026-12-25); CDRWIN cue sheet keywords (FILE, TRACK, INDEX, PREGAP, POSTGAP) as used by the rcue crate 0.1.3; CHD v5 CD track metadata as read by the chd crate 0.4.0. Scope: One row per system ID field of the Sega Retro Mega-CD table that the crate decodes, per ISO 9660 structure used to find files, per CUE keyword and track mode, and per image container. Audio-only CD text, CD+G sub-code and multi-session TOCs are left out: Mega-CD software does not use them. The security block that follows the system ID is not a row: relift never reads or ships it.

Status read from: 7 `coverage:` marks.

24 entries: 24 implemented, 0 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CUE sheet | 7 | 7 | 0 | 0 | 0 |
| ISO 9660 | 3 | 3 | 0 | 0 | 0 |
| Images | 3 | 3 | 0 | 0 | 0 |
| System ID | 11 | 11 | 0 | 0 | 0 |

#### segacd `modes`

Sega CD / Mega-CD modes and behaviors: Word RAM modes, memory map windows, interrupts, the graphics ASIC (stamps, priority), the CDC, CDD, CD-DA and the PCM chip. Source: Sega Mega-CD Hardware Manual (VER 1.0, 1991/10/14), https://segaretro.org/images/5/51/Mega-CD_Hardware_Manual.pdf; MegaDrive Wiki, Mega CD Docs: Memory Map, http://md.railgun.works/index.php?title=Mega_CD_Docs%3AMemory_Map (oldid 913); ares md/mcd/*.cpp, https://github.com/ares-emulator/ares (commit 0b928930af4cc59ed99e942996f0d3c815379388, for behaviors the manual leaves open); pages fetched 2026-12-24. Scope: one row per mode, window or behavior of the hardware manual's mapping, register and ASIC chapters: both Word RAM modes and their windows, the PRG-RAM window, backup RAM, the six sub CPU interrupt levels, the timer, stop watch and communication registers, the stamp renderer's sizes, priority modes and rotations, the CDC device destinations, the CDD and CD-DA behaviors and the PCM chip behaviors. Cartridge and boot ROM system modes are rows because they change the main map. CD formats (sector layouts, TOC, sub-code encoding) are not listed: they belong to the disc, not to this hardware. Sega CD devices exist with tests and no guest uses them yet.

Status read from: the dispatch table in `runtime/guests/segacd/cdc.c`; 31 `coverage:` marks.

86 entries: 81 implemented, 3 partial, 0 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CD drive and audio | 14 | 11 | 2 | 0 | 1 |
| CDC and CD data path | 12 | 11 | 0 | 0 | 1 |
| Graphics ASIC | 18 | 17 | 1 | 0 | 0 |
| Interrupts, timer and communication | 14 | 14 | 0 | 0 | 0 |
| RF5C164 PCM | 7 | 7 | 0 | 0 | 0 |
| Word RAM and memory map | 21 | 21 | 0 | 0 | 0 |

#### segacd `registers`

Sega CD / Mega-CD registers: the gate array on the main side ($A12000-$A1202F) and the sub side ($FF8000-$FF81FF), the graphics ASIC, the RF5C164 PCM chip and the LC8951 CDC register file. Source: Sega Mega-CD Hardware Manual (VER 1.0, 1991/10/14), https://segaretro.org/images/5/51/Mega-CD_Hardware_Manual.pdf; MegaDrive Wiki, Mega CD Docs: Memory Map, http://md.railgun.works/index.php?title=Mega_CD_Docs%3AMemory_Map (oldid 913); PCM and CDC register names from the same manual, ares md/mcd/cdc.cpp, https://github.com/ares-emulator/ares (commit 0b928930af4cc59ed99e942996f0d3c815379388); pages fetched 2026-12-24. Scope: every word of the main side registers $A12000-$A1202F (id = address), every word of the sub side registers $FF8000-$FF8068 plus the sub-code buffer, the nine PCM registers of the chip, the address read-back and the wave window, and the sixteen CDC register addresses (read and write names share a row). Reserved ranges ($A1200A on the main side, $FF806A-$FF80FE, $FF8180-$FF81FE) are not rows. Bit layouts are rows of modes.tsv only where relift models the behavior. The Mega Drive's own registers and the 32X are in the genesis folder or out of scope. Sega CD devices exist with tests and no guest uses them yet.

Status read from: 2 dispatch tables in `runtime/guests/segacd/cdc.c`, the dispatch table in `runtime/guests/segacd/pcm.c`; 8 `coverage:` marks.

104 entries: 101 implemented, 3 partial, 0 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CDD | 12 | 12 | 0 | 0 | 0 |
| Font conversion | 6 | 6 | 0 | 0 | 0 |
| Graphics ASIC | 8 | 8 | 0 | 0 | 0 |
| LC8951 CDC | 16 | 13 | 3 | 0 | 0 |
| Main side gate array $A12000 | 23 | 23 | 0 | 0 | 0 |
| RF5C164 PCM | 11 | 11 | 0 | 0 | 0 |
| Sub side gate array $FF8000 | 26 | 26 | 0 | 0 | 0 |
| Sub-code | 2 | 2 | 0 | 0 | 0 |
<!-- /docgen:output -->

### Saturn

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest saturn" code=false -->
#### saturn `modes`

Sega Saturn modes: VDP1 commands and draw modes, VDP2 screen modes, scroll planes and color modes, SMPC commands, CD block commands, SCU DMA, interrupts and DSP operations, SCSP slot modes, dual SH-2 behaviours. Source: the Sega manuals of registers.tsv (ST-013-R3, ST-058-R2, ST-097-R5, ST-169-R1, ST-077-R2, Sega Retro, retrieved 2026-12-07) and the SH7604 Hardware Manual; CD block commands: erings Saturn CD Block Firmware Reference (CDB-106) and MPEG notes, https://github.com/user-none/erings/tree/96dc7d323314e8feb6126c0a6151ffb45d39753c/docs/cdblock, retrieved 2026-12-07. Scope: observable behaviours one row each; per-register detail is in registers.tsv; SMPC commands are parsed from ST-169 (the NetLink commands 0x0A/0x0B are not in that manual and left out); CD block commands are the CDB-106 firmware dispatch table with the MPEG card commands listed one by one ($FF is a debug echo); SCU interrupt ids follow the IST bit order. No saturn guest in relift yet: every entry is missing.

Status read from: none.

489 entries: 0 implemented, 0 partial, 489 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CD block | 9 | 0 | 0 | 9 | 0 |
| CD block MPEG commands | 25 | 0 | 0 | 25 | 0 |
| CD block commands | 48 | 0 | 0 | 48 | 0 |
| CD block interrupts | 14 | 0 | 0 | 14 | 0 |
| Dual SH-2 | 23 | 0 | 0 | 23 | 0 |
| SCSP slots and functions | 41 | 0 | 0 | 41 | 0 |
| SCU | 6 | 0 | 0 | 6 | 0 |
| SCU DMA | 20 | 0 | 0 | 20 | 0 |
| SCU DSP | 17 | 0 | 0 | 17 | 0 |
| SCU DSP operation command | 21 | 0 | 0 | 21 | 0 |
| SCU interrupts | 17 | 0 | 0 | 17 | 0 |
| SMPC | 15 | 0 | 0 | 15 | 0 |
| SMPC commands | 16 | 0 | 0 | 16 | 0 |
| VDP1 color calculation | 7 | 0 | 0 | 7 | 0 |
| VDP1 color modes | 6 | 0 | 0 | 6 | 0 |
| VDP1 command list jumps | 8 | 0 | 0 | 8 | 0 |
| VDP1 command options | 4 | 0 | 0 | 4 | 0 |
| VDP1 commands | 10 | 0 | 0 | 10 | 0 |
| VDP1 draw mode | 9 | 0 | 0 | 9 | 0 |
| VDP1 frame buffer | 18 | 0 | 0 | 18 | 0 |
| VDP2 TV modes | 19 | 0 | 0 | 19 | 0 |
| VDP2 color modes | 18 | 0 | 0 | 18 | 0 |
| VDP2 memory | 9 | 0 | 0 | 9 | 0 |
| VDP2 priority and color calculation | 19 | 0 | 0 | 19 | 0 |
| VDP2 rotation | 18 | 0 | 0 | 18 | 0 |
| VDP2 scroll effects | 10 | 0 | 0 | 10 | 0 |
| VDP2 scroll formats | 23 | 0 | 0 | 23 | 0 |
| VDP2 scroll screens | 10 | 0 | 0 | 10 | 0 |
| VDP2 sprite data | 20 | 0 | 0 | 20 | 0 |
| VDP2 windows | 9 | 0 | 0 | 9 | 0 |

#### saturn `registers`

Sega Saturn registers: VDP1, VDP2, SCU, SMPC, SCSP, CD block host interface and the SH-2 on-chip modules. Source: Sega VDP1 User's Manual ST-013-R3-061694 (https://segaretro.org/images/8/8b/ST-013-R3-061694.pdf), VDP2 User's Manual ST-058-R2-060194 (https://segaretro.org/images/c/c1/ST-058-R2-060194.pdf), SCU User's Manual ST-097-R5-072694 (https://segaretro.org/images/8/8b/ST-097-R5-072694.pdf), SMPC User's Manual ST-169-R1-072694 (https://segaretro.org/images/9/9b/ST-169-R1-072694.pdf), Saturn SCSP User's Manual ST-077-R2-052594 (https://segaretro.org/images/2/2f/ST-077-R2-052594.pdf), Hitachi SH7604 Hardware Manual (https://segaretro.org/images/2/2c/SH7604_Hardware_Manual.pdf), all from Sega Retro, retrieved 2026-12-07; CD block: Yabause wiki CDBlock, https://wiki.yabause.org/index.php5?title=CDBlock (oldid 5672), retrieved 2026-12-07. Scope: every register of the six chips at its SH-2 cache-through address (VDP1 0x25D00000, VDP2 0x25F80000, SCU 0x25FE0000, SMPC 0x20100000 odd bytes, SCSP 0x25B00000, CD block 0x25890000; SH-2 on-chip 0xFFFFFE00-0xFFFFFFFF, one set per CPU), one row per register word; SCSP slot registers are one row per slot and word (32 x 12) and the SCSP DSP arrays one row each; the 68000's view of the SCSP (0x100000) and register mirrors are not listed; VDP2 addresses 0x0C and 0xFE are reserved and left out; the CD block's own SH-1 side is out of scope (relift would replace it at the host command level). No saturn guest in relift yet: every entry is missing.

Status read from: none.

727 entries: 0 implemented, 0 partial, 727 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| CD block | 9 | 0 | 0 | 9 | 0 |
| SCSP | 29 | 0 | 0 | 29 | 0 |
| SCSP slot 0 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 1 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 10 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 11 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 12 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 13 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 14 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 15 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 16 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 17 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 18 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 19 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 2 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 20 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 21 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 22 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 23 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 24 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 25 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 26 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 27 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 28 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 29 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 3 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 30 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 31 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 4 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 5 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 6 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 7 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 8 | 12 | 0 | 0 | 12 | 0 |
| SCSP slot 9 | 12 | 0 | 0 | 12 | 0 |
| SCU | 35 | 0 | 0 | 35 | 0 |
| SH-2 BSC | 7 | 0 | 0 | 7 | 0 |
| SH-2 Cache | 1 | 0 | 0 | 1 | 0 |
| SH-2 DIVU | 6 | 0 | 0 | 6 | 0 |
| SH-2 DMAC | 13 | 0 | 0 | 13 | 0 |
| SH-2 FRT | 7 | 0 | 0 | 7 | 0 |
| SH-2 INTC | 8 | 0 | 0 | 8 | 0 |
| SH-2 Power-down | 1 | 0 | 0 | 1 | 0 |
| SH-2 SCI | 6 | 0 | 0 | 6 | 0 |
| SH-2 UBC | 15 | 0 | 0 | 15 | 0 |
| SH-2 WDT | 3 | 0 | 0 | 3 | 0 |
| SH-2 system | 2 | 0 | 0 | 2 | 0 |
| SMPC | 48 | 0 | 0 | 48 | 0 |
| VDP1 | 11 | 0 | 0 | 11 | 0 |
| VDP2 | 142 | 0 | 0 | 142 | 0 |
<!-- /docgen:output -->

### PlayStation 4

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest orbis" code=false -->
#### orbis `formats`

PlayStation 4 application and package formats. Source: psdevwiki PS4 SELF File Format (GFDL-1.2; interface facts only), https://www.psdevwiki.com/ps4/SELF_File_Format, retrieved 2026-12-25; FreeBSD ELF definitions (BSD-2-Clause), https://github.com/freebsd/freebsd-src/tree/cf678cafceedbc4029c506edec5c6f793ea26655/sys/sys; LibOrbisPkg (LGPL-3.0; format names and facts only), https://github.com/maxton/LibOrbisPkg/tree/643477263b2644e0803e0f58b8726ea4e3f3b7d4. Scope: Publicly described PS4 application executables, metadata and distribution formats. No source establishes an exhaustive inventory across retail revisions. Relift accepts decrypted input by design; encrypted SELF, package data and PFS stay in the count as missing. PS5-specific metadata does not apply to this PS4 table.

Status read from: 9 `coverage:` marks; 15 entries with a `coverage-test:` mark; code with no test is partial.

22 entries: 15 implemented, 0 partial, 7 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| container | 3 | 1 | 0 | 2 | 0 |
| elf | 10 | 10 | 0 | 0 | 0 |
| nid | 3 | 3 | 0 | 0 | 0 |
| package | 5 | 0 | 0 | 5 | 0 |
| param | 1 | 1 | 0 | 0 | 0 |

#### orbis `gpu-isa`

PlayStation 4 GPU shader instructions (AMD GCN, Sea Islands). Source: AMD Sea Islands Series Instruction Set Architecture, Reference Guide, Revision 1.3, December 2013, https://docs.amd.com/v/u/en-US/sea-islands-instruction-set-architecture_0 (read from the mirror https://github.com/olvaffe/gpu-docs/blob/dcb1305b139f1d2dfffb6159012453a0d48401b3/amd-open-gpu-docs/AMD_Sea_Islands_Instruction_Set_Architecture1.pdf, retrieved 2026-12-07). Scope: The PS4 GPU's shader ISA: GCN 1.1 (Sea Islands; that the console GPU matches this document exactly is not confirmed by a public Sony source). One row per opcode listed in chapter 13 (Microcode Formats). id is <encoding>:<opcode hex>, group is the encoding (sop2, sopk, sop1, sopc, sopp, smrd, vop2, vop1, vopc, vop3, vintrp, ds, mubuf, mtbuf, mimg, flat; exp has no opcode field and is the single row exp). vopc rows are expanded from the document's compare families (OP16/OP8 times base). vop3 rows are the opcodes 256 and up that chapter 13 lists, which include the VOP3 forms of VOP2 and VOP1; the VOP3 forms of the VOPC opcodes (vop3 0-255 = vopc opcode) are not repeated. Reserved opcodes are left out. Gnm/GNMX, PM4 packets and GPU registers are left out (no public Sony spec). The straight-line PS4 path measures architectural results, not issue timing or hardware NOP delays.

Status read from: 8 `coverage:` marks.

987 entries: 269 implemented, 229 partial, 489 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| ds | 140 | 1 | 0 | 139 | 0 |
| exp | 1 | 0 | 0 | 1 | 0 |
| flat | 46 | 0 | 0 | 46 | 0 |
| mimg | 92 | 0 | 0 | 92 | 0 |
| mtbuf | 8 | 0 | 0 | 8 | 0 |
| mubuf | 56 | 0 | 26 | 30 | 0 |
| smrd | 13 | 0 | 5 | 8 | 0 |
| sop1 | 48 | 35 | 8 | 5 | 0 |
| sop2 | 43 | 42 | 0 | 1 | 0 |
| sopc | 17 | 16 | 0 | 1 | 0 |
| sopk | 20 | 14 | 2 | 4 | 0 |
| sopp | 26 | 3 | 0 | 23 | 0 |
| vintrp | 3 | 0 | 0 | 3 | 0 |
| vop1 | 65 | 22 | 1 | 42 | 0 |
| vop2 | 50 | 29 | 11 | 10 | 0 |
| vop3 | 163 | 75 | 16 | 72 | 0 |
| vopc | 196 | 32 | 160 | 4 | 0 |

#### orbis `syscalls`

PlayStation 4 kernel syscalls (FreeBSD 9 base plus Sony syscalls). Source: psdevwiki PS4 Syscalls (GFDL 1.2), facts only, https://www.psdevwiki.com/ps4/Syscalls (wikitext read 2026-12-07; revision id not readable behind the site's bot check); FreeBSD 9.1 sys/kern/syscalls.master, https://github.com/freebsd/freebsd-src/blob/releng/9.1/sys/kern/syscalls.master at eec2228f5545242471ebda48e26e79eb85156ee5, retrieved 2026-12-07. Scope: The PS4 kernel syscall numbers. id is the syscall number in decimal. group freebsd: the FreeBSD 9.1 base, every number syscalls.master marks STD, NOSTD or NOPROTO (names as sys_<name>; COMPAT, COMPAT4, COMPAT7, OBSOL, UNIMPL and the lkmnosys slots 210-219 are left out: the wiki says the PS4 disables the compatibility syscalls; the wiki does not list which other FreeBSD calls Sony removed, so all native ones are kept). group sony: every row of the wiki's custom-syscall list (99-141, 379, 532-679), which replaces the FreeBSD entry at the same number. Firmware: all firmwares the wiki covers; syscalls that exist only in a firmware range ([X, Y) in the wiki, ids 537 574 575 576 577 578 579 580 581 582 583 584 644) are kept; syscalls the wiki says always return ENOSYS on retail are n/a in notes.tsv. Prototypes are not recorded. No ps4 guest in relift yet: every entry is missing.

Status read from: 13 `coverage:` marks.

536 entries: 49 implemented, 78 partial, 407 missing, 2 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| freebsd | 380 | 41 | 74 | 265 | 0 |
| sony | 156 | 8 | 4 | 142 | 2 |
<!-- /docgen:output -->

### PlayStation 5

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest ps5" code=false -->
#### ps5 `audio`

Legacy PS5 libSceAudioOut function exports (firmware 13.60). Source: orbdata measurements (Unlicense; NID facts only), https://raw.githubusercontent.com/orbkit-dev/orbdata/6fc5a31e6d0040c5b523c4a38c14b276bbaacb62/measured/ps5/libSceAudioOut/core.json; relift's HLE name registry (MIT). Scope: 77 defined function exports in the libSceAudioOut namespace of the measured module, one row per NID. This is not a whole-console audio inventory. AudioOut2, Audio3d, AudioIn, decoding and other audio modules remain unmeasured.

Status read from: 1 `coverage:` marks; 5 entries with a `coverage-test:` mark; code with no test is partial.

77 entries: 0 implemented, 6 partial, 71 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| libSceAudioOut | 77 | 0 | 6 | 71 | 0 |

#### ps5 `exports`

PlayStation 5 firmware 13.60 function exports by library namespace. Source: https://github.com/orbkit-dev/orbdata/tree/8ae46faa555b8ed32c384b4e7059694747d5f60d measured/ps5/*/core.json and names/ps5 (Unlicense); relift HLE spellings (MIT). Scope: All function NIDs in every measured namespace except libSceAudioOut (audio.tsv). Objects, imports and other firmware versions are not functions in this census. See export-notes.md.

Status read from: 43 `coverage:` marks; 51 entries with a `coverage-test:` mark; code with no test is partial.

5405 entries: 0 implemented, 462 partial, 4943 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| libSceAgc | 248 | 0 | 133 | 115 | 0 |
| libSceAgcDriver | 119 | 0 | 8 | 111 | 0 |
| libSceAppContent | 32 | 0 | 8 | 24 | 0 |
| libSceAppInstUtil | 173 | 0 | 0 | 173 | 0 |
| libSceAudiodec | 9 | 0 | 0 | 9 | 0 |
| libSceBgft | 82 | 0 | 0 | 82 | 0 |
| libSceCamera | 93 | 0 | 0 | 93 | 0 |
| libSceCommonDialog | 28 | 0 | 1 | 27 | 0 |
| libSceErrorDialog | 8 | 0 | 6 | 2 | 0 |
| libSceGnmDriver | 168 | 0 | 0 | 168 | 0 |
| libSceHttp | 115 | 0 | 1 | 114 | 0 |
| libSceIme | 61 | 0 | 3 | 58 | 0 |
| libSceImeDialog | 14 | 0 | 4 | 10 | 0 |
| libSceJpegDec | 6 | 0 | 0 | 6 | 0 |
| libSceJpegEnc | 4 | 0 | 0 | 4 | 0 |
| libSceKeyboard | 22 | 0 | 0 | 22 | 0 |
| libSceMouse | 25 | 0 | 0 | 25 | 0 |
| libSceMsgDialog | 10 | 0 | 0 | 10 | 0 |
| libSceNet | 233 | 0 | 6 | 227 | 0 |
| libSceNetCtl | 57 | 0 | 6 | 51 | 0 |
| libSceNpManager | 535 | 0 | 10 | 525 | 0 |
| libSceNpTrophy | 110 | 0 | 0 | 110 | 0 |
| libScePad | 212 | 0 | 17 | 195 | 0 |
| libScePngDec | 6 | 0 | 0 | 6 | 0 |
| libScePngEnc | 4 | 0 | 0 | 4 | 0 |
| libSceRandom | 1 | 0 | 1 | 0 | 0 |
| libSceRegMgr | 86 | 0 | 0 | 86 | 0 |
| libSceRtc | 47 | 0 | 16 | 31 | 0 |
| libSceSaveData | 123 | 0 | 0 | 123 | 0 |
| libSceScreenShot | 12 | 0 | 0 | 12 | 0 |
| libSceSsl | 57 | 0 | 2 | 55 | 0 |
| libSceSysCore | 87 | 0 | 0 | 87 | 0 |
| libSceSysUtil | 24 | 0 | 0 | 24 | 0 |
| libSceSysmodule | 19 | 0 | 3 | 16 | 0 |
| libSceSystemService | 116 | 0 | 10 | 106 | 0 |
| libSceUsbd | 63 | 0 | 0 | 63 | 0 |
| libSceUserService | 651 | 0 | 14 | 637 | 0 |
| libSceVideoOut | 226 | 0 | 17 | 209 | 0 |
| libSceZlib | 5 | 0 | 0 | 5 | 0 |
| libkernel | 1511 | 0 | 196 | 1315 | 0 |
| libkernel_devtoollog | 3 | 0 | 0 | 3 | 0 |

#### ps5 `formats`

PlayStation 5 application and package formats. Source: PS5 Developer Wiki Param.json (GFDL-1.2; filename facts only), https://www.psdevwiki.com/ps5/Param.json; LibProsperoPKG (GPL-3.0-or-later; README format names only), https://github.com/SvenGDK/LibProsperoPKG/tree/748eabf1b7d17819528cabf367d8e27109d8fce3. Scope: Publicly documented application container and metadata structures plus the x86-64 ELF baseline. Inclusion of a generic ELF type does not assert that Sony uses it. Reserved values are not entries. Public sources do not establish an exhaustive retail inventory. Encrypted SELF, protected packages and unsupported filesystem layers count as missing, as on PS4.

Status read from: 6 `coverage:` marks; 64 entries with a `coverage-test:` mark; code with no test is partial.

165 entries: 53 implemented, 27 partial, 85 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| dynamic | 76 | 42 | 13 | 21 | 0 |
| elf | 8 | 3 | 4 | 1 | 0 |
| metadata | 4 | 0 | 2 | 2 | 0 |
| package | 12 | 0 | 0 | 12 | 0 |
| program | 18 | 4 | 6 | 8 | 0 |
| relocation | 41 | 2 | 2 | 37 | 0 |
| self | 6 | 2 | 0 | 4 | 0 |

#### ps5 `input`

Standard PS5 DualSense input and output surfaces. Source: Sony, DualSense wireless controller and CFI-ZCT1W instruction manual (playstation.com/en-us/accessories/dualsense-wireless-controller/); API and wire facts: github.com/WujekFoliarz/duaLib at 03bad1bea2a36561b520846776f2a07ced6773e0, src/include/duaLib.h (MIT); github.com/orbkit-dev/orbdata at 6fc5a31e6d0040c5b523c4a38c14b276bbaacb62, measured/ps5/libScePad (Unlicense). Scope: 27 relift-defined surfaces grouped from Sony's standard DualSense manual and public pad interface facts, not an official Sony total; excludes DualSense Edge, licensed accessories, third-party peripherals and host-device transport

Status read from: 1 `coverage:` marks.

27 entries: 11 implemented, 11 partial, 5 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| Analog input | 5 | 3 | 2 | 0 | 0 |
| Audio | 2 | 0 | 0 | 2 | 0 |
| Digital input | 8 | 6 | 0 | 2 | 0 |
| Feedback | 5 | 0 | 4 | 1 | 0 |
| Library | 3 | 2 | 1 | 0 | 0 |
| State | 4 | 0 | 4 | 0 | 0 |

#### ps5 `isa`

PlayStation 5 GPU shader instruction profile. Source: AMD RDNA ISA, September 2020, §§12.7, 12.12, chapter 13, https://gpuopen.com/download/RDNA_Shader_ISA_25September2020.pdf; LLVM 23.1.1 gfx1010 and gfx1013 disassembly.. Scope: GFX10.1 profile, not a claim that PS5 equals a specific LLVM CPU. Shared XML base IDs retain rdna2 groups; legacy MAC/MAD replace their fused aliases. Excludes unverified DOT, packed image, BVH, MSAA, CSUB and ADDTID extensions. Includes S_ATC_PROBE and S_ATC_PROBE_BUFFER as unimplemented. Variants count once. LLVM ISDOpcodes.h FMAD specifies separate rounding; Mesa d31140da86c68e665afb20119f9248beab56c65b aco_ir.h:140 specifies flushing for all four MAD/MAC forms; AMD specifies flushing explicitly for MAD. CLAMP and OMOD are refused.

Status read from: 2 `coverage:` marks.

1438 entries: 473 implemented, 436 partial, 529 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| rdna2.ds | 123 | 0 | 0 | 123 | 0 |
| rdna2.exp | 1 | 0 | 1 | 0 | 0 |
| rdna2.flat | 54 | 0 | 0 | 54 | 0 |
| rdna2.global | 54 | 25 | 13 | 16 | 0 |
| rdna2.mimg | 109 | 5 | 0 | 104 | 0 |
| rdna2.mtbuf | 16 | 0 | 0 | 16 | 0 |
| rdna2.mubuf | 74 | 31 | 0 | 43 | 0 |
| rdna2.scratch | 22 | 0 | 0 | 22 | 0 |
| rdna2.smem | 16 | 12 | 0 | 4 | 0 |
| rdna2.sop1 | 65 | 56 | 0 | 9 | 0 |
| rdna2.sop2 | 51 | 51 | 0 | 0 | 0 |
| rdna2.sopc | 18 | 18 | 0 | 0 | 0 |
| rdna2.sopk | 27 | 21 | 0 | 6 | 0 |
| rdna2.sopp | 36 | 19 | 0 | 17 | 0 |
| rdna2.vintrp | 3 | 3 | 0 | 0 | 0 |
| rdna2.vop1 | 81 | 14 | 30 | 37 | 0 |
| rdna2.vop2 | 48 | 6 | 32 | 10 | 0 |
| rdna2.vop3 | 428 | 172 | 191 | 65 | 0 |
| rdna2.vop3p | 22 | 19 | 0 | 3 | 0 |
| rdna2.vopc | 190 | 21 | 169 | 0 | 0 |

#### ps5 `libraries`

PlayStation 5 system libraries (SceSysModule list). Source: psdevwiki PS5 Libraries (GFDL 1.2), facts only, https://www.psdevwiki.com/ps5/Libraries (wikitext read 2026-12-07; revision id not readable behind the site's bot check). Scope: One row per valid library name in the cited SceSysModule list. Repeated names share a row; the libSce and other groups distinguish Sony libraries from bundled third-party libraries. This is a module inventory, not a function-export inventory. A partly implemented module is not counted as implemented; the table does not infer coverage from the functions known or used by a program.

Status read from: 17 `coverage:` marks.

245 entries: 0 implemented, 22 partial, 223 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| libSce | 241 | 0 | 22 | 219 | 0 |
| other | 4 | 0 | 0 | 4 | 0 |

#### ps5 `syscalls`

PlayStation 5 kernel syscalls (FreeBSD 11 base plus Sony syscalls). Source: psdevwiki PS5 Syscalls (GFDL 1.2), facts only, https://www.psdevwiki.com/ps5/Syscalls (wikitext read 2026-12-07; revision id not readable behind the site's bot check); group test against FreeBSD 11.0 sys/kern/syscalls.master, https://github.com/freebsd/freebsd-src/blob/releng/11.0/sys/kern/syscalls.master at 8d2708de5d6112a492744d367cfdfb8fd219227a, retrieved 2026-12-07. Scope: The PS5 kernel syscall numbers from the wiki's table (PS5 kernel: FreeBSD 11.0 base, built by the wiki from usermode code execution and kernel dumps). id is the syscall number in decimal; name is the wiki's PS5 name (its PS4 name column is not recorded). group freebsd: numbers below 532, and numbers 532 and up whose name is a FreeBSD 11.0 syscall (the PS5 puts FreeBSD 10/11 additions such as accept4, pipe2 and ppoll after the Sony range); group sony: the Sony numbers shared with the PS4 (99-141, 379) and every other number 532 and up. Every number the wiki lists, firmware not separated (the wiki marks some as ?5.00? and above or 03.00.00.33 and above; slots the wiki marks obsolete, compat-only, sys_numberNNN or obs_ are n/a in notes.tsv). Numbers the wiki lists with no name (723 724 725 728 729 730 731 732 733) are left out. Prototypes are not recorded. No ps5 guest in relift yet: every entry is missing.

Status read from: 13 `coverage:` marks.

725 entries: 50 implemented, 86 partial, 349 missing, 240 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| freebsd | 542 | 42 | 82 | 197 | 221 |
| sony | 183 | 8 | 4 | 152 | 19 |
<!-- /docgen:output -->

### Xbox One

<!-- docgen:output crate=relift-coverage bin=relift-coverage args="guest xboxone" code=false -->
#### xboxone `isa`

Xbox One CPU and GPU instruction sets (AMD Jaguar x86-64 extensions, AMD GCN Sea Islands). Source: Software Optimization Guide for AMD Family 16h Processors, publication 52128, Revision 1.1, March 2013, https://support.amd.com/TechDocs/52128_16h_Software_Opt_Guide.zip (read from the mirror https://yurichev.com/mirrors/AMD/SOG_16h_52128_PUB_Rev1_1.pdf, retrieved 2026-12-07), section 2.1; AMD Sea Islands Series Instruction Set Architecture, Reference Guide, Revision 1.3, December 2013, https://docs.amd.com/v/u/en-US/sea-islands-instruction-set-architecture_0 (read from the mirror https://github.com/olvaffe/gpu-docs/blob/dcb1305b139f1d2dfffb6159012453a0d48401b3/amd-open-gpu-docs/AMD_Sea_Islands_Instruction_Set_Architecture1.pdf, retrieved 2026-12-07). Scope: CPU and GPU ISA only. CPU: the Jaguar (AMD Family 16h) x86-64 instruction subsets the guide lists as supported, one row per extension (id x86:<extension>; group x86-64.base, x86-64.simd or x86-64.misc); AMD-V (virtualization) is left out because game code cannot use it. Individual x86 instructions are not listed. GPU: the GCN 1.1 (Sea Islands) shader instructions, one row per opcode in the ISA guide's chapter 13 (id <encoding>:<opcode hex>, group gcn.<encoding>; vopc expanded from the compare families; VOP3 forms of VOPC opcodes not repeated; reserved opcodes and the opcode-less exp encoding's fields left out, exp is one row). That the Xbox One GPU matches this document exactly is not confirmed by a public Microsoft source. The OS and graphics interfaces (GameOS system libraries, D3D12.X / D3D11.X, the hypervisor boundary) have no public spec yet and are not listed. No xboxone guest in relift yet: every entry is missing.

Status read from: none.

1006 entries: 0 implemented, 0 partial, 1006 missing, 0 n/a.

| Group | Entries | Implemented | Partial | Missing | n/a |
|---|---:|---:|---:|---:|---:|
| gcn.ds | 140 | 0 | 0 | 140 | 0 |
| gcn.exp | 1 | 0 | 0 | 1 | 0 |
| gcn.flat | 46 | 0 | 0 | 46 | 0 |
| gcn.mimg | 92 | 0 | 0 | 92 | 0 |
| gcn.mtbuf | 8 | 0 | 0 | 8 | 0 |
| gcn.mubuf | 56 | 0 | 0 | 56 | 0 |
| gcn.smrd | 13 | 0 | 0 | 13 | 0 |
| gcn.sop1 | 48 | 0 | 0 | 48 | 0 |
| gcn.sop2 | 43 | 0 | 0 | 43 | 0 |
| gcn.sopc | 17 | 0 | 0 | 17 | 0 |
| gcn.sopk | 20 | 0 | 0 | 20 | 0 |
| gcn.sopp | 26 | 0 | 0 | 26 | 0 |
| gcn.vintrp | 3 | 0 | 0 | 3 | 0 |
| gcn.vop1 | 65 | 0 | 0 | 65 | 0 |
| gcn.vop2 | 50 | 0 | 0 | 50 | 0 |
| gcn.vop3 | 163 | 0 | 0 | 163 | 0 |
| gcn.vopc | 196 | 0 | 0 | 196 | 0 |
| x86-64.base | 2 | 0 | 0 | 2 | 0 |
| x86-64.misc | 7 | 0 | 0 | 7 | 0 |
| x86-64.simd | 10 | 0 | 0 | 10 | 0 |
<!-- /docgen:output -->
