# DSi Wi-Fi link

On Linux desktop, run a lifted DSi program with `--wifi-local LOCAL:PORT,PEER:PORT`. Use numeric IPv4 addresses and an unprivileged UDP port on each computer. Give the second instance the reversed endpoint pair. On one computer, `--wifi-local LISTEN:PEER` uses `127.0.0.1` for both endpoints. Omit the option to keep offline behavior; the link does not open a socket by default.

This is a direct link between two Relift instances, not Internet access, Nintendo service emulation, or a physical Wi-Fi radio. It does not discover peers or broadcast. Incoming datagrams must match the configured peer IP and port, framing version and length. A full receive queue drops the new frame. Radio reset discards pending frames. UDP delivery is not guaranteed; start both programs with reciprocal settings.

The link is **not encrypted or authenticated**. The source-address and port check is not proof of a peer's identity. Use it only on a network and with a peer you trust. Specify one local interface address instead of `0.0.0.0` unless you explicitly want to bind all interfaces.

Windows, macOS, Android, and WASI refuse `--wifi-local`; their offline runners do not use this transport. There is no launcher or in-game setting.
