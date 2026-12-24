# PlayStation 3

The PPU and SPU lifters and a C LV2 runtime run the SDK sample hello-spu-simd natively: `relift import` takes a decrypted PPU ELF or an extracted PS3_GAME tree, and `relift build` and `relift run` give a host program whose output file matches the sample's expected output. Host builds only; no RSX, packaging or most LV2 services yet.
