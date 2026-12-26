# PlayStation 4

`relift import` accepts a decrypted Sony x86-64 executable, a clear SELF or an extracted folder with `eboot.bin`. `relift build` lifts the Jaguar code to C and links a native executable, and `relift run` starts it with the Orbis kernel, file and thread services. The end-to-end proof is a synthetic program that exits through an imported call; there is no graphics, audio or controller input, and no game has been run.
