# New 3DS service gaps

Relift reads the New 3DS system-mode field in an NCCH extended header but has no selectable New 3DS runtime profile. The runtime reports Old 3DS through APT and PTM. No existing profile exposes `qtm:u` or `mvd:STD`; all their rows remain missing. Exposing them requires a working New 3DS launch and a separate running Old 3DS refusal check.

## `qtm:u`

[3dbrew's QTM service table](https://3dbrew.org/wiki/QTM_Services) lists the New 3DS ports, their shared session limit, the commands and the camera-in-use result. [libctru's QTM wrappers](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services/qtm.c) establish request packing and output types, not service-side errors or physical behavior.

| Rows | Why missing |
|---|---|
| `*` | No New 3DS service profile or QTM-wide session accounting. |
| `0001`, `0002` | Packet shapes and camera contention are documented; tracking, prediction and no-face behavior are not established. Azahar leaves both handlers unimplemented. |
| `0003`–`0005` | Manual IR-LED command signatures are available, but ownership, reset, result precedence and actual LED effects are not established. |
| `0006` | libctru reads bit zero of the output; [3dbrew's NS CFA notes](https://3dbrew.org/wiki/NS_CFA#qtm_black_list) describe observed flags and entries but do not establish the complete lookup for this command across versions. |

## `mvd:STD`

[3dbrew's MVD service table](https://3dbrew.org/wiki/MVD_Services) and [libctru's MVD wrappers](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services/mvd.c) describe the single-session port, IPC packets and normal client call order; a client wrapper does not establish decoder behavior.

| Rows | Why missing |
|---|---|
| `*` | No New 3DS service profile or exclusive session. |
| `0004` | The [command page](https://3dbrew.org/wiki/MVDSTD:CalculateImageSize) specifies independent dimension clamps at 1920, two bytes per pixel for types 2 and 6, four for 0x1006, and service-side break for other types. The calculation cannot yet be reached through a New 3DS service profile. |
| `0003` | [Work-buffer sizing](https://3dbrew.org/wiki/MVDSTD:CalculateWorkBufSize) provides subcalculations and an example, not the full frame-size and level behavior. |
| `0001`, `0002`, `001D`, `001E` | Initialization, shutdown and configuration copy have a documented wire path, not complete transition and error behavior. |
| `0008`–`000A`, `001A`, `001F`, `0021` | Require video decode, rendering, conversion or output-buffer lifetime evidence beyond the packet layout and normal caller order. |
| `0005`–`0007`, `000B`–`0019`, `001B`, `001C`, `0020` | Unknown fields, effects or status meanings remain; no success-only stubs. |
