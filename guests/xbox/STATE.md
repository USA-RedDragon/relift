# Xbox

The guest reads XBE executables and XDVDFS images, resolves kernel imports by ordinal and lifts 32-bit x86 code to C. The runtime implements a subset of the kernel, including memory and thread services. `relift` imports, builds and runs a synthetic XBE from the command line; there is no graphics, audio or controller input, interrupts are not delivered, and no game has been run.
