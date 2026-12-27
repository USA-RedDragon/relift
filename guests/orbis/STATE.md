# PlayStation 4

`relift import` accepts a decrypted Sony x86-64 executable, a clear SELF or an extracted folder with `eboot.bin`. `relift build` lifts the Jaguar code to C and links a native executable, and `relift run` starts it with the Orbis kernel, file and thread services. A synthetic end-to-end program exits through an imported call. The shared runtime also implements basic legacy 48 kHz PCM output for PS4 and PS5, exercised in synthetic runtime tests. Those tests do not establish graphics or controller support for PS4. No PS4 game has been run.
