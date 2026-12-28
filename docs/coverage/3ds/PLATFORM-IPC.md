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

## APT registration

APT:U, APT:A, and APT:S share the same foreground application state. The
launch profile starts with one registered Home Menu slot and an unregistered
Old 3DS application. `Initialize` opens events without registering the
application, `Enable` registers it, and `Finalize` removes its slot without
ending the process.

| Command | Request header | Reply header | Reply words after header |
| --- | --- | --- | --- |
| [CountRegisteredApplet][1] | `0x00080000` | `0x00080080` | `0, 1` before Enable and after Finalize; `0, 2` while registered |
| [IsRegistered][2] | `0x00090040` | `0x00090080` | `0, 1` for the Home Menu and for an enabled application; `0, 0` for unregistered IDs |
| [GetApplicationRunningMode][3] | `0x01030000` | `0x01030080` | `0, 3` before Enable; `0, 1` while registered; `0, 0` after Finalize |
| [Finalize][4] | `0x00040040` | `0x00040040` | `0` when removing the foreground application slot |

[Azahar's applet manager][5] corroborates counting registered slots, resolving
Home Menu aliases to the same slot, and removing a slot on Finalize. APT reports
no running application once the application slot has been removed. Other applet
lifecycles and Home Menu transitions remain outside this launch profile.

Finalize releases the service's event references without closing or resetting
copy handles held by the guest. `GetAppletManInfo` reports the Home Menu as
active once the foreground slot is gone, following Azahar's slot fallback.
3dbrew does not specify event state or pending parameters on reinitialization,
and Azahar reuses existing slot events. Reinitialization and receive/glance
requests after Finalize therefore stop by name in this launch profile.

[1]: https://3dbrew.org/wiki/APT:CountRegisteredApplet
[2]: https://3dbrew.org/wiki/APT:IsRegistered
[3]: https://3dbrew.org/wiki/APT:GetApplicationRunningMode
[4]: https://3dbrew.org/wiki/APT:Finalize
[5]: https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/apt/applet_manager.cpp

## Offline UDS

An initialized `nwm::UDS` session is disconnected. Its
[GetChannel](https://www.3dbrew.org/wiki/NWMUDS:GetChannel) request
`0x001A0000` returns `0x001A0080` followed by success and channel zero.
It does not signal the status event. This agrees with the disconnected
branch in [Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/nwm/nwm_uds.cpp).
The joined-network channel and connection state need the unsupported host
and join commands. Only version `0x400` initialization and disconnected
finalization are modeled. The regression reads both status and channel
before finalizing and again after reinitializing the session.