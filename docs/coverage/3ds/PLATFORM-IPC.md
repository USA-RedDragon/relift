# Nintendo 3DS launch profile queries

The runtime launches 3DSX and bare decrypted CXI executables without a game
card and reports an Old 3DS hardware profile.

| Command | Request header | Reply header | Reply words after header |
| --- | --- | --- | --- |
| [fs:USER CardSlotIsInserted](https://www.3dbrew.org/wiki/FS:CardSlotIsInserted) | `0x08210000` | `0x08210080` | `0, 0` (success, no card) |
| [APT GetTargetPlatform](https://www.3dbrew.org/wiki/APT:GetTargetPlatform) | `0x01010000` | `0x01010080` | `0, 0` (success, Old 3DS) |

`CardSlotIsInserted` does not model a cartridge or an exheader permission
check. `GetTargetPlatform` agrees with `CheckNew3DS` on `APT:U`, `APT:A`, and
`APT:S`; these queries do not add a New 3DS profile or title launch overrides.