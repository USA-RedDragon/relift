# 3DS input service evidence

Open commands after the width guard on supervisor calibration. These are questions, not test results. No test-only change can settle them. `hid:USER` is the coverage prefix for the shared handler, not permission for an ordinary session to calibrate. Leave both models registered for `ir:rst`.

- [HID](https://www.3dbrew.org/wiki/HID_Services), [SPVR touch](https://www.3dbrew.org/wiki/HIDSPVR:CallibrateTouch), [stored fields](https://www.3dbrew.org/wiki/Hardware_calibration#Touch), [CFG](https://www.3dbrew.org/wiki/Config_Savegame), [Azahar SPVR](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/hid/hid_spvr.cpp) and [libctru HID](https://github.com/devkitPro/libctru/blob/master/libctru/source/services/hid.c): the block layout is known but neither an omitted handler nor a client reading touch samples settles calibration errors.
- [IR commands](https://www.3dbrew.org/wiki/IR_Services), [shared memory](https://www.3dbrew.org/wiki/IRUSER_Shared_Memory), [Azahar IR USER](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/ir/ir_user.cpp): A–C have matching successful event getters. Azahar creates one-shot events for the module, while relift requires initialization and releases its own references at finalize. Check lifetime and error cases separately from physical radio timing. Do not invent peer notifications. A shared field does not establish the reply layout of its getter.
- [libctru IR](https://github.com/devkitPro/libctru/blob/master/libctru/source/services/ir.c), [Azahar IR U](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/ir/ir_u.cpp), [libctru IRRST](https://github.com/devkitPro/libctru/blob/master/libctru/source/services/irrst.c) and [Azahar IR RST](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/ir/ir_rst.cpp): client call shapes and local shutdown do not establish exceptional transfer states or raw samples. A null handler is not independent confirmation.

| ID | Missing evidence |
|---|---|
| `hid:USER:0x0001` | Does the service ignore, sign-extend or reject high halves? CFG stores s16, not evidence of IPC narrowing. |
| `hid:USER:0x0002` | Which CFG copy is reloaded? Check result with no calibration and whether an active contact changes immediately. |
| `hid:USER:0x0003` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0004` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0005` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0006` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0007` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0008` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0009` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x000B` | Determine arguments, initial accumulator state and repeated-start error. |
| `hid:USER:0x000C` | Confirm whether this ends calibration and whether stopping without a start commits or discards data. |
| `hid:USER:0x000D` | Confirm setter, coefficient order and invalid-range result. |
| `hid:USER:0x000E` | Record returned coefficient widths, units and state before calibration. |
| `hid:USER:0x000F` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `hid:USER:0x0010` | No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs. |
| `ir:USER:0x0001` | Check non-shared buffer ownership and duplicate-init error, including failure before publication. |
| `ir:USER:0x0002` | Does a pending connection signal before teardown? Check repeated finalize and event lifetime. |
| `ir:USER:0x0003` | Does clearing RX discard a partially received packet and reset the receive error? |
| `ir:USER:0x0004` | Does clearing TX cancel the active packet, queued packets or both? Check completion signal. |
| `ir:USER:0x0005` | Record timeout and event order without a peer, including cancellation. |
| `ir:USER:0x0006` | Determine which device IDs can fail synchronously and how failed attempts update trying status. |
| `ir:USER:0x0007` | Establish scan order, timeout, role selection and cancellation reply. |
| `ir:USER:0x0008` | Establish accepted roles and how no match is distinguished from a pending request. |
| `ir:USER:0x0009` | Check idle disconnect result and which status bytes and events change on failure. |
| `ir:USER:0x000A` | Compare the copied receive handle before init and after finalize. Does identity survive a session change? |
| `ir:USER:0x000B` | Test send handle retrieval outside initialization and signal retention across a failed send. |
| `ir:USER:0x000C` | Check pre-init status handle and whether an unsuccessful connection attempt signals it. |
| `ir:USER:0x000D` | Distinguish no connection from TX queue full; check result and whether either signals completion. |
| `ir:USER:0x000E` | Verify mapped-buffer release and returned descriptor on a large failed send. |
| `ir:USER:0x000F` | Establish output descriptor, actual length field and empty queue result. |
| `ir:USER:0x0010` | Check mapped output on short buffers and whether truncation consumes the packet. |
| `ir:USER:0x0011` | Is RX error returned as result or payload, and does reading clear it? |
| `ir:USER:0x0012` | Is TX error returned as result or payload, and does reading clear it? |
| `ir:USER:0x0013` | Verify status width and idle, connecting and failed codes against shared byte changes. |
| `ir:USER:0x0014` | Check trying-state value after timeout and whether a query clears it. |
| `ir:USER:0x0015` | Identify RX free/used word order and whether descriptor storage counts. |
| `ir:USER:0x0016` | Identify TX free/used units and treatment of an in-flight send. |
| `ir:USER:0x0017` | Record disconnected role value and which transition changes it. |
| `ir:USER:0x0018` | Check invalid packet counts and block permissions, partial initialization and shared ownership on failure. |
| `ir:USER:0x0019` | Distinguish count from index with two queued packets. Verify empty and excessive-release results. |
| `ir:USER:0x001A` | Identify when a changed ID affects outgoing frames and whether connected changes fail. |
| `ir:rst:0x0002` | Check raw mode values and flags against calibrated readings. Separate sample rate from reply format. |
| `ir:rst:0x0003` | Does shutdown reset calibration or clear the event? Check repeated shutdown result separately from power-off delay. |
| `ir:rst:0x0004` | Identify source of returned byte and behavior when its backing record is missing. |
| `ir:rst:0x0005` | Identify state byte and transition that changes it. |
| `ir:rst:0x0006` | Identify packed pair, byte order and reset values. |
| `ir:rst:0x0007` | Establish C-stick parameters, valid ranges, result on invalid input and persistence. |
| `ir:rst:0x0008` | Identify effects of the two bytes and whether the operation commits calibration. |
| `ir:rst:0x0009` | Determine which saved or current pair is returned and in which reply words. |
| `ir:u:0x0001` | Measure duplicate initialization, unavailable transceiver and wake-up failure results. |
| `ir:u:0x0002` | Check outstanding transfers and retained event state after shutdown or power failure. |
| `ir:u:0x0003` | Determine when hardware accepts a second send and what happens if cancelled before drain. |
| `ir:u:0x0004` | Does waiting for TX during RX return Ready, block or cancel? Record result. |
| `ir:u:0x0005` | Check nonzero variable-length mode, minimum accepted length and termination on a short burst. |
| `ir:u:0x0006` | Check wait during TX and count returned on cancellation of a partial receive. |
| `ir:u:0x0007` | Does the count advance per byte or completed frame? Check reset and rollover. |
| `ir:u:0x0009` | Establish invalid divisor and active-transfer rate-change errors, including hardware refusal. |
| `ir:u:0x000B` | Measure transmit latch cutoff and whether a second write rearms it. |
| `ir:u:0x000C` | Confirm receive polarity with an independent light source and whether the bit is latched. |
| `ir:u:0x000E` | Verify which receive boundary signals, and signal state after cancel and retry. |
| `ir:u:0x0010` | Check fault bit meanings and whether a read clears sleep interruption. |
| `ir:u:0x0011` | Determine invalid mode result and IER changes on real sleep entry during a transfer. |
| `ir:u:0x0012` | Determine invalid state result and whether waking restores an interrupted operation. |
