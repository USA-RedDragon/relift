# PS5 AGC packet reservations

The size exports return **bytes**, not dwords. A probe that filled six integer registers does not make those registers arguments. The [public declarations](https://github.com/OpenAGC/OpenAGC/blob/3c7e8072f0d7684e930454794fd5c02056946d73/include/agcdriver.h) give 17 parameterless queries and two queries with one `uint32_t` count in this group. None takes a command buffer, follows a guest pointer, checks queue capacity or reports allocation errors.

`orbis_ps5_agc_fixed_reservation_abi` checks both clean and nonzero argument registers. The independent sizes come from [OpenAGC's packet helpers](https://github.com/OpenAGC/OpenAGC/blob/3c7e8072f0d7684e930454794fd5c02056946d73/src/game_compat.c#L2848-L3033) and [queue end-of-pipe size](https://github.com/OpenAGC/OpenAGC/blob/3c7e8072f0d7684e930454794fd5c02056946d73/src/cb_builders.c#L794-L799):

| Bytes | `sceAgc…GetSize` |
| ---: | --- |
| 8 | `DcbSetIndexCount`, `DcbRewind`, `AcbEventWrite`, `DcbStallCommandBufferParser` |
| 12 | `DcbSetUcRegisterDirect`, `DcbDispatchIndirect` |
| 16 | `AcbDispatchIndirect`, `AcbJump`, `DcbJump` |
| 20 | `DcbDrawIndirect`, `DcbSetCxRegistersIndirect`, `DcbSetShRegistersIndirect`, `DcbSetUcRegistersIndirect`, `DcbDrawIndexIndirect`, `DcbCondExec` |
| 28 | `DcbDmaData` |
| 32 | `CbQueueEndOfPipeAction` |

`orbis_ps5_agc_counted_reservation_abi` checks `CbNop` (four bytes per word) and `DcbWriteData` (four more header words), including zero, high register bits and wrapping at 32 bits. These arithmetic results are not permission to emit a packet of that size. The corresponding builders retain their own limits.

The [obSCEne hardware log](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261013-172400.log) independently records size and packet measurements, including index count (23521–23537), write data (24878–24880) and parser stall (25014–25030). These observations alone do not prove arity or wraparound. No claim is made for either `AcquireMemGetSize` query: the public implementation distinguishes 32 and 64 bytes by packet mode.

## Additional fixed queries (partial)

Of these 34 queries, AcbAtomicMem, DcbAtomicMem, AcbCondExec and AcbRewind still require their exact `GetSize` opt-ins. The 34 parameterless queries follow the same public declarations and `game_compat.c` (2868–2871, 2965–3033). Multi-draw reservations include two three-word user-data packets in addition to the nine or ten draw words. The firmware census confirms identities, not that these older sizes still apply to firmware 13.60.

`orbis_ps5_agc_fixed_reservations_match_measured_packets` compares complete packets, cursor advances and both surrounding guards against the obSCEne report above: context register (23225–23229), automatic draw (23247–23251), index buffer (23332–23336) and instance count (23423–23426). These samples corroborate packet lengths, not all query implementations. Other entries only have ABI and return-value tests.

## Argument-dependent queries (partial)

`GetPacketSize` and `DriverUserDataGetPacketSize` return **dwords**, not bytes. The former reads only the header; a null packet returns zero and the maximal-count NOP is a single padding word. The latter rounds bytes up before adding overhead. The wait selectors are deliberately asymmetric: ACB tests the low byte, DCB the whole 32-bit value. The opt-in event query accepts exactly 0x38 and 0x39 as extended events, not aliases with high bits set; the eight-byte 0x3e case is checked against the obSCEne packet at 23417–23420. A zero occlusion selector differs from a nonzero selector ending in a zero byte. Register lengths wrap to 32 bits, while the LOD output size uses the guest's 64-bit `size_t`.

Sources: OpenAGC at the revision above, [packet header](https://github.com/OpenAGC/OpenAGC/blob/3c7e8072f0d7684e930454794fd5c02056946d73/src/game_compat.c#L2389-L2401), `game_compat.c` 2873–2986 and `cb_builders.c` `sceAgcDcbGetLodStatsGetSize`. No command, pointer or count is admitted to a builder solely because its length can be calculated.
