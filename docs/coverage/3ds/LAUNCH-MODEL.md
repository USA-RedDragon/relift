# Nintendo 3DS launch selection

`relift.toml` accepts an optional `model = "old"` or `model = "new"` in `[game]` for a 3DS project. Existing defaults still launch Old Nintendo 3DS. New launches are not available yet; an explicit New request stops before running guest code.

The selected executable's ExeFS `icon` can contain an SMDH. A valid SMDH with bit `0x1000` set in the flags word at `0x2028` declares a New-exclusive title. Explicit Old rejects that title; otherwise the runner reports that New launch is unavailable. Missing or unreadable SMDH metadata does not declare exclusivity. [3dbrew: SMDH Flags](https://3dbrew.org/wiki/SMDH#Flags)

A Snake platform label in the NCCH flags does not by itself declare exclusivity. When the label is present but the title will run on Old, the build prints one compatibility notice; the field, value and offset appear only in verbose output. The exheader's 804 MHz, L2, New memory-mode and core-2 capability fields do not select or prevent Old emulation. [3dbrew: NCCH Flags](https://3dbrew.org/wiki/NCCH#NCCH_Flags), [3dbrew: Extended Header](https://3dbrew.org/wiki/NCCH/Extended_Header#ARM11_Local_System_Capabilities)

The authored CLI fixtures cover both refusals for an exclusive SMDH and successful Old launches with the platform label only, optional New capabilities, and absent or invalid SMDH. The successful fixtures call APT and PTM and verify they both report Old. [3dbrew: APT CheckNew3DS](https://3dbrew.org/wiki/APT:CheckNew3DS), [3dbrew: PTM CheckNew3DS](https://3dbrew.org/wiki/PTM:CheckNew3DS)
