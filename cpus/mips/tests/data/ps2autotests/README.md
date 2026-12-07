# ps2autotests hardware results

The `.expected` files here are the output a PlayStation 2 console printed
for the test programs of ps2autotests
(github.com/unknownbrackets/ps2autotests, commit
`97469ffbed8631277b94e28d01dabd702aa97ef3`, `tests/cpu/<group>/`), copied
unchanged under the project's license (`LICENSE.md`). They are the
hardware oracle of the R5900 tests: `tests/r5900_fpu.rs` runs each test
program's instruction sequences through the lifted templates on the IR
interpreter and compares every value with the console's.

| Folder | ps2autotests group |
|---|---|
| `ee_fpu/` | `tests/cpu/ee_fpu` (COP1), run by `r5900_fpu.rs` |
| `vu0_macro/` | `tests/cpu/vu0_macro` (VU0 macro mode), run by `r5900_vu0.rs` |
| `vu_upper/` | `tests/vu/upper` (VU micro mode; its basic clip cases run as VCLIPw in macro mode) |
