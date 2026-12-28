# Nintendo 3DS service notifications

The [3dbrew service table](https://www.3dbrew.org/wiki/Services#Service_Manager_Port_.22srv:.22)
defines the `srv:` commands. A [registered client](https://www.3dbrew.org/wiki/SRV:RegisterClient)
can [enable notifications](https://www.3dbrew.org/wiki/SRV:EnableNotification)
and receive a copy handle to the process's notification semaphore. Relift runs
one foreground process, so its registered sessions share the subscriptions,
pending notifications, and semaphore.

| Command | Request | Reply | Effect |
| --- | --- | --- | --- |
| [Subscribe](https://www.3dbrew.org/wiki/SRV:Subscribe) | `0x00090040` | `0x00090040` | Add the requested notification ID. |
| [Unsubscribe](https://www.3dbrew.org/wiki/SRV:Unsubscribe) | `0x000A0040` | `0x000A0040` | Remove the subscription without discarding queued notifications. |
| [ReceiveNotification](https://www.3dbrew.org/wiki/SRV:ReceiveNotification) | `0x000B0000` | `0x000B0080` | Return the oldest pending notification. |
| [PublishToSubscriber](https://www.3dbrew.org/wiki/SRV:PublishToSubscriber) | `0x000C0080` | `0x000C0040` | Enqueue for a subscribing process and release its semaphore. Flag bit 0 suppresses a matching pending notification; bit 1 suppresses the full-queue error. |
| [PublishAndGetSubscriber](https://www.3dbrew.org/wiki/SRV:PublishAndGetSubscriber) | `0x000D0040` | `0x000D0F80` | Publish without flags and return the recipient count and PID list. The wire format holds 60 PIDs; the single-process runtime returns at most one. |

The public MIT-licensed [`3ds_sm` implementation](https://github.com/LumaTeam/Luma3DS/blob/78d2a27cc92220bde8365caa48e3291363f2e253/sysmodules/sm/source/notifications.c)
is the reference for the 17-subscription limit and the result codes:
`0xD8806404` for unavailable subscriptions or notifications, `0xD9006403`
for a duplicate subscription, `0xD9006405` for a full subscription table,
and `0xD8606408` for a full notification queue. The guest waits on the
semaphore separately from receiving the notification. An attempt to signal an
already saturated semaphore while the queue itself has room stops by name
rather than inventing a hardware reply. These commands do not implement
system notification producers or the `srv:pm` service.
