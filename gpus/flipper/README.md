# relift-gpu-flipper

The GameCube's Flipper and the Wii's Hollywood GPU, shared by both guests.

Today: the command stream the CPU sends through the gather pipe, decoded
into CP, XF and BP register loads, display list calls and draws
(`Decoder::decode`). A draw's vertex size comes from the CP registers the
stream loaded before it. The stream arrives in 32-byte bursts, so an
incomplete command waits for the next call.

Next: the XF transform and lighting and the TEV stages as Vulkan shaders
generated per configuration and cached like the Switch's pipelines, texture
decoding, the EFB as a render target and its copies to the XFB.

Sources, facts only: YAGCD and libogc's public headers (zlib). Dolphin (GPL)
is a behavioural oracle, never code.
