# PlayStation 4 and PlayStation 5

`relift import` accepts a decrypted Sony x86-64 executable, a clear SELF or an extracted folder with `eboot.bin`. `relift build` lifts Jaguar or Zen 2 code to C and links a native executable. `relift run` starts it with the Orbis kernel, file and thread services. A synthetic program on each profile exercises an imported `_exit` through the CLI.

Only the PS5 profile enables the gfx10 compute path. The build currently supplies no precompiled kernels, so guest submissions cannot run arbitrary shaders. No graphics output or application compatibility is established by the startup tests.
