# PlayStation 3

The PPU and SPU lifters and a C LV2 runtime run the SDK sample hello-spu-simd natively: `relift import` takes a decrypted PPU ELF or an extracted PS3_GAME tree, and `relift build` and `relift run` give a host program whose output file matches the sample's expected output. The runtime includes RSX command and Vulkan rendering code. The sample does not establish retail game compatibility.
